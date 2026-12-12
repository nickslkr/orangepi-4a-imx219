// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Nick Sl
/* Offline H.264 settings test on a recorded I420 sequence.
 * h264_tune IN.yuv OUT.h264 KBPS base|main|high GOP MAXQP IQP_OFFSET(-99 = not set) VUI(0|1) */
#define CAM_NO_MAIN
#include "../../userspace/camserver/camserver.c"
int main(int c, char **v) {
    if (c != 9) return 2;
    struct ScMemOpsS *mem = MemAdapterGetOpsS(); if (!mem || CdcMemOpen(mem)) return 1;
    struct stream s = { .name = "h264" }; int rc = 1, p0 = v[4][0];
    if (!(s.e = VideoEncCreate(VENC_CODEC_H264))) return 1;
    VencH264Param p; memset(&p, 0, sizeof p);
    p.sProfileLevel.nProfile = p0 == 'h' ? VENC_H264ProfileHigh : p0 == 'm' ? VENC_H264ProfileMain : VENC_H264ProfileBaseline;
    p.sProfileLevel.nLevel = VENC_H264Level41; p.bEntropyCodingCABAC = p0 != 'b';
    p.nFramerate = p.nSrcFramerate = 30; p.nBitrate = atoi(v[3]) * 1000; p.nMaxKeyInterval = atoi(v[5]);
    p.nCodingMode = VENC_FRAME_CODING; p.sQPRange.nMinqp = 10; p.sQPRange.nMaxqp = atoi(v[6]);
    if (VideoEncSetParameter(s.e, VENC_IndexParamH264Param, &p)) goto out;
    int io = atoi(v[7]); if (io != -99) fprintf(stderr, "iqp offset rc=%d\n", VideoEncSetParameter(s.e, VENC_IndexParamIQpOffset, &io));
    if (atoi(v[8])) {
        VencH264VideoSignal g; memset(&g, 0, sizeof g);
        g.video_format = DEFAULT; g.full_range_flag = 1; g.transfer_characteristics = 13; g.matrix_coefficients = 6;
        g.src_colour_primaries = g.dst_colour_primaries = VENC_BT709;
        fprintf(stderr, "vui rc=%d\n", VideoEncSetParameter(s.e, VENC_IndexParamH264VideoSignal, &g));
    }
    VencBaseConfig b; memset(&b, 0, sizeof b);
    b.nInputWidth = b.nDstWidth = b.nStride = W; b.nInputHeight = b.nDstHeight = H; b.eInputFormat = VENC_PIXEL_YUV420P; b.memops = mem;
    if (VideoEncInit(s.e, &b)) goto out;
    VencAllocateBufferParam a; memset(&a, 0, sizeof a); a.nBufferNum = 2; a.nSizeY = W * AH; a.nSizeC = W * AH / 2;
    if (AllocInputBuffer(s.e, &a)) goto out;
    VencHeaderData h; memset(&h, 0, sizeof h); VideoEncGetParameter(s.e, VENC_IndexParamH264SPSPPS, &h);
    FILE *i = fopen(v[1], "rb"), *o = fopen(v[2], "wb"); if (!i || !o) goto out;
    fwrite(h.pBuffer, 1, h.nLength, o);
    static unsigned char f[W * H * 3 / 2]; size_t mk = 0, mp = 0;
    VencInputBuffer in; VencOutputBuffer u;
    while (fread(f, 1, sizeof f, i) == sizeof f) {
        if (enc_frame(&s, f, s.n * 33333LL, &in, &u)) goto out;
        size_t n = u.nSize0 + u.nSize1, k = rtp_sc(u.pData0, 0, u.nSize0); int key = (u.pData0[k + 3] & 31) == 5;
        fwrite(u.pData0, 1, u.nSize0, o); if (u.nSize1) fwrite(u.pData1, 1, u.nSize1, o);
        if (key && n > mk) mk = n; if (!key && s.n > 10 && n > mp) mp = n;
        enc_done(&s, &in, &u);
    }
    fclose(o); rc = 0;
    printf("enc %.2f/%.2f ms, key max %zu KiB, P max %zu KiB, %.2f Mbit/s", s.t * 1e3 / s.n, s.max * 1e3, mk >> 10, mp >> 10, s.bytes * 8.0 * 30 / s.n / 1e6);
out:
    if (s.e) VideoEncDestroy(s.e); CdcMemClose(mem); return rc;
}
