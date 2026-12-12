// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Nick Sl
// IMX219 GLES producer.
//
//   /dev/video0 (RG10 1920x1080, sun6i-csi) --VIDIOC_EXPBUF--> EGLImage R16
//   --GLSL compute: hot pixels, noise, debayer, colour-->
//   I420 in a cached dma_heap buffer --SYNC + memcpy (~2 ms)-->
//   /dev/video10 (v4l2loopback, YUV420, MMAP output)
//
// Replaces the OpenCL producer: no CPU copy of RAW, no CPU read of
// write-combined GPU memory.
//
// Build: gcc -O2 -Wall -o imx219_gles_producer imx219_gles_producer.c -lm $(pkg-config --cflags --libs egl glesv2 libdrm)
//
// Env:
//   IMX219_STATS_SEC   stats period in seconds (default 60, 0 = off)
//   IMX219_CAP_NONCOH  1 = request V4L2_MEMORY_FLAG_NON_COHERENT capture buffers (default 0: CPU never reads them)
//   BLC, GAIN="r g b", GAMMA, CCM="9 floats"  colour parameters
//   NR, TNR, TNR_T, TNR_G, HOTPIX            noise filters, see config/camera.env
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
#include <GLES2/gl2ext.h>
#include <drm_fourcc.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/videodev2.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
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
#define IN_SIZE  ((size_t)W * H * 2)
#define OUT_SIZE ((size_t)W * H * 3 / 2)
#define YSZ ((size_t)W * H)
#define CSZ ((size_t)(W / 2) * (H / 2))
#define CAP_DEV "/dev/video0"
#define OUT_DEV "/dev/video10"
#define NCAP 4
#define NOUT 4

static volatile sig_atomic_t stop_flag;
static void on_signal(int s) { (void)s; stop_flag = 1; }

static PFNEGLCREATEIMAGEKHRPROC p_eglCreateImageKHR;
typedef void (*PFN_TexStorage)(GLenum, GLeglImageOES, const GLint *);
static PFN_TexStorage p_glEGLImageTargetTexStorageEXT;

static double now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}
static void die(const char *m) { fprintf(stderr, "FATAL: %s (errno=%d %s)\n", m, errno, strerror(errno)); exit(1); }
static int xioctl(int fd, unsigned long req, void *arg) {
    int r; do r = ioctl(fd, req, arg); while (r < 0 && errno == EINTR); return r;
}
static void check_gl(const char *w) { GLenum e = glGetError(); if (e) { fprintf(stderr, "FATAL: GL error 0x%x at %s\n", e, w); exit(1); } }
static int dmabuf_sync(int fd, uint64_t f) {
    struct dma_buf_sync s = { .flags = f }; int r;
    do r = ioctl(fd, DMA_BUF_IOCTL_SYNC, &s); while (r < 0 && (errno == EINTR || errno == EAGAIN));
    return r;
}
static EGLImageKHR import_img(EGLDisplay dpy, int fd, uint32_t fourcc, int w, int h, int off, int pitch) {
    EGLint a[] = {
        EGL_WIDTH, w, EGL_HEIGHT, h, EGL_LINUX_DRM_FOURCC_EXT, (EGLint)fourcc,
        EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, off, EGL_DMA_BUF_PLANE0_PITCH_EXT, pitch,
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, 0, EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, 0, EGL_NONE };
    EGLImageKHR i = p_eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a);
    if (i == EGL_NO_IMAGE_KHR) { fprintf(stderr, "FATAL: eglCreateImage fourcc 0x%x: 0x%x\n", fourcc, eglGetError()); exit(1); }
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

#include "shader.h"

static void setup_gl(EGLDisplay *pdpy, EGLContext *pctx, GLuint *pprog) {
    PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = gpd(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    if (!eglInitialize(dpy, NULL, NULL)) die("eglInitialize");
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint ca[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ca);
    if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) die("EGL context");
    p_eglCreateImageKHR = (void *)eglGetProcAddress("eglCreateImageKHR");
    p_glEGLImageTargetTexStorageEXT = (void *)eglGetProcAddress("glEGLImageTargetTexStorageEXT");
    if (!p_eglCreateImageKHR || !p_glEGLImageTargetTexStorageEXT) die("EGL entry points");

    GLuint cs = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(cs, 1, &cs_src, NULL); glCompileShader(cs);
    GLint ok; glGetShaderiv(cs, GL_COMPILE_STATUS, &ok);
    if (!ok) { char l[4096]; glGetShaderInfoLog(cs, sizeof l, NULL, l); fprintf(stderr, "FATAL: shader: %s\n", l); exit(1); }
    GLuint prog = glCreateProgram(); glAttachShader(prog, cs); glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) { char l[4096]; glGetProgramInfoLog(prog, sizeof l, NULL, l); fprintf(stderr, "FATAL: link: %s\n", l); exit(1); }
    glUseProgram(prog);

    float blc = getenv("BLC") ? atof(getenv("BLC")) : 0;
    float gain[3] = { 1.25f, 0.8125f, 1.59375f };
    if (getenv("GAIN")) sscanf(getenv("GAIN"), "%f %f %f", &gain[0], &gain[1], &gain[2]);
    float ccm[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    if (getenv("CCM") && sscanf(getenv("CCM"), "%f %f %f %f %f %f %f %f %f", &ccm[0], &ccm[1], &ccm[2],
            &ccm[3], &ccm[4], &ccm[5], &ccm[6], &ccm[7], &ccm[8]) != 9) { fprintf(stderr, "FATAL: CCM needs 9 floats\n"); exit(1); }
    float gamma = getenv("GAMMA") ? atof(getenv("GAMMA")) : 0.74074074f;
    fprintf(stderr, "colour: BLC=%.1f GAIN=%.4f %.4f %.4f GAMMA=%.5f CCM=[%.3f %.3f %.3f|%.3f %.3f %.3f|%.3f %.3f %.3f]\n",
            blc, gain[0], gain[1], gain[2], gamma, ccm[0], ccm[1], ccm[2], ccm[3], ccm[4], ccm[5], ccm[6], ccm[7], ccm[8]);
    glUniform1i(glGetUniformLocation(prog, "src"), 0);
    glUniform3f(glGetUniformLocation(prog, "u_gain"), gain[0], gain[1], gain[2]);
    glUniformMatrix3fv(glGetUniformLocation(prog, "u_ccm"), 1, GL_TRUE, ccm);
    glUniform1f(glGetUniformLocation(prog, "u_gamma"), gamma);
    check_gl("uniforms");
    nr_setup(prog, blc);
    fprintf(stderr, "GL: %s, %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    *pdpy = dpy; *pctx = ctx; *pprog = prog;
}

int main(void) {
    setvbuf(stderr, NULL, _IOLBF, 0);
    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    int stats_sec = getenv("IMX219_STATS_SEC") ? atoi(getenv("IMX219_STATS_SEC")) : 60;
    int noncoh = getenv("IMX219_CAP_NONCOH") && atoi(getenv("IMX219_CAP_NONCOH"));

    EGLDisplay dpy; EGLContext ctx; GLuint prog;
    setup_gl(&dpy, &ctx, &prog);
    (void)prog;

    /* ---- output staging: I420 in a cached system-heap dma-buf ---- */
    int hfd = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
    struct dma_heap_allocation_data ha = { .len = OUT_SIZE, .fd_flags = O_RDWR | O_CLOEXEC };
    if (hfd < 0 || xioctl(hfd, DMA_HEAP_IOCTL_ALLOC, &ha) < 0) die("dma_heap alloc");
    close(hfd);
    int sfd = ha.fd;
    uint8_t *smap = mmap(NULL, OUT_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
    if (smap == MAP_FAILED) die("mmap staging");
    GLuint ty = tex_of(import_img(dpy, sfd, DRM_FORMAT_ABGR8888, W / 4, H, 0, W));
    GLuint tu = tex_of(import_img(dpy, sfd, DRM_FORMAT_ABGR8888, W / 8, H / 2, (int)YSZ, W / 2));
    GLuint tv = tex_of(import_img(dpy, sfd, DRM_FORMAT_ABGR8888, W / 8, H / 2, (int)(YSZ + CSZ), W / 2));
    glBindImageTexture(0, ty, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(1, tu, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glBindImageTexture(2, tv, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glActiveTexture(GL_TEXTURE0);
    check_gl("bind outputs");

    /* ---- capture ---- */
    int cfd = open(CAP_DEV, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (cfd < 0) die("open " CAP_DEV);
    struct v4l2_format fmt = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
    fmt.fmt.pix.width = W; fmt.fmt.pix.height = H;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_SRGGB10; fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (xioctl(cfd, VIDIOC_S_FMT, &fmt) < 0) die("S_FMT video0");
    if (fmt.fmt.pix.width != W || fmt.fmt.pix.height != H || fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_SRGGB10 ||
        fmt.fmt.pix.bytesperline != W * 2 || fmt.fmt.pix.sizeimage < IN_SIZE) {
        fprintf(stderr, "FATAL: unexpected video0 format bpl=%u size=%u\n", fmt.fmt.pix.bytesperline, fmt.fmt.pix.sizeimage);
        return 1;
    }
    struct v4l2_requestbuffers req = { .count = NCAP, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP };
    if (noncoh) req.flags = V4L2_MEMORY_FLAG_NON_COHERENT;
    if (xioctl(cfd, VIDIOC_REQBUFS, &req) < 0) die("REQBUFS video0");
    if (req.count < 2) { fprintf(stderr, "FATAL: only %u capture buffers\n", req.count); return 1; }
    unsigned ncap = req.count > NCAP ? NCAP : req.count;
    GLuint ctex[NCAP];
    for (unsigned i = 0; i < ncap; i++) {
        struct v4l2_exportbuffer eb = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .index = i, .flags = O_RDONLY | O_CLOEXEC };
        if (xioctl(cfd, VIDIOC_EXPBUF, &eb) < 0) die("EXPBUF video0");
        ctex[i] = tex_of(import_img(dpy, eb.fd, DRM_FORMAT_R16, W, H, 0, W * 2));
        close(eb.fd); /* the EGLImage/texture keeps its own reference */
        struct v4l2_buffer b = { .index = i, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP };
        if (xioctl(cfd, VIDIOC_QBUF, &b) < 0) die("QBUF video0 initial");
    }
    fprintf(stderr, "capture: %u buffers, EXPBUF->R16, non_coherent=%d caps=0x%x\n", ncap, noncoh, req.capabilities);

    /* ---- v4l2loopback output ---- */
    int ofd = open(OUT_DEV, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (ofd < 0) die("open " OUT_DEV);
    struct v4l2_format of = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT };
    of.fmt.pix.width = W; of.fmt.pix.height = H; of.fmt.pix.pixelformat = V4L2_PIX_FMT_YUV420;
    of.fmt.pix.field = V4L2_FIELD_NONE; of.fmt.pix.bytesperline = W; of.fmt.pix.sizeimage = OUT_SIZE;
    of.fmt.pix.colorspace = V4L2_COLORSPACE_SRGB; of.fmt.pix.quantization = V4L2_QUANTIZATION_FULL_RANGE;
    if (xioctl(ofd, VIDIOC_S_FMT, &of) < 0) die("S_FMT video10");
    if (of.fmt.pix.width != W || of.fmt.pix.height != H || of.fmt.pix.pixelformat != V4L2_PIX_FMT_YUV420) {
        fprintf(stderr, "FATAL: unexpected video10 format\n"); return 1;
    }
    struct v4l2_requestbuffers oreq = { .count = NOUT, .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .memory = V4L2_MEMORY_MMAP };
    if (xioctl(ofd, VIDIOC_REQBUFS, &oreq) < 0) die("REQBUFS video10");
    if (oreq.count < 2) { fprintf(stderr, "FATAL: only %u video10 buffers\n", oreq.count); return 1; }
    unsigned nout = oreq.count > NOUT ? NOUT : oreq.count;
    uint8_t *omap[NOUT]; int ofree[NOUT];
    for (unsigned i = 0; i < nout; i++) {
        struct v4l2_buffer b = { .index = i, .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .memory = V4L2_MEMORY_MMAP };
        if (xioctl(ofd, VIDIOC_QUERYBUF, &b) < 0) die("QUERYBUF video10");
        if (b.length < OUT_SIZE) { fprintf(stderr, "FATAL: video10 buffer too small %u\n", b.length); return 1; }
        omap[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, ofd, b.m.offset);
        if (omap[i] == MAP_FAILED) die("mmap video10");
        ofree[i] = 1;
    }
    struct v4l2_streamparm parm = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT };
    parm.parm.output.timeperframe.numerator = 1; parm.parm.output.timeperframe.denominator = 30;
    if (xioctl(ofd, VIDIOC_S_PARM, &parm) < 0) fprintf(stderr, "S_PARM video10: %s (continuing)\n", strerror(errno));
    fprintf(stderr, "output: %u MMAP buffers on " OUT_DEV "\n", nout);

    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(cfd, VIDIOC_STREAMON, &type) < 0) die("STREAMON video0");
    fprintf(stderr, "streaming\n");

    unsigned out_queued = 0, out_next = 0; int out_streaming = 0;
    long last_seq = -1;
    /* stats */
    double st_t0 = now_ms();
    unsigned long n_cap = 0, n_out = 0, n_drop_late = 0, n_drop_noout = 0, n_seq_gap = 0;
    double s_gpu = 0, s_copy = 0, m_gpu = 0, m_copy = 0;

    while (!stop_flag) {
        /* reclaim output buffers consumed by v4l2loopback */
        if (out_streaming) {
            for (;;) {
                struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .memory = V4L2_MEMORY_MMAP };
                if (xioctl(ofd, VIDIOC_DQBUF, &b) < 0) {
                    if (errno == EAGAIN) break;
                    die("DQBUF video10");
                }
                if (b.index < nout) { ofree[b.index] = 1; if (out_queued) out_queued--; }
            }
        }

        struct pollfd pfd = { .fd = cfd, .events = POLLIN };
        int pr = poll(&pfd, 1, 1000);
        if (pr < 0) { if (errno == EINTR) continue; die("poll video0"); }
        if (pr == 0) { fprintf(stderr, "warning: no frame from video0 for 1 s\n"); continue; }

        /* take all ready frames, keep only the newest (lowest latency) */
        struct v4l2_buffer cur = {0}; int have = 0;
        for (;;) {
            struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP };
            if (xioctl(cfd, VIDIOC_DQBUF, &b) < 0) {
                if (errno == EAGAIN) break;
                die("DQBUF video0");
            }
            n_cap++;
            if (last_seq >= 0 && (long)b.sequence > last_seq + 1) n_seq_gap += b.sequence - last_seq - 1;
            last_seq = b.sequence;
            if (have) { n_drop_late++; if (xioctl(cfd, VIDIOC_QBUF, &cur) < 0) die("QBUF video0 (late)"); }
            cur = b; have = 1;
        }
        if (!have) continue;
        if (cur.index >= ncap || cur.bytesused < IN_SIZE) {
            fprintf(stderr, "warning: bad capture buffer idx=%u bytes=%u\n", cur.index, cur.bytesused);
            if (xioctl(cfd, VIDIOC_QBUF, &cur) < 0) die("QBUF video0 (bad)");
            continue;
        }

        /* debayer on GPU */
        double t0 = now_ms();
        process_frame(ctex[cur.index]);
        glFinish();
        double t1 = now_ms();
        if (xioctl(cfd, VIDIOC_QBUF, &cur) < 0) die("QBUF video0");

        /* pick a free video10 buffer */
        int oi = -1;
        for (unsigned n = 0; n < nout; n++) {
            unsigned c = (out_next + n) % nout;
            if (ofree[c]) { oi = c; break; }
        }
        if (oi < 0) { n_drop_noout++; continue; }

        dmabuf_sync(sfd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
        memcpy(omap[oi], smap, OUT_SIZE);
        dmabuf_sync(sfd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
        double t2 = now_ms();

        struct v4l2_buffer ob = { .index = oi, .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .memory = V4L2_MEMORY_MMAP,
                                  .bytesused = OUT_SIZE, .field = V4L2_FIELD_NONE };
        if (xioctl(ofd, VIDIOC_QBUF, &ob) < 0) die("QBUF video10");
        ofree[oi] = 0; out_next = (oi + 1) % nout; out_queued++;
        if (!out_streaming && out_queued == nout) {
            int ot = V4L2_BUF_TYPE_VIDEO_OUTPUT;
            if (xioctl(ofd, VIDIOC_STREAMON, &ot) < 0) die("STREAMON video10");
            out_streaming = 1;
            fprintf(stderr, "video10 STREAMON\n");
        }
        n_out++;
        s_gpu += t1 - t0; s_copy += t2 - t1;
        if (t1 - t0 > m_gpu) m_gpu = t1 - t0;
        if (t2 - t1 > m_copy) m_copy = t2 - t1;

        double now = now_ms();
        if (stats_sec > 0 && now - st_t0 >= stats_sec * 1000.0) {
            double dt = (now - st_t0) / 1000.0;
            fprintf(stderr, "STATS %.0fs: cap %.2f fps, out %.2f fps, seq_gap %lu, drop_late %lu, drop_noout %lu, "
                    "gpu avg %.2f max %.2f ms, copy avg %.2f max %.2f ms\n",
                    dt, n_cap / dt, n_out / dt, n_seq_gap, n_drop_late, n_drop_noout,
                    n_out ? s_gpu / n_out : 0, m_gpu, n_out ? s_copy / n_out : 0, m_copy);
            st_t0 = now; n_cap = n_out = n_drop_late = n_drop_noout = n_seq_gap = 0;
            s_gpu = s_copy = m_gpu = m_copy = 0;
        }
    }

    fprintf(stderr, "stopping\n");
    glFinish();
    type = V4L2_BUF_TYPE_VIDEO_CAPTURE; xioctl(cfd, VIDIOC_STREAMOFF, &type);
    if (out_streaming) { int ot = V4L2_BUF_TYPE_VIDEO_OUTPUT; xioctl(ofd, VIDIOC_STREAMOFF, &ot); }
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglTerminate(dpy);
    return 0;
}
