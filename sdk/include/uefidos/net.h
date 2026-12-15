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
    int medium;                 /* net_medium(); -1 when the service is absent */
} net_if;

/* ---- where are we actually running? ------------------------------------ *
 * "network works" means two very different things in the emulator's own LAN
 * and on a cable, and a test that cannot tell them apart is a test that lies.
 * net_medium() returns bit 0 = physical wire, bit 1 = link up, bit 2 = a
 * firmware NIC was found but has no carrier, and the
 * firmware-NIC stage in the upper byte (see net_stage_name()). */
#define NET_MEDIUM_WIRE  0x01
#define NET_MEDIUM_LINK  0x02
/* The firmware NIC exists and we read its MAC, but it has no carrier -- on a
 * laptop that is the Wi-Fi adapter, which SNP never reports a link for.  The
 * packets then stay on the in-emulator LAN so the programs still run. */
#define NET_MEDIUM_NIC_DOWN 0x04
#define NET_MEDIUM_STAGE(m) (((m) >> 8) & 0x3F)

static __attribute__((unused)) int net_medium(void)
{
    if (!g_api || g_api->version < 0x0105u || !g_api->svc->net_media) return -1;
    return (int)(g_api->svc->net_media() & 0x3FFFu);
}

static __attribute__((unused)) const char *net_stage_name(int st)
{
    switch (st) {
    case 0:  return "not opened yet";
    case 1:  return "no boot services (host build)";
    case 2:  return "the firmware publishes no EFI_SIMPLE_NETWORK";
    case 3:  return "SNP instance found but incompletely implemented";
    case 4:  return "SNP found but its address is not 6 bytes";
    case 5:  return "opened (Start + Initialize + filters)";
    default: return "unknown";
    }
}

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
/* Asks the card who it is (DOS API 1.04, `net_mac`) and records the address a
 * program wants to use.  Before 1.04 the MAC is not reachable from a native
 * program, so a locally-administered constant is used -- that works against the
 * emulated card, which accepts any source address, but on real silicon the peer
 * answers the address from the request and the NIC drops frames addressed to
 * somebody else.  Ask instead of guessing. */
static __attribute__((unused)) int net_probe(net_if *ni, net_ip me)
{
    net_zero(ni, (int)sizeof(*ni));
    if (!g_api || g_api->version < 0x0103u || !g_api->svc->net_send) return -1;
    ni->ip = me;
    ni->ident = 0x4D4F;
    ni->seq = 0;
    ni->sport = 40000;
    ni->mac[0] = 0x52;
    ni->mac[1] = 0x54;
    ni->mac[2] = 0x46;
    ni->mac[3] = 0x44;
    ni->mac[4] = 0x4F;
    ni->mac[5] = 0x53;
    if (g_api->version >= 0x0104u && g_api->svc->net_mac) {
        unsigned char real[6];
        if (g_api->svc->net_mac(real) == 0) net_copy(ni->mac, real, 6);
    }
    if (g_api && g_api->svc->net_info) {
        unsigned short tx, rx, drop, pend;
        g_api->svc->net_info(&tx, &rx, &drop, &pend);
    }
    ni->medium = net_medium();
    return 0;
}

/* The card's MAC only, with no address assumed.  Returns 0 on success. */
static __attribute__((unused)) int net_card_mac(unsigned char *mac6)
{
    net_if ni;
    if (net_probe(&ni, net_make_ip(0, 0, 0, 0)) != 0) return -1;
    net_copy(mac6, ni.mac, 6);
    return 0;
}

/* ---- DHCP client ------------------------------------------------------- *
 * A DISCOVER broadcast from 0.0.0.0 to 255.255.255.255, which is the one test
 * that has to know no address at all -- so it is the test that can be run on a
 * LAN nobody described to us.  What makes it usable on real hardware is the
 * MAC from net_probe(): a server answers the address that was in the request. */
#define NET_DHCP_CLIENT_PORT 68
#define NET_DHCP_SERVER_PORT 67

/* defined further down, next to the other frame builders */
static __attribute__((unused)) int net_build_ip(unsigned char *frame, const net_if *ni,
                                                const unsigned char *dst_mac, net_ip dst,
                                                unsigned char proto, int payload_len);

typedef struct net_lease {
    unsigned char xid[4];
    net_ip yiaddr;              /* the address we were offered */
    net_ip mask;                /* option 1 */
    net_ip router;              /* option 3, the next hop to talk to */
    net_ip dns;                 /* option 6 */
    net_ip server;              /* option 54 */
    int have_mask, have_router, have_dns, have_server;
} net_lease;

static __attribute__((unused)) unsigned long net_ticks(void)
{
    if (g_api && g_api->svc->get_ticks) return (unsigned long)g_api->svc->get_ticks();
    return 0;
}

/* Parse one frame: is it a DHCP OFFER for our transaction? */
static __attribute__((unused)) int net_dhcp_offer(const unsigned char *frame, int len,
                                                 const unsigned char *xid, net_lease *lease)
{
    if (len < 14 + 20 + 8 + 240) return -1;
    if (net_rd16(frame + 12) != 0x0800) return -1;
    const unsigned char *ip = frame + 14;
    if ((ip[0] >> 4) != 4 || ip[9] != 17) return -1;
    int ihl = (ip[0] & 0x0F) * 4;
    if (ihl < 20) return -1;
    const unsigned char *u = ip + ihl;
    if (net_rd16(u) != NET_DHCP_SERVER_PORT || net_rd16(u + 2) != NET_DHCP_CLIENT_PORT) return -1;
    const unsigned char *b = u + 8;
    if (b[0] != 2) return -1;                               /* BOOTREPLY only */
    if (!net_same(b + 4, xid, 4)) return -1;                /* our transaction */
    if (b[236] != 0x63 || b[237] != 0x82 || b[238] != 0x53 || b[239] != 0x63) return -1;
    int blen = (int)net_rd16(u + 4) - 8;
    if (blen > len - 14 - ihl - 8) blen = len - 14 - ihl - 8;
    int offer = 0;
    net_copy(lease->yiaddr.b, b + 16, 4);
    for (int i = 240; i + 1 < blen; ) {
        int c = b[i];
        if (c == 255) break;
        if (c == 0) { i++; continue; }
        int l = b[i + 1];
        if (i + 2 + l > blen) break;
        if (c == 53 && l >= 1 && b[i + 2] == 2) offer = 1;         /* OFFER */
        else if (c == 1 && l == 4) { net_copy(lease->mask.b, b + i + 2, 4); lease->have_mask = 1; }
        else if (c == 3 && l >= 4) { net_copy(lease->router.b, b + i + 2, 4); lease->have_router = 1; }
        else if (c == 6 && l >= 4) { net_copy(lease->dns.b, b + i + 2, 4); lease->have_dns = 1; }
        else if (c == 54 && l == 4) { net_copy(lease->server.b, b + i + 2, 4); lease->have_server = 1; }
        i += 2 + l;
    }
    return offer ? 0 : -1;
}

/* Ask for an address, retransmitting a DISCOVER about once a second.
 * `max_ticks` is in 55 ms BIOS ticks (180 = ~10 s).  Returns 0 on an OFFER. */
static __attribute__((unused)) int net_dhcp(net_if *ni, net_lease *lease, unsigned long max_ticks)
{
    net_frame tx, rx;
    net_if zero_if;
    net_ip any = net_make_ip(0, 0, 0, 0);
    net_ip bcast = net_make_ip(255, 255, 255, 255);
    unsigned char bmac[6];
    const int blen = 300;

    if (!g_api || g_api->version < 0x0103u || !g_api->svc->net_send) return -1;
    net_zero(lease, (int)sizeof(*lease));
    lease->xid[0] = 0x55; lease->xid[1] = 0x45;             /* "UED1" */
    lease->xid[2] = 0x44; lease->xid[3] = 0x31;
    for (int i = 0; i < 6; i++) bmac[i] = 0xFF;

    net_zero(&tx, (int)sizeof(tx));
    zero_if = *ni;
    zero_if.ip = any;                                       /* a DISCOVER has no source */
    int flen = net_build_ip(tx.data, &zero_if, bmac, bcast, 17, 8 + blen);
    unsigned char *u = tx.data + 34;
    net_wr16(u, NET_DHCP_CLIENT_PORT);
    net_wr16(u + 2, NET_DHCP_SERVER_PORT);
    net_wr16(u + 4, (unsigned short)(8 + blen));
    net_wr16(u + 6, 0);                                     /* checksum off */
    unsigned char *b = u + 8;
    b[0] = 1;                                               /* BOOTREQUEST */
    b[1] = 1;                                               /* Ethernet */
    b[2] = 6;                                               /* address length */
    net_copy(b + 4, lease->xid, 4);
    b[10] = 0x80;                                           /* broadcast the reply */
    net_copy(b + 28, ni->mac, 6);                           /* chaddr */
    b[236] = 0x63; b[237] = 0x82; b[238] = 0x53; b[239] = 0x63;
    b[240] = 53; b[241] = 1; b[242] = 1;                    /* DHCP DISCOVER */
    b[243] = 255;                                           /* end of options */

    unsigned long t0 = net_ticks();
    for (;;) {
        if (net_send(tx.data, flen) != 0) return -1;
        unsigned long until = net_ticks() + 18;             /* ~1 s per attempt */
        for (;;) {
            int n = net_recv(rx.data, NET_FRAME_MAX);
            if (n > 0 && net_dhcp_offer(rx.data, n, lease->xid, lease) == 0) return 0;
            unsigned long now = net_ticks();
            if (now >= until) break;
            if (max_ticks && now - t0 >= max_ticks) return -1;
        }
        if (max_ticks && net_ticks() - t0 >= max_ticks) return -1;
    }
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

/* ---- DNS --------------------------------------------------------------- *
 * One A-record lookup through the server DHCP handed us -- the last protocol
 * most programs touch first, and the only one that needs a name rather than an
 * address.  The query is a single UDP datagram; the parser walks the answer
 * section and skips compressed names, which is all a resolver needs to skip.
 *
 * Note there is no name that exists on every LAN, so NETBOOT resolves a name
 * only when it is told one (`--dns NAME`) and otherwise treats the answer as
 * information, not a verdict.  The wait is measured in BIOS ticks (55 ms) and
 * not in polls: see the comment on the retry loop. */
static __attribute__((unused)) int net_dns_build(unsigned char *q, int id, const char *name,
                                                 int *qlen)
{
    int n = 0;
    q[n++] = (unsigned char)(id >> 8);
    q[n++] = (unsigned char)(id & 0xFF);
    q[n++] = 0x01; q[n++] = 0x00;          /* RD */
    q[n++] = 0x00; q[n++] = 0x01;          /* QDCOUNT = 1 */
    q[n++] = 0x00; q[n++] = 0x00;          /* ANCOUNT */
    q[n++] = 0x00; q[n++] = 0x00;          /* NSCOUNT */
    q[n++] = 0x00; q[n++] = 0x00;          /* ARCOUNT */
    const char *s = name;
    for (;;) {
        const char *dot = s;
        while (*dot && *dot != '.') dot++;
        int lab = (int)(dot - s);
        if (lab <= 0 || lab > 63) return -1;
        if (n + 1 + lab > 250) return -1;
        q[n++] = (unsigned char)lab;
        for (int i = 0; i < lab; i++) q[n++] = (unsigned char)s[i];
        if (!*dot) break;
        s = dot + 1;
    }
    q[n++] = 0x00;                         /* root label */
    q[n++] = 0x00; q[n++] = 0x01;          /* QTYPE = A */
    q[n++] = 0x00; q[n++] = 0x01;          /* QCLASS = IN */
    *qlen = n;
    return 0;
}

/* Walk the answer section of a reply.  Returns 0 and fills `out` when an A
 * record for the first question is found. */
static __attribute__((unused)) int net_dns_parse(const unsigned char *d, int len, int id,
                                                 net_ip *out)
{
    if (len < 12) return -1;
    if (((d[0] << 8) | d[1]) != (id & 0xFFFF)) return -1;
    if (!(d[2] & 0x80)) return -1;                        /* not a response */
    if ((d[3] & 0x0F) != 0) return -1;                    /* rcode != NOERROR */
    int qd = (d[4] << 8) | d[5];
    int an = (d[6] << 8) | d[7];
    int p = 12;
    for (int i = 0; i < qd; i++) {                        /* skip questions */
        while (p < len && d[p]) {
            if ((d[p] & 0xC0) == 0xC0) { p += 2; break; }
            p += 1 + d[p];
        }
        if (p < len && !d[p]) p++;
        p += 4;                                           /* type + class */
        if (p > len) return -1;
    }
    for (int i = 0; i < an; i++) {                        /* answers */
        if (p >= len) return -1;
        if ((d[p] & 0xC0) == 0xC0) p += 2;
        else {
            while (p < len && d[p]) p += 1 + d[p];
            p++;
        }
        if (p + 10 > len) return -1;
        int type = (d[p] << 8) | d[p + 1];
        int rdlen = (d[p + 8] << 8) | d[p + 9];
        p += 10;
        if (p + rdlen > len) return -1;
        if (type == 1 && rdlen == 4) {
            for (int k = 0; k < 4; k++) out->b[k] = d[p + k];
            return 0;
        }
        p += rdlen;
    }
    return -1;
}

static __attribute__((unused)) int net_dns(net_if *ni, net_ip server, const char *name,
                                           net_ip *out, unsigned long max_ticks)
{
    unsigned char q[264];
    net_frame f;
    int qlen = 0;
    if (!ni || !name || !out) return -1;
    int id = (int)(ni->ident ^ (ni->seq << 8) ^ 0x5A5A);
    if (net_dns_build(q, id, name, &qlen) != 0) return -1;
    if (!max_ticks) max_ticks = 55;                       /* ~3 s */
    unsigned short sport = ni->sport;                     /* net_udp_send uses it */
    if (net_udp_send(ni, server, 53, q, qlen) != 0) return -1;

    /* Wait on the BIOS tick, not on the poll counter.  A poll is microseconds
     * and a real resolver is tens of milliseconds: a poll-bounded wait burns
     * its whole budget before the answer could possibly arrive, which looks
     * exactly like "no server" on hardware while passing against a canned
     * reply.  One query is retried every second until the budget expires. */
    unsigned long t0 = net_ticks();
    unsigned long next_send = t0 + 18;
    for (;;) {
        f.len = net_recv(f.data, NET_FRAME_MAX);
        if (f.len >= 42 && net_rd16(f.data + 12) == 0x0800) {
            const unsigned char *ip = f.data + 14;
            int ihl = (ip[0] & 0x0F) * 4;
            if (ip[9] == 17) {
                const unsigned char *u = ip + ihl;
                if (net_rd16(u) == 53 && net_rd16(u + 2) == sport) {
                    int pay = (int)net_rd16(u + 4) - 8;
                    if (pay > 0 && pay <= 512 && net_dns_parse(u + 8, pay, id, out) == 0)
                        return 0;
                }
            }
        }
        unsigned long now = net_ticks();
        if (max_ticks && now - t0 >= max_ticks) return -1;
        if (now >= next_send) {
            net_udp_send(ni, server, 53, q, qlen);
            next_send = now + 18;
        }
    }
}

/* ---- TCP: one connection, in order, no options ------------------------- */
/* Enough TCP to fetch http://<host>/ with a GET: open (SYN, SYN-ACK, ACK),
 * send, receive, close.  No options, no window scaling, no reassembly -- a
 * segment that is not the next expected one is answered with the ACK we have
 * and dropped, and the peer retransmits.  Every wait is bounded by the BIOS
 * tick, because a poll counter is microseconds and a network is not (1.24.1's
 * DNS bug was exactly that).
 *
 * Sequence bookkeeping: `snd_nxt` is the sequence number of the next byte we
 * will send, so a SYN or FIN consumes one number and data consumes its length.
 * `rcv_nxt` is the next byte we expect from the peer. */
#define NET_TCP_FIN 0x01
#define NET_TCP_SYN 0x02
#define NET_TCP_RST 0x04
#define NET_TCP_PSH 0x08
#define NET_TCP_ACK 0x10
#define NET_TCP_MSS 1400

typedef struct net_conn {
    net_ip peer;
    unsigned short dport;
    unsigned short sport;
    unsigned long snd_nxt;
    unsigned long rcv_nxt;
    int state;                    /* 0 closed, 1 SYN sent, 2 established, 3 peer closed */
    /* One segment's worth of received bytes.  A real server sends segments of
     * up to a full MSS, which is usually bigger than the caller's buffer, so the
     * data is taken off the wire whole and handed out in pieces: dropping an
     * oversized segment instead means ACKing nothing and waiting for ever while
     * the peer retransmits it. */
    unsigned char rx[NET_TCP_MSS];
    int rx_len;
    int rx_pos;
} net_conn;

static __attribute__((unused)) unsigned int net_add_words(unsigned int sum,
                                                         const unsigned char *p, int len)
{
    for (int i = 0; i + 1 < len; i += 2) sum += (unsigned int)((p[i] << 8) | p[i + 1]);
    if (len & 1) sum += (unsigned int)(p[len - 1] << 8);
    return sum;
}

static __attribute__((unused)) unsigned short net_tcp_cksum(const net_if *ni, net_ip dst,
                                                           const unsigned char *seg, int len)
{
    unsigned int sum = 0;
    sum = net_add_words(sum, ni->ip.b, 4);
    sum = net_add_words(sum, dst.b, 4);
    sum += 6;                                               /* protocol */
    sum += (unsigned int)len;                               /* TCP length */
    sum = net_add_words(sum, seg, len);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (unsigned short)(~sum & 0xFFFF);
}

static __attribute__((unused)) int net_tcp_emit(net_if *ni, net_conn *c, unsigned char flags,
                                               unsigned long seq, const void *data, int len)
{
    net_frame f;
    if (len < 0 || len > NET_TCP_MSS) return -1;
    if (!ni->have_gw && net_arp(ni, c->peer, 64) != 0) return -1;
    net_zero(&f, (int)sizeof(f));
    int flen = net_build_ip(f.data, ni, ni->gw_mac, c->peer, 6, 20 + len);
    unsigned char *t = f.data + 34;
    unsigned long s = seq, a = c->rcv_nxt;
    net_wr16(t, c->sport);
    net_wr16(t + 2, c->dport);
    t[4] = (unsigned char)(s >> 24); t[5] = (unsigned char)(s >> 16);
    t[6] = (unsigned char)(s >> 8);  t[7] = (unsigned char)s;
    t[8] = (unsigned char)(a >> 24); t[9] = (unsigned char)(a >> 16);
    t[10] = (unsigned char)(a >> 8); t[11] = (unsigned char)a;
    t[12] = 0x50;                                           /* 5 words, no options */
    t[13] = flags;
    net_wr16(t + 14, NET_TCP_MSS);                          /* window = one segment */
    net_wr16(t + 16, 0);
    net_wr16(t + 18, 0);
    if (len > 0) net_copy(t + 20, data, len);
    net_wr16(t + 16, net_tcp_cksum(ni, c->peer, t, 20 + len));
    return net_send(f.data, flen);
}

/* One non-blocking look at the wire.  Returns the payload length (0 for a
 * segment with no data), or -1 when nothing for this connection was queued. */
static int g_tcp_dbg_seg;
static int g_tcp_dbg_firstlen;
static unsigned char g_tcp_dbg_first[16];

static __attribute__((unused)) void net_tcp_debug(int *seg, int *firstlen, unsigned char *first)
{
    if (seg) *seg = g_tcp_dbg_seg;
    if (firstlen) *firstlen = g_tcp_dbg_firstlen;
    if (first) net_copy(first, g_tcp_dbg_first, 16);
}

static __attribute__((unused)) int net_tcp_poll(net_if *ni, net_conn *c,
                                               unsigned char *buf, int max,
                                               unsigned char *flags, unsigned long *seq)
{
    net_frame f;
    (void)ni;                                               /* the card is the API's */
    f.len = net_recv(f.data, NET_FRAME_MAX);
    if (f.len < 42 || net_rd16(f.data + 12) != 0x0800) return -1;
    const unsigned char *ip = f.data + 14;
    int ihl = (ip[0] & 0x0F) * 4;
    if (ip[9] != 6 || f.len < 14 + ihl + 20) return -1;
    if (!net_same(ip + 12, c->peer.b, 4)) return -1;
    const unsigned char *t = ip + ihl;
    if (net_rd16(t) != c->dport || net_rd16(t + 2) != c->sport) return -1;
    int hlen = (t[12] >> 4) * 4;
    int dlen = (int)net_rd16(ip + 2) - ihl - hlen;
    if (hlen < 20 || dlen < 0) return -1;
    if (flags) *flags = t[13];
    if (seq) *seq = ((unsigned long)t[4] << 24) | ((unsigned long)t[5] << 16) |
                    ((unsigned long)t[6] << 8) | (unsigned long)t[7];
    if (dlen > max) return -1;
    if (dlen > 0 && buf) net_copy(buf, t + hlen, dlen);
    g_tcp_dbg_seg++;
    if (dlen > 0 && g_tcp_dbg_firstlen == 0) {
        g_tcp_dbg_firstlen = dlen > 16 ? 16 : dlen;
        net_copy(g_tcp_dbg_first, t + hlen, g_tcp_dbg_firstlen);
    }
    return dlen;
}

static __attribute__((unused)) int net_tcp_open(net_if *ni, net_ip peer, unsigned short dport,
                                               net_conn *c, unsigned long max_ticks)
{
    if (!ni || !c) return -1;
    net_zero(c, (int)sizeof(*c));
    c->peer = peer;
    c->dport = dport;
    c->sport = ni->sport++;
    if (!ni->have_gw && net_arp(ni, peer, 64) != 0) return -1;
    if (!max_ticks) max_ticks = 110;                        /* ~6 s */
    unsigned long iss = 0x40000000u + ((unsigned long)(ni->sport & 0x0FFF) << 8);
    c->snd_nxt = iss + 1;                                   /* the SYN took one */
    c->rcv_nxt = 0;
    c->state = 1;
    unsigned long t0 = net_ticks();
    unsigned long next_syn = t0;
    while ((long)(net_ticks() - t0) < (long)max_ticks) {
        unsigned long now = net_ticks();
        if ((long)(now - next_syn) >= 0) {
            if (net_tcp_emit(ni, c, NET_TCP_SYN, iss, 0, 0) != 0) return -1;
            next_syn = now + 18;
        }
        unsigned char fl = 0;
        unsigned long seq = 0;
        int n = net_tcp_poll(ni, c, 0, 0, &fl, &seq);
        if (n < 0) continue;
        if (fl & NET_TCP_RST) return -2;
        if ((fl & (NET_TCP_SYN | NET_TCP_ACK)) == (NET_TCP_SYN | NET_TCP_ACK)) {
            c->rcv_nxt = seq + 1;
            c->state = 2;
            net_tcp_emit(ni, c, NET_TCP_ACK, c->snd_nxt, 0, 0);
            return 0;
        }
    }
    return -1;
}

static __attribute__((unused)) int net_tcp_send(net_if *ni, net_conn *c,
                                               const void *data, int len)
{
    const unsigned char *p = (const unsigned char *)data;
    int sent = 0;
    if (c->state != 2) return -1;
    while (sent < len) {
        int n = len - sent;
        if (n > NET_TCP_MSS) n = NET_TCP_MSS;
        if (net_tcp_emit(ni, c, NET_TCP_PSH | NET_TCP_ACK, c->snd_nxt, p + sent, n) != 0)
            return -1;
        c->snd_nxt += (unsigned long)n;
        sent += n;
    }
    return sent;
}

/* Waits up to max_ticks for payload: >0 bytes copied, 0 timeout,
 * -1 the peer closed, -2 the peer reset. */
static __attribute__((unused)) int net_tcp_recv(net_if *ni, net_conn *c,
                                               void *buf, int max, unsigned long max_ticks)
{
    unsigned char *out = (unsigned char *)buf;
    if (max <= 0) return 0;
    for (;;) {
        /* Anything left over from the last segment is served first. */
        if (c->rx_pos < c->rx_len) {
            int n = c->rx_len - c->rx_pos;
            if (n > max) n = max;
            net_copy(out, c->rx + c->rx_pos, n);
            c->rx_pos += n;
            return n;
        }
        if (c->state == 3) return -1;
        if (!max_ticks) max_ticks = 55;
        unsigned long t0 = net_ticks();
        int got = 0;
        while ((long)(net_ticks() - t0) <= (long)max_ticks) {
            unsigned char fl = 0;
            unsigned long seq = 0;
            int n = net_tcp_poll(ni, c, c->rx, NET_TCP_MSS, &fl, &seq);
            if (n < 0) continue;
            if (fl & NET_TCP_RST) { c->state = 0; return -2; }
            if (fl & NET_TCP_SYN) continue;                 /* a stale SYN-ACK */
            if (seq != c->rcv_nxt) {
                /* out of order, or a retransmission of what we already have */
                net_tcp_emit(ni, c, NET_TCP_ACK, c->snd_nxt, 0, 0);
                continue;
            }
            c->rcv_nxt += (unsigned long)n;
            if (fl & NET_TCP_FIN) c->rcv_nxt += 1;
            net_tcp_emit(ni, c, NET_TCP_ACK, c->snd_nxt, 0, 0);
            if (fl & NET_TCP_FIN) c->state = 3;
            if (n > 0) {
                c->rx_len = n;
                c->rx_pos = 0;
                got = 1;
                break;
            }
            if (c->state == 3) return -1;
        }
        if (!got) return 0;
    }
}

static __attribute__((unused)) void net_tcp_close(net_if *ni, net_conn *c)
{
    if (c->state == 2) {
        net_tcp_emit(ni, c, NET_TCP_FIN | NET_TCP_ACK, c->snd_nxt, 0, 0);
        c->snd_nxt += 1;
    }
    c->state = 0;
}

/* Does this look like a dotted quad?  `--http 10.0.2.2` needs no resolver. */
static __attribute__((unused)) int net_parse_ip(const char *s, net_ip *out)
{
    int part = 0;
    unsigned char v[4];
    int seen = 0;
    net_zero(v, 4);
    for (const char *p = s; ; p++) {
        if (*p >= '0' && *p <= '9') {
            int d = *p - '0';
            if (seen > 2) return -1;
            v[part] = (unsigned char)(v[part] * 10 + d);
            seen++;
        } else if (*p == '.' && seen) {
            if (part >= 3) return -1;
            part++;
            seen = 0;
        } else if (*p == 0 && part == 3 && seen) {
            break;
        } else {
            return -1;
        }
    }
    net_copy(out->b, v, 4);
    return 0;
}

/* GET /path from `host` (a name or a dotted quad) and collect the answer.
 * Returns the number of bytes collected (>= 0), or -1 when the connection
 * never opened.  The status line is left at the front of `out`. */
static __attribute__((unused)) int net_http_get(net_if *ni, const char *host, const char *path,
                                               net_ip dns, char *out, int maxout,
                                               unsigned long max_ticks)
{
    net_ip server;
    net_conn c;
    if (!ni || !host || !out || maxout < 16) return -1;
    if (net_parse_ip(host, &server) != 0) {
        if (net_ip_eq(dns, net_make_ip(0, 0, 0, 0))) return -1;
        if (net_dns(ni, dns, host, &server, 110) != 0) return -1;
    }
    if (net_tcp_open(ni, server, 80, &c, max_ticks ? max_ticks : 110) != 0) return -1;
    if (!path || !*path) path = "/";
    char req[256];
    int rl = 0;
    const char *part = "GET ";
    while (*part) req[rl++] = *part++;
    for (const char *p = path; *p && rl < 120; p++) req[rl++] = *p;
    part = " HTTP/1.0\r\nHost: ";
    while (*part && rl < 180) req[rl++] = *part++;
    for (const char *p = host; *p && rl < 220; p++) req[rl++] = *p;
    part = "\r\nUser-Agent: UEFI-DOS\r\nConnection: close\r\n\r\n";
    while (*part && rl < (int)sizeof(req)) req[rl++] = *part++;
    if (net_tcp_send(ni, &c, req, rl) < 0) {
        net_tcp_close(ni, &c);
        return -1;
    }
    int total = 0;
    int idle = 0;
    while (total < maxout - 1) {
        int n = net_tcp_recv(ni, &c, out + total, maxout - 1 - total, 6);
        if (n > 0) {
            total += n;
            idle = 0;
            if (total >= maxout - 1) break;
            continue;
        }
        if (n < 0) break;                                   /* closed or reset */
        if (++idle >= 3) break;                             /* nothing more coming */
    }
    out[total] = 0;
    net_tcp_close(ni, &c);
    return total;
}

#endif
