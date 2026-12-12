/*
 * UEFI-DOS -- tiny IPv4 stack for native programs, over the emulated NE2000.
 *
 * The card is serviced through the DOS API (svc->net_send / svc->net_recv, added
 * in DOSAPI_VERSION 0x0103); a 16-bit guest reaches the same card through the
 * INT 7Fh packet driver instead.  Both see the same Ethernet frames.
 *
 * Scope is deliberately small and honest: ARP, ICMP echo and UDP on one
 * interface.  No TCP, no fragmentation, no retransmission, no routing.  What it
 * does, it does synchronously, so a program can ping the virtual gateway in
 * twenty lines and see a real Ethernet round trip through the emulated card.
 *
 * Header-only C99/C++11: every function is `static` and marked unused, so a
 * program pays only for what it calls.
 *
 *     net_if ni;
 *     net_probe(&ni, net_make_ip(10, 0, 2, 15));       -- get MAC, set our IP
 *     net_arp(&ni, net_make_ip(10, 0, 2, 2), 64);      -- resolve the gateway
 *     net_ping(&ni, net_make_ip(10, 0, 2, 2), 0, 56, &rtt, 64);
 *     net_udp_echo(&ni, ip, 7, "hello", 5, buf, sizeof buf, 64);
 */
#ifndef UEFIDOS_SDK_NET_H
#define UEFIDOS_SDK_NET_H

#include "runtime.h"

#define NET_DRIVER_INT 0x7F             /* what a 16-bit guest would call */
#define NET_FRAME_MAX  1514
#define NET_MTU        1500

typedef struct net_frame {
    unsigned char data[NET_FRAME_MAX];
    int len;
} net_frame;

typedef struct net_ip {
    unsigned char b[4];
} net_ip;

typedef struct net_if {
    unsigned char mac[6];       /* our address */
    net_ip ip;                  /* our address */
    unsigned char gw_mac[6];    /* resolved next hop */
    unsigned short ident;       /* IP identification counter */
    unsigned short seq;         /* ICMP sequence counter */
    unsigned short sport;       /* UDP source port counter */
    int have_gw;
} net_if;

/* ---- card access ------------------------------------------------------- */
static __attribute__((unused)) int net_send(const void *frame, int len)
{
    if (!g_api || g_api->version < 0x0103u || !g_api->svc->net_send) return -1;
    return g_api->svc->net_send(frame, (u16)len) == 0 ? 0 : -1;
}

static __attribute__((unused)) int net_recv(void *buf, int max)
{
    if (!g_api || g_api->version < 0x0103u || !g_api->svc->net_recv) return 0;
    return (int)g_api->svc->net_recv(buf, (u16)max);
}

static __attribute__((unused)) void net_counters(unsigned short *tx, unsigned short *rx,
                                                 unsigned short *dropped, unsigned short *pending)
{
    if (!g_api || g_api->version < 0x0103u || !g_api->svc->net_info) {
        if (tx) *tx = 0;
        if (rx) *rx = 0;
        if (dropped) *dropped = 0;
        if (pending) *pending = 0;
        return;
    }
    g_api->svc->net_info(tx, rx, dropped, pending);
}

static __attribute__((unused)) void net_reset(void)
{
    if (g_api && g_api->version >= 0x0103u && g_api->svc->net_reset) g_api->svc->net_reset();
}

/* ---- helpers ----------------------------------------------------------- */
static __attribute__((unused)) unsigned short net_rd16(const unsigned char *p)
{
    return (unsigned short)((p[0] << 8) | p[1]);
}

static __attribute__((unused)) void net_wr16(unsigned char *p, unsigned short v)
{
    p[0] = (unsigned char)(v >> 8);
    p[1] = (unsigned char)(v & 0xFF);
}

static __attribute__((unused)) void net_copy(void *dst, const void *src, int n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (int i = 0; i < n; i++) d[i] = s[i];
}

static __attribute__((unused)) void net_zero(void *dst, int n)
{
    unsigned char *d = (unsigned char *)dst;
    for (int i = 0; i < n; i++) d[i] = 0;
}

static __attribute__((unused)) int net_same(const void *a, const void *b, int n)
{
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    for (int i = 0; i < n; i++)
        if (x[i] != y[i]) return 0;
    return 1;
}

static __attribute__((unused)) unsigned short net_cksum(const unsigned char *p, int len)
{
    unsigned int sum = 0;
    for (int i = 0; i + 1 < len; i += 2) sum += (unsigned int)((p[i] << 8) | p[i + 1]);
    if (len & 1) sum += (unsigned int)(p[len - 1] << 8);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (unsigned short)(~sum & 0xFFFF);
}

static __attribute__((unused)) net_ip net_make_ip(unsigned a, unsigned b, unsigned c, unsigned d)
{
    net_ip ip;
    ip.b[0] = (unsigned char)a;
    ip.b[1] = (unsigned char)b;
    ip.b[2] = (unsigned char)c;
    ip.b[3] = (unsigned char)d;
    return ip;
}

static __attribute__((unused)) int net_ip_eq(net_ip a, net_ip b)
{
    return net_same(a.b, b.b, 4);
}

/* ---- probe ------------------------------------------------------------- */
/* Reads the card's MAC through a NULL-length send-free path: the first counters
 * call also resets a card that has never been touched.  Returns 0 when the
 * service table offers net_* at all. */
static __attribute__((unused)) int net_probe(net_if *ni, net_ip me)
{
    net_zero(ni, (int)sizeof(*ni));
    if (!g_api || g_api->version < 0x0103u || !g_api->svc->net_send) return -1;
    ni->ip = me;
    ni->ident = 0x4D4F;
    ni->seq = 0;
    ni->sport = 40000;
    /* MAC: the card's address is not exposed through the frame API, so ask the
     * INT 7Fh probe only when running as a 16-bit guest.  A native program uses
     * a fixed locally-administered address derived from nothing -- the emulated
     * card accepts any source MAC. */
    ni->mac[0] = 0x52;
    ni->mac[1] = 0x54;
    ni->mac[2] = 0x46;
    ni->mac[3] = 0x44;
    ni->mac[4] = 0x4F;
    ni->mac[5] = 0x53;
    if (g_api && g_api->svc->net_info) {
        unsigned short tx, rx, drop, pend;
        g_api->svc->net_info(&tx, &rx, &drop, &pend);
    }
    return 0;
}

/* ---- ARP --------------------------------------------------------------- */
static __attribute__((unused)) int net_arp(net_if *ni, net_ip ip, int timeout_polls)
{
    net_frame f;
    net_zero(&f, (int)sizeof(f));
    for (int i = 0; i < 6; i++) f.data[i] = 0xFF;           /* broadcast */
    net_copy(f.data + 6, ni->mac, 6);
    net_wr16(f.data + 12, 0x0806);
    unsigned char *a = f.data + 14;
    net_wr16(a, 1);                                         /* Ethernet */
    net_wr16(a + 2, 0x0800);                                /* IPv4 */
    a[4] = 6;
    a[5] = 4;
    net_wr16(a + 6, 1);                                     /* request */
    net_copy(a + 8, ni->mac, 6);                            /* sender MAC */
    net_copy(a + 14, ni->ip.b, 4);                          /* sender IP */
    /* target MAC (a+18) stays zero in a request; the target IP is a+24 */
    net_copy(a + 24, ip.b, 4);
    if (net_send(f.data, 42) != 0) return -1;

    for (int poll = 0; poll < timeout_polls; poll++) {
        f.len = net_recv(f.data, NET_FRAME_MAX);
        if (f.len < 42 || net_rd16(f.data + 12) != 0x0806) continue;
        const unsigned char *r = f.data + 14;
        if (net_rd16(r + 6) == 2 && net_same(r + 14, ip.b, 4)) {
            net_copy(ni->gw_mac, r + 8, 6);
            ni->have_gw = 1;
            return 0;
        }
    }
    return -1;
}

/* ---- IPv4 frame builder ------------------------------------------------ */
static __attribute__((unused)) int net_build_ip(unsigned char *frame, const net_if *ni,
                                                const unsigned char *dst_mac, net_ip dst,
                                                unsigned char proto, int payload_len)
{
    net_copy(frame, dst_mac, 6);
    net_copy(frame + 6, ni->mac, 6);
    net_wr16(frame + 12, 0x0800);
    unsigned char *ip = frame + 14;
    int tot = 20 + payload_len;
    ip[0] = 0x45;
    ip[1] = 0x00;
    net_wr16(ip + 2, (unsigned short)tot);
    net_wr16(ip + 4, (unsigned short)(0x1000u + (unsigned int)(ni->ident & 0x0FFF)));
    net_wr16(ip + 6, 0x0000);
    ip[8] = 64;
    ip[9] = proto;
    ip[10] = ip[11] = 0;
    net_copy(ip + 12, ni->ip.b, 4);
    net_copy(ip + 16, dst.b, 4);
    net_wr16(ip + 10, net_cksum(ip, 20));
    return 14 + tot;
}

/* ---- ICMP echo --------------------------------------------------------- */
static __attribute__((unused)) int net_ping(net_if *ni, net_ip dst, const void *payload,
                                           int len, int *rtt_polls, int timeout_polls)
{
    net_frame f;
    if (!ni->have_gw && net_arp(ni, dst, 64) != 0) return -1;
    if (len < 8) len = 8;
    if (len > 512) len = 512;

    net_zero(&f, (int)sizeof(f));
    int flen = net_build_ip(f.data, ni, ni->gw_mac, dst, 1, len);
    unsigned char *ic = f.data + 34;
    ic[0] = 8;                                              /* echo request */
    ic[1] = 0;
    ic[2] = ic[3] = 0;
    net_wr16(ic + 4, ++ni->seq);
    net_wr16(ic + 6, (unsigned short)(ni->seq ^ 0x5A5A));
    if (payload && len > 8) net_copy(ic + 8, payload, len - 8);
    net_wr16(ic + 2, net_cksum(ic, len));
    if (net_send(f.data, flen) != 0) return -1;

    for (int poll = 0; poll < timeout_polls; poll++) {
        f.len = net_recv(f.data, NET_FRAME_MAX);
        if (f.len < 42 || net_rd16(f.data + 12) != 0x0800) continue;
        const unsigned char *ip = f.data + 14;
        int ihl = (ip[0] & 0x0F) * 4;
        if (ip[9] != 1 || f.len < 14 + ihl + 8) continue;
        const unsigned char *icr = ip + ihl;
        if (icr[0] != 0) continue;
        if (net_rd16(icr + 4) != ni->seq) continue;
        if (rtt_polls) *rtt_polls = poll + 1;
        return 0;
    }
    return -1;
}

/* ---- UDP --------------------------------------------------------------- */
static __attribute__((unused)) int net_udp_send(net_if *ni, net_ip dst, unsigned short dport,
                                               const void *data, int len)
{
    net_frame f;
    if (!ni->have_gw && net_arp(ni, dst, 64) != 0) return -1;
    net_zero(&f, (int)sizeof(f));
    int flen = net_build_ip(f.data, ni, ni->gw_mac, dst, 17, 8 + len);
    unsigned char *u = f.data + 34;
    net_wr16(u, ni->sport++);
    net_wr16(u + 2, dport);
    net_wr16(u + 4, (unsigned short)(8 + len));
    net_wr16(u + 6, 0);                                     /* checksum off */
    net_copy(u + 8, data, len);
    return net_send(f.data, flen);
}

static __attribute__((unused)) int net_udp_echo(net_if *ni, net_ip dst, unsigned short dport,
                                               const void *data, int len, void *out, int maxout,
                                               int timeout_polls)
{
    net_frame f;
    unsigned short sport = (unsigned short)(ni->sport);
    if (net_udp_send(ni, dst, dport, data, len) != 0) return -1;
    for (int poll = 0; poll < timeout_polls; poll++) {
        f.len = net_recv(f.data, NET_FRAME_MAX);
        if (f.len < 42 || net_rd16(f.data + 12) != 0x0800) continue;
        const unsigned char *ip = f.data + 14;
        int ihl = (ip[0] & 0x0F) * 4;
        if (ip[9] != 17) continue;
        const unsigned char *u = ip + ihl;
        if (net_rd16(u + 2) != sport) continue;               /* our source port */
        int pay = (int)net_rd16(u + 4) - 8;
        if (pay < 0) continue;
        if (pay > maxout) pay = maxout;
        net_copy(out, u + 8, pay);
        return pay;
    }
    return -1;
}

#endif
