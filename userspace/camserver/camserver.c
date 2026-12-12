// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Nick Sl
/* camserver: one reader of /dev/video10 (I420 1920x1080), two Allwinner VE encoders:
 *   JPEG  -> HTTP :PORT  (/, /stream, /snapshot), only while somebody watches
 *   H.264 -> RTP 127.0.0.1:RTP_PORT, only while MediaMTX listens there (sourceOnDemand: a WebRTC viewer is connected)
 * If H.264 fails it is switched off and MJPEG goes on.
 * usage: camserver JPEG_QUALITY HTTP_PORT H264_KBPS RTP_PORT GOP
 * Stop with SIGTERM/SIGINT only, never SIGKILL: a VE client dying mid-job can hang the bus and the board.
 * Needs the (proprietary) Allwinner CedarC headers and libraries, see the Makefile. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/videodev2.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include "vencoder.h"
#include "memoryAdapter.h"
#include "sc_interface.h"

#define W 1920
#define H 1080
#define AH 1088

static volatile sig_atomic_t stop_flag;
static void on_sig(int s) { (void)s; stop_flag = 1; }

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

/* V4L2 mmap streaming capture from the loopback: frames are taken with
 * DQBUF/QBUF.  read() would depend on the producer setting bytesused. */
#define NBUF 4
static struct { void *p; size_t len; } vb[NBUF];
static int nvb;

static int cap_start(int fd, size_t need)
{
    struct v4l2_format f;
    memset(&f, 0, sizeof(f));
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_G_FMT, &f) < 0) { perror("VIDIOC_G_FMT"); return -1; }
    if (f.fmt.pix.width != W || f.fmt.pix.height != H ||
        f.fmt.pix.pixelformat != V4L2_PIX_FMT_YUV420) {
        fprintf(stderr, "FAIL: /dev/video10 format %ux%u %.4s, want %dx%d YU12\n",
                f.fmt.pix.width, f.fmt.pix.height,
                (const char *)&f.fmt.pix.pixelformat, W, H);
        return -1;
    }

    struct v4l2_requestbuffers rb;
    memset(&rb, 0, sizeof(rb));
    rb.count = NBUF;
    rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    rb.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd, VIDIOC_REQBUFS, &rb) < 0) { perror("VIDIOC_REQBUFS"); return -1; }
    if (rb.count < 2) { fprintf(stderr, "FAIL: only %u capture buffers\n", rb.count); return -1; }
    nvb = rb.count < NBUF ? (int)rb.count : NBUF;

    for (int i = 0; i < nvb; i++) {
        struct v4l2_buffer b;
        memset(&b, 0, sizeof(b));
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        if (ioctl(fd, VIDIOC_QUERYBUF, &b) < 0) { perror("VIDIOC_QUERYBUF"); return -1; }
        if (b.length < need) {
            fprintf(stderr, "FAIL: buffer %d is %u B, need %zu\n", i, b.length, need);
            return -1;
        }
        vb[i].len = b.length;
        vb[i].p = mmap(NULL, b.length, PROT_READ, MAP_SHARED, fd, b.m.offset);
        if (vb[i].p == MAP_FAILED) { vb[i].p = NULL; perror("mmap"); return -1; }
        if (ioctl(fd, VIDIOC_QBUF, &b) < 0) { perror("VIDIOC_QBUF"); return -1; }
    }
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) < 0) { perror("VIDIOC_STREAMON"); return -1; }
    fprintf(stderr, "capture: %d mmap buffers of %zu B\n", nvb, vb[0].len);
    return 0;
}

/* 0 = ok (*idx set), -1 = error, -2 = stop signal */
static int cap_dq(int fd, int *idx)
{
    struct v4l2_buffer b;
    memset(&b, 0, sizeof(b));
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    for (;;) {
        if (ioctl(fd, VIDIOC_DQBUF, &b) == 0) break;
        if (errno == EINTR) {
            if (stop_flag) return -2;
            continue;
        }
        perror("VIDIOC_DQBUF");
        return -1;
    }
    if ((int)b.index >= nvb) {
        fprintf(stderr, "FAIL: DQBUF index %u\n", b.index);
        return -1;
    }
    *idx = (int)b.index;
    return 0;
}

static int cap_q(int fd, int idx)
{
    struct v4l2_buffer b;
    memset(&b, 0, sizeof(b));
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = idx;
    if (ioctl(fd, VIDIOC_QBUF, &b) < 0) { perror("VIDIOC_QBUF"); return -1; }
    return 0;
}

static void cap_stop(int fd)
{
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    ioctl(fd, VIDIOC_STREAMOFF, &type);
    for (int i = 0; i < nvb; i++)
        if (vb[i].p) munmap(vb[i].p, vb[i].len);
}

static int write_full(int fd, const unsigned char *p, size_t n)
{
    size_t pos = 0;
    while (pos < n) {
        ssize_t k = write(fd, p + pos, n - pos);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        pos += (size_t)k;
    }
    return 0;
}

/* ---- built-in multi-client MJPEG HTTP server ----
 *   GET / or /stream  -> multipart/x-mixed-replace; boundary=frame
 *   GET /snapshot     -> one fresh image/jpeg
 *   anything else     -> 404
 * Every client gets the newest frame; a slow client skips frames and never
 * stalls the encoder or other clients.  With no clients the VE is idle. */
#define MAX_CLIENTS 16
#define FRAME_WAIT_S 15

struct jframe { int ref; size_t len; unsigned char data[]; };

static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv_frame = PTHREAD_COND_INITIALIZER;
static pthread_cond_t cv_clients = PTHREAD_COND_INITIALIZER;
static struct jframe *cur_frame;
static unsigned long frame_seq;
static int nclients;               /* clients that want frames right now */
static int nconn;                  /* open connections (all kinds) */
static unsigned long total_clients;

static void fr_put(struct jframe *f)
{
    if (f && __atomic_sub_fetch(&f->ref, 1, __ATOMIC_ACQ_REL) == 0)
        free(f);
}

static void publish_frame(const VencOutputBuffer *o)
{
    size_t n = (size_t)o->nSize0 + o->nSize1;
    struct jframe *f = malloc(sizeof(*f) + n);
    if (!f) return;
    f->ref = 1;
    f->len = n;
    if (o->nSize0) memcpy(f->data, o->pData0, o->nSize0);
    if (o->nSize1) memcpy(f->data + o->nSize0, o->pData1, o->nSize1);
    pthread_mutex_lock(&mtx);
    struct jframe *old = cur_frame;
    cur_frame = f;
    frame_seq++;
    pthread_cond_broadcast(&cv_frame);
    pthread_mutex_unlock(&mtx);
    fr_put(old);
}

/* Wait (up to secs) for a frame newer than *last; returns a held reference or NULL. */
static struct jframe *take_newer(unsigned long *last, int secs)
{
    struct timespec dl;
    clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += secs;
    struct jframe *f = NULL;
    pthread_mutex_lock(&mtx);
    while (!stop_flag && (cur_frame == NULL || frame_seq == *last))
        if (pthread_cond_timedwait(&cv_frame, &mtx, &dl) == ETIMEDOUT)
            break;
    if (!stop_flag && cur_frame && frame_seq != *last) {
        f = cur_frame;
        __atomic_add_fetch(&f->ref, 1, __ATOMIC_ACQ_REL);
        *last = frame_seq;
    }
    pthread_mutex_unlock(&mtx);
    return f;
}

static void clients_add(int d)
{
    pthread_mutex_lock(&mtx);
    nclients += d;
    if (d > 0) pthread_cond_broadcast(&cv_clients);
    pthread_mutex_unlock(&mtx);
}

static int send_str(int c, const char *str)
{
    return write_full(c, (const unsigned char *)str, strlen(str));
}

static void *client_thread(void *arg)
{
    int c = (int)(intptr_t)arg;
    struct timeval tv = { .tv_sec = 10, .tv_usec = 0 };
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct timeval rtv = { .tv_sec = 5, .tv_usec = 0 };
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));

    char req[2048];
    size_t have = 0;
    while (have < sizeof(req) - 1) {
        ssize_t g = recv(c, req + have, sizeof(req) - 1 - have, 0);
        if (g <= 0) break;
        have += (size_t)g;
        req[have] = 0;
        if (strstr(req, "\r\n\r\n") || strstr(req, "\n\n")) break;
    }
    req[have] = 0;

    char path[256] = "";
    if (sscanf(req, "GET %255s", path) != 1) {
        send_str(c, "HTTP/1.0 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        goto out;
    }
    char *q = strchr(path, '?');
    if (q) *q = 0;

    if (!strcmp(path, "/") || !strcmp(path, "/stream")) {
        if (send_str(c, "HTTP/1.0 200 OK\r\n"
                        "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n"
                        "Cache-Control: no-store\r\n"
                        "Access-Control-Allow-Origin: *\r\n"
                        "Connection: close\r\n\r\n"))
            goto out;
        clients_add(1);
        unsigned long last = 0;
        for (;;) {
            struct jframe *f = take_newer(&last, FRAME_WAIT_S);
            if (!f) break;
            char h[96];
            snprintf(h, sizeof(h), "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %zu\r\n\r\n", f->len);
            int bad = send_str(c, h) || write_full(c, f->data, f->len) || send_str(c, "\r\n");
            fr_put(f);
            if (bad) break;
        }
        clients_add(-1);
    } else if (!strcmp(path, "/snapshot")) {
        unsigned long last;
        pthread_mutex_lock(&mtx);
        last = frame_seq;              /* insist on a frame encoded after this request */
        pthread_mutex_unlock(&mtx);
        clients_add(1);
        struct jframe *f = take_newer(&last, 5);
        clients_add(-1);
        if (!f) {
            send_str(c, "HTTP/1.0 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        } else {
            char h[256];
            snprintf(h, sizeof(h), "HTTP/1.0 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n", f->len);
            if (!send_str(c, h)) write_full(c, f->data, f->len);
            fr_put(f);
        }
    } else {
        send_str(c, "HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    }
out:
    close(c);
    pthread_mutex_lock(&mtx);
    nconn--;
    pthread_mutex_unlock(&mtx);
    return NULL;
}

static void *accept_thread(void *arg)
{
    int ls = (int)(intptr_t)arg;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 256 * 1024);
    for (;;) {
        int c = accept4(ls, NULL, NULL, SOCK_CLOEXEC);
        if (c < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            perror("accept");
            usleep(100000);
            continue;
        }
        pthread_mutex_lock(&mtx);
        int full = nconn >= MAX_CLIENTS;
        if (!full) { nconn++; total_clients++; }
        pthread_mutex_unlock(&mtx);
        if (full) {
            send_str(c, "HTTP/1.0 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            close(c);
            continue;
        }
        pthread_t th;
        if (pthread_create(&th, &at, client_thread, (void *)(intptr_t)c) != 0) {
            close(c);
            pthread_mutex_lock(&mtx);
            nconn--;
            pthread_mutex_unlock(&mtx);
        }
    }
    return NULL;
}

static int http_start(int port)
{
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) { perror("socket"); return -1; }
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((unsigned short)port);
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) { perror("bind"); close(s); return -1; }
    if (listen(s, 16) < 0) { perror("listen"); close(s); return -1; }

    /* helper threads must not take SIGTERM/SIGINT: the main thread handles them */
    sigset_t block, old;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGINT);
    pthread_sigmask(SIG_BLOCK, &block, &old);
    pthread_t th;
    int e = pthread_create(&th, NULL, accept_thread, (void *)(intptr_t)s);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    if (e) { fprintf(stderr, "FAIL: accept thread\n"); close(s); return -1; }
    pthread_detach(th);
    fprintf(stderr, "http: serving / /stream /snapshot on :%d (max %d clients)\n", port, MAX_CLIENTS);
    return s;
}
#include "rtp.h"

#ifdef TEST_FILE /* offline test: one still I420 frame at 30 fps with a moving bar, instead of /dev/video10 */
static unsigned char tf_buf[W * H * 3 / 2];
static int t_start(int fd, size_t need) { (void)fd; FILE *f = fopen(getenv("TEST_YUV"), "rb"); if (!f || fread(tf_buf, 1, need, f) != need) return -1; fclose(f); vb[0].p = tf_buf; return 0; }
static int t_dq(int fd, int *i) {
    (void)fd; static double next; static int k; if (next + 1 / 30.0 < now()) next = now() - 1 / 30.0; /* late */
    next += 1 / 30.0; while (!stop_flag && now() < next) usleep(500);
    if (stop_flag) return -2;
    for (int y = 100; y < 300; y++) memset(tf_buf + y * W + (k * 8) % 1800, k & 255, 100);
    k++; *i = 0; return 0;
}
#define cap_start t_start
#define cap_dq t_dq
#define cap_q(fd, i) 0
#define cap_stop(fd) ((void)0)
#endif

struct stream { const char *name; VideoEncoder *e; unsigned long n, bytes; double t, max; };

static int enc_open(struct stream *s, int codec, struct ScMemOpsS *mem, int q, int kbps, int gop)
{
    if (!(s->e = VideoEncCreate(codec))) goto bad;
    if (codec == VENC_CODEC_JPEG) {
        int mode = 0;
        VideoEncSetParameter(s->e, VENC_IndexParamJpegQuality, &q);
        VideoEncSetParameter(s->e, VENC_IndexParamJpegEncMode, &mode);
    } else {
        VencH264Param p; memset(&p, 0, sizeof p);
        p.sProfileLevel.nProfile = VENC_H264ProfileBaseline; p.sProfileLevel.nLevel = VENC_H264Level41;
        p.nFramerate = 30; p.nSrcFramerate = 30; p.nBitrate = kbps * 1000; p.nMaxKeyInterval = gop;
        p.nCodingMode = VENC_FRAME_CODING; p.sQPRange.nMinqp = 10; p.sQPRange.nMaxqp = 45;
        if (VideoEncSetParameter(s->e, VENC_IndexParamH264Param, &p)) goto bad;
        /* The picture is full range (0..255) with BT.601 maths, like JPEG. Without this flag browsers assume
         * 16..235 and stretch the contrast: 1.15 times more visible noise and clipped highlights. */
        VencH264VideoSignal g; memset(&g, 0, sizeof g);
        g.video_format = DEFAULT; g.full_range_flag = 1; g.matrix_coefficients = 6; g.transfer_characteristics = 13; /* BT.601, sRGB */
        g.src_colour_primaries = g.dst_colour_primaries = VENC_BT709;
        if (VideoEncSetParameter(s->e, VENC_IndexParamH264VideoSignal, &g)) fprintf(stderr, "h264: colour range flag not set\n");
    }
    VencBaseConfig c; memset(&c, 0, sizeof c);
    c.nInputWidth = c.nDstWidth = c.nStride = W; c.nInputHeight = c.nDstHeight = H;
    c.eInputFormat = VENC_PIXEL_YUV420P; c.memops = mem;
    if (VideoEncInit(s->e, &c)) goto bad;
    VencAllocateBufferParam a; memset(&a, 0, sizeof a);
    a.nBufferNum = 2; a.nSizeY = W * AH; a.nSizeC = W * AH / 2;
    if (AllocInputBuffer(s->e, &a)) goto bad;
    return 0;
bad:
    fprintf(stderr, "FAIL: %s encoder init\n", s->name);
    if (s->e) VideoEncDestroy(s->e);
    s->e = NULL;
    return -1;
}

/* Encode one I420 frame. On success the caller reads *out, then calls enc_done(). */
static int enc_frame(struct stream *s, const unsigned char *src, long long pts, VencInputBuffer *in, VencOutputBuffer *out)
{
    memset(in, 0, sizeof *in); memset(out, 0, sizeof *out);
    if (GetOneAllocInputBuffer(s->e, in)) { fprintf(stderr, "FAIL: %s input buffer\n", s->name); return -1; }
    memcpy(in->pAddrVirY, src, W * H);
    for (int k = 0; k < AH - H; k++) memcpy(in->pAddrVirY + W * (H + k), src + W * (H - 1), W);
    for (int pl = 0; pl < 2; pl++) {
        const unsigned char *q = src + W * H + pl * (W / 2) * (H / 2);
        unsigned char *d = in->pAddrVirC + pl * (W / 2) * (AH / 2);
        memcpy(d, q, (W / 2) * (H / 2));
        for (int k = 0; k < (AH - H) / 2; k++) memcpy(d + (W / 2) * (H / 2 + k), q + (W / 2) * (H / 2 - 1), W / 2);
    }
    in->nPts = pts;
    int r = FlushCacheAllocInputBuffer(s->e, in) || AddOneInputBuffer(s->e, in);
    if (!r) {
        double a = now(); r = VideoEncodeOneFrame(s->e); a = now() - a;
        s->t += a; if (a > s->max) s->max = a;
        AlreadyUsedInputBuffer(s->e, in);
        if (!r) r = GetOneBitstreamFrame(s->e, out);
    }
    if (r) { fprintf(stderr, "FAIL: %s encode, frame %lu\n", s->name, s->n); ReturnOneAllocInputBuffer(s->e, in); return -1; }
    s->n++; s->bytes += out->nSize0 + out->nSize1;
    return 0;
}
static void enc_done(struct stream *s, VencInputBuffer *in, VencOutputBuffer *out)
{
    FreeOneBitStreamFrame(s->e, out);
    ReturnOneAllocInputBuffer(s->e, in);
}

/* RTP sender thread: pacing must not delay the encoders. One frame in flight, one waiting. */
static struct { unsigned char d[4 << 20]; size_t n; uint32_t ts; } au[2];
static int au_w, au_r, au_count;
static pthread_mutex_t smtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t scv = PTHREAD_COND_INITIALIZER;
static double send_max; static unsigned long late;
static void *send_thread(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&smtx);
    for (;;) {
        while (!au_count) pthread_cond_wait(&scv, &smtx);
        int k = au_r;
        pthread_mutex_unlock(&smtx);
        double a = now(); rtp_frame(au[k].ts, au[k].d, au[k].n); a = now() - a;
        pthread_mutex_lock(&smtx);
        if (a > send_max) send_max = a;
        au_r ^= 1; au_count--;
    }
    return NULL;
}
/* Returns 0 if queued, 1 if the sender is too far behind (the frame is lost, a key frame is needed), -1 = too big. */
static int send_au(const VencHeaderData *h, int key, const VencOutputBuffer *o, uint32_t ts)
{
    size_t hn = key ? h->nLength : 0;
    if (hn + o->nSize0 + o->nSize1 > sizeof au[0].d) return -1;
    pthread_mutex_lock(&smtx);
    int full = au_count == 2, k = au_w;
    pthread_mutex_unlock(&smtx);
    if (full) { late++; return 1; }
    memcpy(au[k].d, h->pBuffer, hn);
    memcpy(au[k].d + hn, o->pData0, o->nSize0);
    if (o->nSize1) memcpy(au[k].d + hn + o->nSize0, o->pData1, o->nSize1);
    au[k].n = hn + o->nSize0 + o->nSize1; au[k].ts = ts;
    pthread_mutex_lock(&smtx); au_w ^= 1; au_count++; pthread_cond_signal(&scv); pthread_mutex_unlock(&smtx);
    return 0;
}

/* Is a UDP socket bound to this port? MediaMTX opens it only while it has a viewer. */
static int udp_bound(int port)
{
    FILE *f = fopen("/proc/net/udp", "re"); char l[256]; unsigned p; int r = 0;
    if (!f) return 0;
    while (!r && fgets(l, sizeof l, f)) if (sscanf(l, " %*d: %*x:%x", &p) == 1 && (int)p == port) r = 1;
    fclose(f);
    return r;
}

static void stats(struct stream *s, double el)
{
    if (s->n) fprintf(stderr, "%s: %lu frames in %.0f s, enc avg %.2f max %.2f ms, %.1f KiB/frame\n",
                      s->name, s->n, el, s->t * 1e3 / s->n, s->max * 1e3, s->bytes / 1024.0 / s->n);
    s->n = s->bytes = 0; s->t = s->max = 0;
}

#ifndef CAM_NO_MAIN /* tools/h264-tune uses the encoder functions only */
int main(int argc, char **argv)
{
    if (argc != 6) { fprintf(stderr, "usage: %s JPEG_QUALITY HTTP_PORT H264_KBPS RTP_PORT GOP\n", argv[0]); return 2; }
    int q = atoi(argv[1]), port = atoi(argv[2]), kbps = atoi(argv[3]), rport = atoi(argv[4]), gop = atoi(argv[5]);
    if (q < 1 || q > 100 || port < 1 || port > 65535 || kbps < 500 || kbps > 40000 || rport < 1 || rport > 65535 || gop < 1 || gop > 300) return 2;
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = on_sig; /* no SA_RESTART: DQBUF returns EINTR */
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    int rc = 2, fd = -1, started = 0;
    struct stream J = { .name = "jpeg" }, V = { .name = "h264" };
    VencHeaderData hdr; memset(&hdr, 0, sizeof hdr);
    struct ScMemOpsS *mem = MemAdapterGetOpsS();
    if (!mem || CdcMemOpen(mem) != 0) { fprintf(stderr, "FAIL: memory adapter\n"); return 2; }
    if (enc_open(&J, VENC_CODEC_JPEG, mem, q, 0, 0)) goto done;
    if (!enc_open(&V, VENC_CODEC_H264, mem, 0, kbps, gop)) {
        pthread_t th; sigset_t b, o; sigemptyset(&b); sigaddset(&b, SIGTERM); sigaddset(&b, SIGINT);
        pthread_sigmask(SIG_BLOCK, &b, &o);
        int bad = VideoEncGetParameter(V.e, VENC_IndexParamH264SPSPPS, &hdr) || !hdr.nLength || rtp_open(rport)
                  || pthread_create(&th, NULL, send_thread, NULL);
        pthread_sigmask(SIG_SETMASK, &o, NULL);
        if (bad) { fprintf(stderr, "FAIL: h264 setup\n"); VideoEncDestroy(V.e); V.e = NULL; }
    }
    if (!V.e) fprintf(stderr, "h264 is OFF, MJPEG only\n");
    fd = open(
#ifdef TEST_FILE
        "/dev/null",
#else
        "/dev/video10",
#endif
        O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open /dev/video10"); goto done; }
    started = 1;
    if (cap_start(fd, W * H * 3 / 2) != 0) goto done;
    if (http_start(port) < 0) goto done;

    double t0 = now(), rep = t0, chk = 0;
    int live = 0, need_key = 1, skip = 0;
    rc = 0;
    while (!stop_flag) {
        int jn, i, r;
        for (int idle = 0;; idle = 1) { /* VE idle while nobody watches */
            if (now() - chk > 0.5 || idle) {
                int l = V.e && udp_bound(rport); chk = now();
                if (l != live) { fprintf(stderr, "h264: %s\n", l ? "viewer connected" : "no viewers"); need_key = 1; }
                live = l;
            }
            pthread_mutex_lock(&mtx);
            if (idle && !nclients && !live && !stop_flag) {
                struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
                dl.tv_nsec += 250000000; if (dl.tv_nsec >= 1000000000) { dl.tv_nsec -= 1000000000; dl.tv_sec++; }
                pthread_cond_timedwait(&cv_clients, &mtx, &dl);
            }
            jn = nclients;
            pthread_mutex_unlock(&mtx);
            if (jn || live || stop_flag) { if (idle) skip = 2; break; } /* drop stale frames after idling */
        }
        if (stop_flag) break;
        if ((r = cap_dq(fd, &i)) == -2) break;
        if (r) { rc = 3; break; }
        double tf = now() - t0;
        VencInputBuffer in; VencOutputBuffer out;
        if (skip) skip--;
        else {
            if (live) {
                int one = 1, bad = 0;
                if (need_key) VideoEncSetParameter(V.e, VENC_IndexParamForceKeyFrame, &one);
                if (!(bad = enc_frame(&V, vb[i].p, (long long)(tf * 1e6), &in, &out))) {
                    size_t sc = rtp_sc(out.pData0, 0, out.nSize0);
                    int key = sc + 3 < out.nSize0 && (out.pData0[sc + 3] & 31) == 5;
                    if (key || !need_key) {
                        int s = send_au(&hdr, key, &out, (uint32_t)(uint64_t)(tf * 90000));
                        need_key = s != 0;
                    }
                    enc_done(&V, &in, &out);
                }
                if (bad) { fprintf(stderr, "h264 is OFF until restart, MJPEG only\n"); VideoEncDestroy(V.e); V.e = NULL; live = 0; }
            }
            if (jn) {
                if (enc_frame(&J, vb[i].p, (long long)(tf * 1e6), &in, &out)) rc = 6;
                else { publish_frame(&out); enc_done(&J, &in, &out); }
            }
        }
        if (cap_q(fd, i)) rc = 3;
        if (rc) break;
        if (now() - rep >= 300) {
            stats(&V, now() - rep); stats(&J, now() - rep);
            if (late || rtp_err) fprintf(stderr, "rtp: late %lu, send errors %lu (total)\n", late, rtp_err);
            rep = now();
        }
    }
    stats(&V, now() - rep); stats(&J, now() - rep);
    fprintf(stderr, "final: rtp packets %lu, errors %lu, late %lu, send max %.1f ms, rc=%d\n", rtp_pkts, rtp_err, late, send_max * 1e3, rc);
done:
    if (started) cap_stop(fd);
    if (V.e) VideoEncDestroy(V.e);
    if (J.e) VideoEncDestroy(J.e);
    CdcMemClose(mem);
    return rc;
}
#endif
