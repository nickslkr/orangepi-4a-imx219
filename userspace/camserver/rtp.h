// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Nick Sl
/* Minimal H.264 -> RTP (RFC 6184, single NAL + FU-A) sender. Large frames are spread over time, not sent as one burst. */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <stdint.h>
#include <time.h>
#define RTP_MAX 1180
static int rtp_fd = -1; static uint16_t rtp_seq; static uint32_t rtp_ssrc = 0x219a523;
static unsigned long rtp_pkts, rtp_err; static int rtp_gap_us;
static int rtp_open(int port) {
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    rtp_fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    return rtp_fd < 0 ? -1 : connect(rtp_fd, (struct sockaddr *)&a, sizeof a);
}
static void rtp_pkt(uint32_t ts, int mark, const uint8_t *h, int hn, const uint8_t *d, size_t n) {
    uint8_t b[12 + 2 + RTP_MAX] = { 0x80, (uint8_t)(96 | (mark ? 0x80 : 0)), rtp_seq >> 8, (uint8_t)rtp_seq, ts >> 24, ts >> 16, ts >> 8, ts,
                                    rtp_ssrc >> 24, (uint8_t)(rtp_ssrc >> 16), (uint8_t)(rtp_ssrc >> 8), (uint8_t)rtp_ssrc };
    memcpy(b + 12, h, hn); memcpy(b + 12 + hn, d, n);
    if (send(rtp_fd, b, 12 + hn + n, 0) < 0) rtp_err++;
    rtp_seq++;
    if (++rtp_pkts % 8 == 0 && rtp_gap_us) { struct timespec t = { 0, rtp_gap_us * 1000L }; nanosleep(&t, NULL); }
}
static void rtp_nal(uint32_t ts, int mark, const uint8_t *d, size_t n) {
    if (n <= RTP_MAX) { rtp_pkt(ts, mark, NULL, 0, d, n); return; }
    uint8_t h[2] = { (uint8_t)((d[0] & 0xe0) | 28), (uint8_t)((d[0] & 0x1f) | 0x80) };
    d++; n--;
    while (n) {
        size_t k = n > RTP_MAX - 2 ? RTP_MAX - 2 : n;
        if (k == n) h[1] |= 0x40;
        rtp_pkt(ts, mark && k == n, h, 2, d, k);
        h[1] &= 0x7f; d += k; n -= k;
    }
}
/* next start code at or after i (index of 00 00 01), or n */
static size_t rtp_sc(const uint8_t *d, size_t i, size_t n) {
    for (; i + 3 <= n; i++) if (!d[i] && !d[i + 1] && d[i + 2] == 1) return i;
    return n;
}
/* one access unit in Annex B format; ts = 90 kHz */
static void rtp_frame(uint32_t ts, const uint8_t *d, size_t n) {
    size_t groups = n / (RTP_MAX * 8) + 1;
    rtp_gap_us = groups > 1 ? (int)(10000 / groups) : 0; /* spread over about 10 ms */
    if (rtp_gap_us > 1000) rtp_gap_us = 1000;
    size_t i = rtp_sc(d, 0, n);
    while (i < n) {
        size_t s = i + 3, e = rtp_sc(d, s, n), t = e;
        while (t > s && !d[t - 1]) t--; /* trailing zeros belong to the next start code */
        if (t > s) rtp_nal(ts, e >= n, d + s, t - s);
        i = e;
    }
}
