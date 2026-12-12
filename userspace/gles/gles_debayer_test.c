// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Nick Sl
// Offline test of shader.h on a recorded RAW file: GLSL compute debayer RG10 -> I420, same math as
// imx219_debayer_yuv420.cl, plus optional BLC / CCM (defaults = identical to CL).
// Input: an .rg10 file (1920x1080 16-bit LE, first frame) loaded into a
// system dma_heap buffer and imported as DRM R16 (like EXPBUF from /dev/video0).
// Output: I420 in a system dma_heap buffer, planes imported as ABGR8888 views.
// Plane height for offsets = HA (1080: plain I420 for v4l2loopback,
// 1088: VE layout Y W*1088 + U + V).
// A CPU port of the CL kernel is the reference; diff stats per plane.
//
// Build: gcc -O2 -Wall -o gles_debayer_test gles_debayer_test.c -lm $(pkg-config --cflags --libs egl glesv2 libdrm)
// Run:   ./gles_debayer_test in.rg10 [iters=200] [HA=1080] [out.yuv]
// Env:   BLC=<0..1023> (default 0), CCM="9 floats" (default identity),
//        GAIN="r g b" (default 1.25 0.8125 1.59375), GAMMA=<exp> (default 0.74074074)
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
#include <GLES2/gl2ext.h>
#include <drm_fourcc.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define W 1920
#define H 1080
#define IN_BYTES ((size_t)W * H * 2)

static PFNEGLCREATEIMAGEKHRPROC p_eglCreateImageKHR;
typedef void (*PFN_TexStorage)(GLenum, GLeglImageOES, const GLint *);
static PFN_TexStorage p_glEGLImageTargetTexStorageEXT;

static double now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}
static void die(const char *m) { fprintf(stderr, "FATAL: %s (errno=%d %s)\n", m, errno, strerror(errno)); exit(1); }
static void check_gl(const char *w) { GLenum e = glGetError(); if (e) { fprintf(stderr, "GL error 0x%x at %s\n", e, w); exit(1); } }
static int dmabuf_sync(int fd, uint64_t f) {
    struct dma_buf_sync s = { .flags = f }; int r;
    do r = ioctl(fd, DMA_BUF_IOCTL_SYNC, &s); while (r < 0 && (errno == EINTR || errno == EAGAIN));
    return r;
}
static int heap_alloc(size_t len) {
    int hfd = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
    struct dma_heap_allocation_data ha = { .len = len, .fd_flags = O_RDWR | O_CLOEXEC };
    if (hfd < 0 || ioctl(hfd, DMA_HEAP_IOCTL_ALLOC, &ha) < 0) die("heap alloc");
    close(hfd);
    return ha.fd;
}
static EGLImageKHR import_img(EGLDisplay dpy, int fd, uint32_t fourcc, int w, int h, int off, int pitch) {
    EGLint a[] = {
        EGL_WIDTH, w, EGL_HEIGHT, h, EGL_LINUX_DRM_FOURCC_EXT, (EGLint)fourcc,
        EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, off, EGL_DMA_BUF_PLANE0_PITCH_EXT, pitch,
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, 0, EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, 0, EGL_NONE };
    EGLImageKHR i = p_eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a);
    if (i == EGL_NO_IMAGE_KHR) { fprintf(stderr, "eglCreateImage fourcc 0x%x: 0x%x\n", fourcc, eglGetError()); exit(1); }
    return i;
}
static GLuint tex_of(EGLImageKHR img) {
    GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
    p_glEGLImageTargetTexStorageEXT(GL_TEXTURE_2D, img, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    check_gl("tex_of");
    return t;
}

/* One invocation = 8x2 pixel block = 4 Bayer quads (RGGB).
 * Window: rows y0-1..y0+2, cols x0-1..x0+8 (clamped like the CL px()). */
#include "shader.h"

/* ---- CPU reference: port of imx219_debayer_yuv420.cl (+ same BLC/CCM) ---- */
static float c_blc, c_gain[3], c_ccm[9], c_gamma;
static float cpx(const uint16_t *s, int x, int y) {
    if (x < 0) x = 0; if (x > W - 1) x = W - 1; if (y < 0) y = 0; if (y > H - 1) y = H - 1;
    float v = (float)(s[y * W + x] & 1023) - c_blc; if (v < 0) v = 0;
    return v / (1023.0f - c_blc);
}
static void ccorr(float *p) {
    float g[3] = { p[0] * c_gain[0], p[1] * c_gain[1], p[2] * c_gain[2] };
    for (int k = 0; k < 3; k++) {
        float v = c_ccm[k * 3] * g[0] + c_ccm[k * 3 + 1] * g[1] + c_ccm[k * 3 + 2] * g[2];
        v = v < 0 ? 0 : v > 1 ? 1 : v;
        p[k] = powf(v, c_gamma);
    }
}
static uint8_t u8(float f) { f = f < 0 ? 0 : f > 1 ? 1 : f; return (uint8_t)lrintf(f * 255.0f); }
static void cpu_ref(const uint16_t *s, uint8_t *dst) {
    uint8_t *Y = dst, *U = dst + W * H, *V = U + W * H / 4;
    for (int gy = 0; gy < H / 2; gy++) for (int gx = 0; gx < W / 2; gx++) {
        int x = gx * 2, y = gy * 2;
#define P(dx, dy) cpx(s, x + (dx), y + (dy))
        float p00[3] = { P(0,0), 0.25f*(P(-1,0)+P(1,0)+P(0,-1)+P(0,1)), 0.25f*(P(-1,-1)+P(1,-1)+P(-1,1)+P(1,1)) };
        float p10[3] = { 0.5f*(P(0,0)+P(2,0)), P(1,0), 0.5f*(P(1,-1)+P(1,1)) };
        float p01[3] = { 0.5f*(P(0,0)+P(0,2)), P(0,1), 0.5f*(P(-1,1)+P(1,1)) };
        float p11[3] = { 0.25f*(P(0,0)+P(2,0)+P(0,2)+P(2,2)), 0.25f*(P(1,0)+P(0,1)+P(2,1)+P(1,2)), P(1,1) };
#undef P
        ccorr(p00); ccorr(p10); ccorr(p01); ccorr(p11);
#define YV(p) u8(0.299f*p[0] + 0.587f*p[1] + 0.114f*p[2])
        Y[y * W + x] = YV(p00); Y[y * W + x + 1] = YV(p10);
        Y[(y + 1) * W + x] = YV(p01); Y[(y + 1) * W + x + 1] = YV(p11);
#undef YV
        float m[3]; for (int k = 0; k < 3; k++) m[k] = 0.25f * (p00[k] + p10[k] + p01[k] + p11[k]);
        U[gy * (W / 2) + gx] = u8(-0.169f*m[0] - 0.331f*m[1] + 0.5f*m[2] + 0.5f);
        V[gy * (W / 2) + gx] = u8( 0.5f*m[0] - 0.419f*m[1] - 0.081f*m[2] + 0.5f);
    }
}

static void diff_plane(const char *name, const uint8_t *a, const uint8_t *b, int w, int h, int pitch_b) {
    long hist[4] = {0}; int maxd = 0; long first = -1;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int d = abs((int)a[y * w + x] - (int)b[y * pitch_b + x]);
        if (d > maxd) maxd = d;
        hist[d > 3 ? 3 : d]++;
        if (d > 1 && first < 0) first = (long)y * w + x;
    }
    printf("  %s: max|d|=%d  d=0:%ld d=1:%ld d=2:%ld d>=3:%ld", name, maxd, hist[0], hist[1], hist[2], hist[3]);
    if (first >= 0) printf("  first d>1 at x=%ld y=%ld", first % w, first / w);
    printf("\n");
}
static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s in.rg10 [iters] [HA] [out.yuv]\n", argv[0]); return 2; }
    int iters = argc > 2 ? atoi(argv[2]) : 200;
    int HA = argc > 3 ? atoi(argv[3]) : 1080;
    const char *outp = argc > 4 ? argv[4] : NULL;
    if (HA < H || (HA & 1)) { fprintf(stderr, "bad HA\n"); return 2; }
    size_t ysz = (size_t)W * HA, csz = (size_t)(W / 2) * (HA / 2), out_bytes = ysz + 2 * csz;

    c_blc = getenv("BLC") ? atof(getenv("BLC")) : 0;
    c_gain[0] = 1.25f; c_gain[1] = 0.8125f; c_gain[2] = 1.59375f;
    if (getenv("GAIN")) sscanf(getenv("GAIN"), "%f %f %f", &c_gain[0], &c_gain[1], &c_gain[2]);
    float id[9] = {1,0,0, 0,1,0, 0,0,1}; memcpy(c_ccm, id, sizeof id);
    if (getenv("CCM") && sscanf(getenv("CCM"), "%f %f %f %f %f %f %f %f %f", &c_ccm[0], &c_ccm[1], &c_ccm[2],
            &c_ccm[3], &c_ccm[4], &c_ccm[5], &c_ccm[6], &c_ccm[7], &c_ccm[8]) != 9) { fprintf(stderr, "CCM needs 9 floats\n"); return 2; }
    c_gamma = getenv("GAMMA") ? atof(getenv("GAMMA")) : 0.74074074f;
    printf("params: BLC=%.1f GAIN=%.4f %.4f %.4f GAMMA=%.5f CCM=[%.3f %.3f %.3f | %.3f %.3f %.3f | %.3f %.3f %.3f] HA=%d\n",
           c_blc, c_gain[0], c_gain[1], c_gain[2], c_gamma, c_ccm[0], c_ccm[1], c_ccm[2], c_ccm[3], c_ccm[4], c_ccm[5], c_ccm[6], c_ccm[7], c_ccm[8], HA);

    /* ---- input: NFR consecutive frames ---- */
    int nfr = getenv("NFR") ? atoi(getenv("NFR")) : 1; if (nfr < 1 || nfr > 32) return 2;
    uint16_t *raw = malloc(IN_BYTES); int ifd[32]; GLuint itex[32];
    FILE *f = fopen(argv[1], "rb"); if (!f) die("open input");
    for (int n = 0; n < nfr; n++) {
        if (fread(raw, 1, IN_BYTES, f) != IN_BYTES) die("read input");
        ifd[n] = heap_alloc(IN_BYTES);
        uint8_t *im = mmap(NULL, IN_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, ifd[n], 0); if (im == MAP_FAILED) die("mmap in");
        dmabuf_sync(ifd[n], DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE); memcpy(im, raw, IN_BYTES); dmabuf_sync(ifd[n], DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);
        munmap(im, IN_BYTES);
    }
    fclose(f);

    /* ---- EGL / GLES ---- */
    PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = gpd(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    if (!eglInitialize(dpy, NULL, NULL)) die("eglInitialize");
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint ca[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ca);
    if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) die("EGL context");
    p_eglCreateImageKHR = (void *)eglGetProcAddress("eglCreateImageKHR");
    p_glEGLImageTargetTexStorageEXT = (void *)eglGetProcAddress("glEGLImageTargetTexStorageEXT");
    printf("GL_RENDERER: %s\n", glGetString(GL_RENDERER));

    GLuint cs = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(cs, 1, &cs_src, NULL); glCompileShader(cs);
    GLint ok; glGetShaderiv(cs, GL_COMPILE_STATUS, &ok);
    if (!ok) { char l[4096]; glGetShaderInfoLog(cs, sizeof l, NULL, l); fprintf(stderr, "%s\n", l); return 1; }
    GLuint prog = glCreateProgram(); glAttachShader(prog, cs); glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) { char l[4096]; glGetProgramInfoLog(prog, sizeof l, NULL, l); fprintf(stderr, "link: %s\n", l); return 1; }
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, "src"), 0);
    glUniform3f(glGetUniformLocation(prog, "u_gain"), c_gain[0], c_gain[1], c_gain[2]);
    glUniformMatrix3fv(glGetUniformLocation(prog, "u_ccm"), 1, GL_TRUE, c_ccm); /* row-major in, transpose */
    glUniform1f(glGetUniformLocation(prog, "u_gamma"), c_gamma);
    check_gl("uniforms");
    nr_setup(prog, c_blc);

    for (int n = 0; n < nfr; n++) itex[n] = tex_of(import_img(dpy, ifd[n], DRM_FORMAT_R16, W, H, 0, W * 2));

    int ofd = heap_alloc(out_bytes);
    uint8_t *om = mmap(NULL, out_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, ofd, 0); if (om == MAP_FAILED) die("mmap out");
    dmabuf_sync(ofd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE); memset(om, 0xA5, out_bytes); dmabuf_sync(ofd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);
    GLuint ty = tex_of(import_img(dpy, ofd, DRM_FORMAT_ABGR8888, W / 4, H, 0, W));
    GLuint tu = tex_of(import_img(dpy, ofd, DRM_FORMAT_ABGR8888, W / 8, H / 2, (int)ysz, W / 2));
    GLuint tv = tex_of(import_img(dpy, ofd, DRM_FORMAT_ABGR8888, W / 8, H / 2, (int)(ysz + csz), W / 2));

    glActiveTexture(GL_TEXTURE0); 
    glBindImageTexture(0, ty, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(1, tu, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(2, tv, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    check_gl("bind");

    /* ---- timing ---- */
    double *t = calloc(iters > 0 ? iters : 1, sizeof *t), trd = 0;
    uint8_t *copy = malloc(out_bytes);
    for (int i = 0; i < iters + 5; i++) {
        double t0 = now_ms();
        process_frame(itex[i % nfr]);
        glFinish();
        double t1 = now_ms();
        if (i >= 5) {
            t[i - 5] = t1 - t0;
            dmabuf_sync(ofd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
            memcpy(copy, om, (size_t)W * H * 3 / 2 <= out_bytes ? out_bytes : 0);
            dmabuf_sync(ofd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
            trd += now_ms() - t1;
        }
    }
    check_gl("dispatch");
    if (iters > 0) {
        qsort(t, iters, sizeof *t, cmp_d);
        printf("GPU dispatch+finish over %d iters: p50 %.2f  p95 %.2f  min %.2f  max %.2f ms\n",
               iters, t[iters / 2], t[iters * 95 / 100], t[0], t[iters - 1]);
        printf("CPU readback (SYNC + memcpy %zu B): avg %.2f ms\n", out_bytes, trd / iters);
    }

    /* ---- compare ---- */
    uint8_t *ref = malloc((size_t)W * H * 3 / 2);
    double tc = now_ms(); cpu_ref(raw, ref); tc = now_ms() - tc;
    printf("CPU reference: %.0f ms\n", tc);
    dmabuf_sync(ofd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
    printf("diff GPU vs CPU-ref:\n");
    diff_plane("Y", ref, om, W, H, W);
    diff_plane("U", ref + W * H, om + ysz, W / 2, H / 2, W / 2);
    diff_plane("V", ref + W * H + W * H / 4, om + ysz + csz, W / 2, H / 2, W / 2);
    if (outp) {
        FILE *o = fopen(outp, "wb"); if (!o) die("open out");
        for (int y = 0; y < H; y++) fwrite(om + (size_t)y * W, 1, W, o);
        for (int p = 0; p < 2; p++) for (int y = 0; y < H / 2; y++) fwrite(om + ysz + p * csz + (size_t)y * (W / 2), 1, W / 2, o);
        fclose(o);
        printf("wrote %s (I420 %dx%d)\n", outp, W, H);
    }
    dmabuf_sync(ofd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
    return 0;
}
