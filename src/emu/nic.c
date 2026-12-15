/*
 * UEFI-DOS -- emulated NE2000 (DP8390) and a deterministic virtual LAN.
 *
 * There is no host network underneath: the card is wired to a small virtual
 * segment, 10.0.2.0/24, with the guest at 10.0.2.15 and the "gateway" at
 * 10.0.2.2 (the same addressing QEMU's user-mode network uses, so documentation
 * and packet captures read the same way).  The gateway answers:
 *
 *   ARP request for 10.0.2.2      -> ARP reply
 *   ICMP echo request to .2       -> echo reply (payload preserved)
 *   UDP datagram to .2 port 7     -> echo of the payload
 *
 * That is enough to prove the whole path -- guest stack, packet driver, DP8390
 * registers, ring buffer, RX interrupt flag -- on any machine with no cabling,
 * and it cannot depend on whether the firmware's own SNP has a link.  Bridging
 * the same card to EFI_SIMPLE_NETWORK (raw Ethernet in, raw Ethernet out) is the
 * next step and needs no change above this layer.
 *
 * The guest reaches it two ways:
 *
 *   * NE2000 register programming at I/O base 0x300 (page 0 and page 1
 *     registers, remote DMA through the data port), polling ISR -- no IRQ
 *     needed, which keeps a buggy guest driver from wedging the timer;
 *   * INT 7Fh, a packet-driver-style call gate (see the function list below).
 *
 * Interrupts are deliberately not used: the packet driver polls, our own stack
 * polls, and nothing in the emulator's timer path can then be re-entered by a
 * card interrupt.
 *
 * Register model, for anyone comparing against a real NE2000:
 *   page 0: CR 00 PSTART 01 PSTOP 02 BNRY 03 TPSR 04 TBCR0 05 TBCR1 06 ISR 07
 *           RSAR0 08 RSAR1 09 RBCR0 0A RBCR1 0B RCR 0C TCR 0D DCR 0E IMR 0F
 *   page 1: PAR0..5 01..06  CURR 07  MAR0..7 08..0F
 *   data port 0x310, remote DMA selected by CR bits RD0 (0x08, NIC->host) and
 *   RD1 (0x10, host->NIC); CR ends at 0x22 (page 0, start) when the count runs
 *   out, exactly like the silicon.
 */
#include "uefidos.h"
#include "plat.h"
#include "emu/emu.h"
#include "emu/nic.h"

#define NIC_BASE   0x300
#define NIC_MEM    0x4000           /* buffer window: 0x4000..0x7FFF */
#define NIC_MEM_SZ 0x4000
#define MAC_SIZE   6

/* CR bits */
#define CR_STP 0x01
#define CR_STA 0x02
#define CR_TXP 0x04
#define CR_RD0 0x08                 /* remote DMA: NIC -> host */
#define CR_RD1 0x10                 /* remote DMA: host -> NIC */
#define CR_PS  0xC0
#define CR_START 0x22               /* page 0, start, no DMA */

/* ISR bits */
#define ISR_PRX 0x01
#define ISR_PTX 0x02
#define ISR_RXE 0x04
#define ISR_TXE 0x08
#define ISR_OVW 0x10

#define VNET_GUEST_IP0 10
#define VNET_GUEST_IP1 0
#define VNET_GUEST_IP2 2
#define VNET_GUEST_IP3 15
#define VNET_HOST_IP3  2

static u8 g_mem[NIC_MEM_SZ];
static u8 g_cr, g_pstart, g_pstop, g_bnry, g_tpsr, g_tbcr0, g_tbcr1;
static u8 g_isr, g_imr, g_rcr, g_tcr, g_dcr = 0x48, g_cur;
static u8 g_par[MAC_SIZE] = {0x52, 0x54, 0x46, 0x44, 0x4F, 0x53};  /* "RTFDOS" */
static u8 g_mar[8];
static u16 g_rsar, g_rbcr;
static u16 g_dma_pos;
static int g_dma_dir;               /* 0 idle, 1 NIC->host, 2 host->NIC */

static unsigned long g_tx_frames, g_rx_frames, g_tx_bytes, g_rx_bytes;
static unsigned long g_arp_rx, g_icmp_rx, g_udp_rx, g_dropped;
static u8 g_last_tx[32];   /* head of the last frame, for NET diagnostics */
static u8 g_last_tpa[4];
static int g_match, g_puts;
static int g_last_tx_len;
static int g_nic_ready;

static const u8 g_host_mac[MAC_SIZE] = {0x52, 0x55, 0x44, 0x4F, 0x53, 0x01};

/* ---- physical wire ----------------------------------------------------- *
 * When the firmware publishes an EFI_SIMPLE_NETWORK_PROTOCOL the card stops
 * being virtual: frames leave through plat_net_send() and arrive through
 * plat_net_recv(), and the in-emulator LAN (ARP/ICMP/UDP/DHCP answers) stays
 * out of the way.  The choice is made once, on the first reset, because that
 * is where plat_net_mac() hands over the hardware address. */
static int  g_wire;                  /* 1 = the firmware NIC is the wire */
static int  g_wire_down;              /* NIC present, no carrier (Wi-Fi) */
static u32  g_wire_poll_ms;          /* plat_ticks_ms() of the last poll */
static int  g_wire_polled;           /* 1 once g_wire_poll_ms is meaningful */
static unsigned g_wire_skip;         /* polls skipped inside one millisecond */
static unsigned long g_wire_tx, g_wire_rx, g_wire_tx_err, g_wire_rx_err;
static unsigned long g_dhcp_rx;
static u8   g_wire_buf[1514];

/* ---- helpers ----------------------------------------------------------- */
/* The NE2000 ring header is little-endian (DP8390 datasheet); every field in
 * ARP/IPv4/ICMP/UDP on the wire is big-endian.  Two pairs, no ambiguity. */
static u16 rd16(const u8 *p) { return (u16)(p[0] | ((u16)p[1] << 8)); }
static u16 rd16be(const u8 *p) { return (u16)(((u16)p[0] << 8) | p[1]); }
static void wr16be(u8 *p, u16 v)
{
    p[0] = (u8)(v >> 8);
    p[1] = (u8)(v & 0xFF);
}
static void wr16(u8 *p, u16 v)
{
    p[0] = (u8)(v & 0xFF);
    p[1] = (u8)(v >> 8);
}

/* Internet checksum over a buffer (one's complement, big-endian field order). */
static u16 ip_checksum(const u8 *p, int len)
{
    u32 sum = 0;
    for (int i = 0; i + 1 < len; i += 2) sum += (u32)((p[i] << 8) | p[i + 1]);
    if (len & 1) sum += (u32)(p[len - 1] << 8);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (u16)(~sum & 0xFFFF);
}


static void mem_copy(void *dst, const void *src, int n)
{
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    for (int i = 0; i < n; i++) d[i] = s[i];
}

/* Decide, once, whether this card is virtual or wired to the firmware NIC. */
static void nic_pick_media(void)
{
    u8 mac[MAC_SIZE];
    g_wire = 0;
    g_wire_down = 0;
    if (plat_net_present() && plat_net_mac(mac)) {
        mem_copy(g_par, mac, MAC_SIZE);
        if (plat_net_link()) g_wire = 1;
        else g_wire_down = 1;   /* a real NIC, but it has no carrier: on a
                                 * laptop that is the Wi-Fi adapter, and SNP
                                 * reports no link for it.  Frames stay on the
                                 * virtual LAN so the programs still run, and
                                 * the medium line says so out loud. */
    }
}

/* ---- ring buffer ------------------------------------------------------- */
static int ring_pages(void)
{
    int n = (int)g_pstop - (int)g_pstart;
    return n > 0 ? n : 1;
}

static int ring_free_pages(void)
{
    int pages = ring_pages();
    int free = (int)g_bnry - (int)g_cur - 1;
    while (free < 0) free += pages;
    return free;
}

/* Copy one received frame into the ring at CURR and advance CURR.  Layout is
 * the NE2000 one: 4-byte header (status, next page, length low, length high)
 * followed by the frame itself. */
static void nic_ring_put(const u8 *frame, int len)
{
    if (!g_nic_ready) { g_dropped++; return; }
    int total = len + 4;
    int pages = (total + 255) / 256;
    if (pages + 1 > ring_free_pages()) {
        g_isr |= ISR_OVW;           /* ring full: the driver is not keeping up */
        g_dropped++;
        return;
    }
    u16 at = (u16)(g_cur << 8);
    int next = (int)g_cur + pages;
    if (next >= (int)g_pstop) next = (int)g_pstart + (next - (int)g_pstop);
    if (at + total > NIC_MEM + NIC_MEM_SZ) { g_dropped++; return; }
    u8 *p = g_mem + (at - NIC_MEM);
    p[0] = 0x01;                    /* status: packet received, no error */
    p[1] = (u8)next;
    wr16(p + 2, (u16)total);   /* DP8390 ring header: little-endian */
    mem_copy(p + 4, frame, len);
    g_cur = (u8)next;
    g_isr |= ISR_PRX;
    g_rx_frames++;
    g_rx_bytes += (unsigned long)len;
}

/* Move whatever the wire has waiting into the ring.  Throttled to one poll per
 * millisecond: a guest that hammers the data port in a tight loop must not turn
 * every port read into a firmware call.
 *
 * The throttle alone deadlocks a fast reader, and that cost a debugging round:
 * a native client that calls net_recv() in a tight loop can burn its whole poll
 * budget (64 calls) inside a single millisecond, so the millisecond stamp never
 * changes and the wire is never touched again -- DHCP's reply arrived because
 * the DISCOVER itself took long enough, and the ARP reply that followed 3 ms
 * later did not.  So a repeat inside the same millisecond is skipped at most
 * WIRE_SKIP_EVERY-1 times: callers stay cheap, progress stays guaranteed. */
#define WIRE_SKIP_EVERY 8

static void nic_wire_poll(void)
{
    if (!g_wire || !g_nic_ready) return;
    u32 now = (u32)plat_ticks_ms();
    if (g_wire_polled && now == g_wire_poll_ms) {
        if (++g_wire_skip < WIRE_SKIP_EVERY) return;
    }
    g_wire_skip = 0;
    g_wire_poll_ms = now;
    g_wire_polled = 1;
    for (int i = 0; i < 8; i++) {
        int n = plat_net_recv(g_wire_buf, (int)sizeof g_wire_buf);
        if (n == 0) break;
        if (n < 0) { g_wire_rx_err++; break; }
        g_wire_rx++;
        nic_ring_put(g_wire_buf, n);
    }
}

static void nic_tx_record(const u8 *frame, int len)
{
    g_last_tx_len = len;
    for (int i = 0; i < 32 && i < len; i++) g_last_tx[i] = frame[i];
}

/* ---- DHCP server for the virtual LAN ----------------------------------- *
 * A DISCOVER is answered with an OFFER of 10.0.2.15/24, gateway and DNS
 * 10.0.2.2 -- exactly what QEMU's user-mode network hands out.  That makes a
 * DHCP client a test that is address-independent: it works in the harness, it
 * works on a wire that has a real server, and it fails loudly when a wire has
 * no server at all.  Returns the reply length, or 0 when not a DISCOVER. */
static int vnet_dhcp(const u8 *frame, int len, u8 *reply)
{
    if (len < 14 + 20 + 8 + 240) return 0;
    const u8 *ip = frame + 14;
    if ((ip[0] >> 4) != 4 || ip[9] != 17) return 0;
    int ihl = (ip[0] & 0x0F) * 4;
    if (ihl < 20) return 0;
    const u8 *udp = ip + ihl;
    if (rd16be(udp + 2) != 67) return 0;             /* DHCP server port */
    const u8 *b = udp + 8;
    int blen = (int)rd16be(udp + 4) - 8;
    if (blen < 244) return 0;
    if (b[0] != 1) return 0;                         /* BOOTREQUEST */
    if (b[236] != 0x63 || b[237] != 0x82 || b[238] != 0x53 || b[239] != 0x63)
        return 0;                                    /* no DHCP magic cookie */
    /* option 53 == 1 (DISCOVER) somewhere in the option list */
    int discover = 0;
    for (int i = 240; i + 1 < blen && i < 400; ) {
        u8 c = b[i];
        if (c == 255) break;
        if (c == 0) { i++; continue; }
        int l = b[i + 1];
        if (c == 53 && l >= 1 && i + 2 < blen && b[i + 2] == 1) discover = 1;
        i += 2 + l;
    }
    if (!discover) return 0;

    const int ylen = 280;                            /* BOOTP body incl. options */
    mem_copy(reply, frame + 6, 6);                   /* dst = the client */
    mem_copy(reply + 6, g_host_mac, 6);
    wr16be(reply + 12, 0x0800);
    u8 *o = reply + 14;                              /* IPv4 */
    u8 *u = o + 20;                                  /* UDP */
    u8 *d = u + 8;                                   /* BOOTP + DHCP */
    for (int i = 0; i < 14 + 20 + 8 + ylen - 14; i++) reply[14 + i] = 0;
    o[0] = 0x45;
    wr16be(o + 2, (u16)(20 + 8 + ylen));
    wr16be(o + 6, 0x4000);                           /* don't fragment */
    o[8] = 64;
    o[9] = 17;
    o[12] = VNET_GUEST_IP0; o[13] = VNET_GUEST_IP1;  /* src = server 10.0.2.2 */
    o[14] = VNET_GUEST_IP2; o[15] = VNET_HOST_IP3;
    o[16] = o[17] = o[18] = o[19] = 0xFF;            /* dst = broadcast */
    wr16be(o + 10, ip_checksum(o, 20));
    wr16be(u, 67);
    wr16be(u + 2, 68);
    wr16be(u + 4, (u16)(8 + ylen));
    wr16be(u + 6, 0);                                /* UDP checksum not used */
    d[0] = 2;                                        /* BOOTREPLY */
    d[1] = 1;                                        /* Ethernet */
    d[2] = 6;                                        /* address length */
    mem_copy(d + 4, b + 4, 4);                       /* xid: same transaction */
    mem_copy(d + 10, b + 10, 2);                     /* flags (broadcast bit) */
    d[16] = VNET_GUEST_IP0; d[17] = VNET_GUEST_IP1;  /* yiaddr = the offer */
    d[18] = VNET_GUEST_IP2; d[19] = VNET_GUEST_IP3;
    d[20] = VNET_GUEST_IP0; d[21] = VNET_GUEST_IP1;  /* siaddr = server id */
    d[22] = VNET_GUEST_IP2; d[23] = VNET_HOST_IP3;
    mem_copy(d + 28, b + 28, 16);                    /* chaddr */
    d[236] = 0x63; d[237] = 0x82; d[238] = 0x53; d[239] = 0x63;
    int k = 240;
    d[k++] = 53; d[k++] = 1; d[k++] = 2;             /* DHCP OFFER */
    d[k++] = 54; d[k++] = 4;                         /* server identifier */
    d[k++] = VNET_GUEST_IP0; d[k++] = VNET_GUEST_IP1;
    d[k++] = VNET_GUEST_IP2; d[k++] = VNET_HOST_IP3;
    d[k++] = 1; d[k++] = 4;                          /* subnet mask */
    d[k++] = 255; d[k++] = 255; d[k++] = 255; d[k++] = 0;
    d[k++] = 3; d[k++] = 4;                          /* router */
    d[k++] = VNET_GUEST_IP0; d[k++] = VNET_GUEST_IP1;
    d[k++] = VNET_GUEST_IP2; d[k++] = VNET_HOST_IP3;
    d[k++] = 6; d[k++] = 4;                          /* DNS */
    d[k++] = VNET_GUEST_IP0; d[k++] = VNET_GUEST_IP1;
    d[k++] = VNET_GUEST_IP2; d[k++] = VNET_HOST_IP3;
    d[k++] = 51; d[k++] = 4;                         /* lease time 86400 s */
    d[k++] = 0; d[k++] = 1; d[k++] = 0x51; d[k++] = 0x80;
    d[k++] = 255;                                    /* end of options */
    return 14 + 20 + 8 + ylen;
}

/* ---- the virtual LAN --------------------------------------------------- */
/* Answer one A query from the virtual LAN.  Every name resolves to the gateway,
 * which is all a client needs to prove its resolver path end to end: the query
 * leaves as UDP, the answer comes back as UDP, and the parser has to walk real
 * labels.  A real LAN has a real server; this one has a wire with an opinion. */
static int vnet_dns(const u8 *frame, int len, u8 *reply)
{
    const u8 *ip = frame + 14;
    int ihl = (ip[0] & 0x0F) * 4;
    int tot = (int)rd16be(ip + 2);
    const u8 *udp = ip + ihl;
    int plen = (int)rd16be(udp + 4) - 8;          /* DNS message length */
    if (plen < 12 || ihl + 8 + plen > tot || plen + 16 > 500) return 0;
    if (len < 14 + ihl + 8 + plen) return 0;
    const u8 *q = udp + 8;
    int p = 12;                                   /* walk the QNAME */
    while (p < plen && q[p]) {
        if ((q[p] & 0xC0) == 0xC0) { p += 2; break; }
        p += 1 + q[p];
    }
    if (p < plen && !q[p]) p++;
    p += 4;                                       /* QTYPE + QCLASS */
    if (p > plen) return 0;

    u8 *o = reply + 14;
    mem_copy(reply, g_host_mac, 6);
    mem_copy(reply + 6, g_par, 6);
    wr16be(reply + 12, 0x0800);
    mem_copy(o, ip, ihl + 8);                     /* reuse IP + UDP headers */
    mem_copy(o + 16, ip + 12, 4);                 /* src = gateway */
    mem_copy(o + 12, ip + 16, 4);                 /* dst = guest */
    o[8] = 64;
    int newtot = ihl + 8 + plen + 16;
    wr16be(o + 2, (u16)newtot);
    wr16be(o + 10, 0);
    wr16be(o + 10, ip_checksum(o, ihl));
    u8 *ou = o + ihl;
    u16 cport = rd16be(ou);                       /* the client's own port */
    wr16be(ou, 53);                               /* from the server */
    wr16be(ou + 2, cport);                        /* to the caller */
    wr16be(ou + 4, (u16)(8 + plen + 16));
    wr16be(ou + 6, 0);                            /* UDP checksum off */
    u8 *r = ou + 8;
    mem_copy(r, q, plen);
    r[2] = 0x81;                                  /* QR = 1, RD = 1 */
    r[3] = 0x80;                                  /* RA = 1, rcode = 0 */
    wr16be(r + 6, 1);                             /* ANCOUNT = 1 */
    wr16be(r + 8, 0);
    wr16be(r + 10, 0);
    u8 *a = r + plen;
    a[0] = 0xC0; a[1] = 0x0C;                     /* name -> offset 12 */
    wr16be(a + 2, 1);                             /* type A */
    wr16be(a + 4, 1);                             /* class IN */
    a[6] = 0; a[7] = 0; a[8] = 0; a[9] = 60;      /* TTL 60 s */
    wr16be(a + 10, 4);
    a[12] = VNET_GUEST_IP0;
    a[13] = VNET_GUEST_IP1;
    a[14] = VNET_GUEST_IP2;
    a[15] = VNET_HOST_IP3;
    return 14 + newtot;
}

/* ---- a TCP server with exactly one opinion ----------------------------- */
/* A real LAN has a web server; the virtual one answers a GET with a fixed
 * page.  That is enough to prove a client's whole TCP path (SYN / SYN-ACK /
 * ACK, data both ways, FIN) instead of only UDP.  State is kept for one
 * connection at a time, which is all a test needs. */
static struct {
    int  active;
    u16  sport, dport;                /* the client's source and destination */
    u32  our_seq, their_seq;
    int  replied, fin_sent;
} g_tcp_srv;

static u32 rd32be(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

static void wr32be(u8 *p, u32 v)
{
    p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v;
}

static u32 sum16(const u8 *p, int len, u32 sum)
{
    for (int i = 0; i + 1 < len; i += 2) sum += (u32)(((u16)p[i] << 8) | p[i + 1]);
    if (len & 1) sum += (u32)((u16)p[len - 1] << 8);
    return sum;
}

static u16 tcp_cksum(const u8 *src4, const u8 *dst4, const u8 *tcp, int len)
{
    u32 sum = 0;
    sum = sum16(src4, 4, sum);
    sum = sum16(dst4, 4, sum);
    sum += 6;                                  /* protocol */
    sum += (u32)len;
    sum = sum16(tcp, len, sum);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (u16)(~sum & 0xFFFF);
}

/* Builds eth + IPv4 + TCP (+ payload) answering `frame`, addresses swapped. */
static int tcp_build(const u8 *frame, u8 *reply, u16 sport, u16 dport,
                     u32 seq, u32 ackn, u8 flags, const u8 *payload, int plen)
{
    const u8 *ip = frame + 14;
    mem_copy(reply, frame + 6, 6);             /* dst = the guest */
    mem_copy(reply + 6, g_host_mac, 6);
    wr16be(reply + 12, 0x0800);
    u8 *o = reply + 14;
    int tot = 20 + 20 + plen;
    o[0] = 0x45; o[1] = 0;
    wr16be(o + 2, (u16)tot);
    wr16be(o + 4, 0x2000);
    wr16be(o + 6, 0);
    o[8] = 64;
    o[9] = 6;
    wr16be(o + 10, 0);
    mem_copy(o + 12, ip + 16, 4);              /* src = our address */
    mem_copy(o + 16, ip + 12, 4);              /* dst = the guest */
    wr16be(o + 10, ip_checksum(o, 20));
    u8 *t = o + 20;
    wr16be(t, sport);
    wr16be(t + 2, dport);
    wr32be(t + 4, seq);
    wr32be(t + 8, ackn);
    t[12] = 0x50;                              /* 5 words, no options */
    t[13] = flags;
    wr16be(t + 14, 4096);
    wr16be(t + 16, 0);
    wr16be(t + 18, 0);
    if (plen > 0) mem_copy(t + 20, payload, plen);
    wr16be(t + 16, tcp_cksum(o + 12, o + 16, t, 20 + plen));
    return 14 + tot;
}

/* The canned web site.  It is HTML on purpose: the browser's renderer, its
 * link list and its "--link N" path are only exercised by a document that has
 * tags, entities and anchors, and a plain-text hello page exercised none of
 * them.  There is no Content-Length: in HTTP/1.0 the end of a page is the FIN,
 * which is exactly what the client already waits for. */
static const char g_tcp_index[] =
    "HTTP/1.0 200 OK\r\n"
    "Content-Type: text/html\r\n"
    "\r\n"
    "<html><head><title>UEFI-DOS virtual LAN</title></head><body>\n"
    "<h1>UEFI-DOS virtual LAN</h1>\n"
    "<p>This page came from the emulated NE2000 ring &mdash; no cable was\n"
    "involved. Everything above the wire is the same code a real NIC uses.</p>\n"
    "<p>Try <a href=\"/hello.html\">the hello page</a> or\n"
    "<a href=\"/about.html\">about this LAN</a>.</p>\n"
    "<ul><li>DHCP gave the address<li>DNS answered the name\n"
    "<li>TCP carried the request</ul>\n"
    "</body></html>\n";

static const char g_tcp_hello[] =
    "HTTP/1.0 200 OK\r\n"
    "Content-Type: text/html\r\n"
    "\r\n"
    "<html><head><title>Hello from 10.0.2.2</title></head><body>\n"
    "<h1>Hello from 10.0.2.2</h1>\n"
    "<p>The link worked: a second request, a second connection.</p>\n"
    "</body></html>\n";

static const char g_tcp_about[] =
    "HTTP/1.0 200 OK\r\n"
    "Content-Type: text/html\r\n"
    "\r\n"
    "<html><head><title>About this LAN</title></head><body>\n"
    "<h1>About this LAN</h1>\n"
    "<p>10.0.2.0/24 lives inside the emulator; the gateway is 10.0.2.2.\n"
    "Remove the USB stick and this page still answers &mdash; that is the\n"
    "point, and why NETBOOT says which medium it is on.</p>\n"
    "</body></html>\n";

static const char g_tcp_page[] =
    "HTTP/1.0 200 OK\r\n"
    "Content-Type: text/plain\r\n"
    "Content-Length: 28\r\n"
    "\r\n"
    "UEFI-DOS virtual LAN: hello\n";

/* Which canned document does this request want?  A substring search over the
 * request bytes is all a three-page server needs. */
static int vnet_starts(const u8 *p, int len, const char *lit)
{
    int n = 0;
    while (lit[n]) n++;
    if (len < n) return 0;
    for (int i = 0; i < n; i++) if (p[i] != (u8)lit[i]) return 0;
    return 1;
}

static const char *vnet_pick_page(const u8 *req, int len)
{
    for (int i = 0; i < len; i++) {
        if (req[i] != '/') continue;
        if (vnet_starts(req + i, len - i, "/hello.html")) return g_tcp_hello;
        if (vnet_starts(req + i, len - i, "/about.html")) return g_tcp_about;
        if (i + 1 < len && req[i + 1] == ' ') return g_tcp_index;
        return g_tcp_page;
    }
    return g_tcp_page;
}

static int vnet_tcp(const u8 *frame, int len, u8 *reply)
{
    const u8 *ip = frame + 14;
    int ihl = (ip[0] & 0x0F) * 4;
    int tot = (int)rd16be(ip + 2);
    if (ihl < 20 || tot < ihl + 20 || 14 + tot > len) return 0;
    const u8 *t = ip + ihl;
    u16 sport = rd16be(t), dport = rd16be(t + 2);
    if (dport != 80) return 0;
    int hlen = (t[12] >> 4) * 4;
    int dlen = tot - ihl - hlen;
    if (hlen < 20 || dlen < 0) return 0;
    u32 seq = rd32be(t + 4);
    u8 flags = t[13];
    if (flags & 0x02) {                        /* SYN */
        g_tcp_srv.active = 1;
        g_tcp_srv.sport = sport;
        g_tcp_srv.dport = dport;
        g_tcp_srv.our_seq = 0x2A2A0001u;
        g_tcp_srv.their_seq = seq + 1;
        g_tcp_srv.replied = 0;
        g_tcp_srv.fin_sent = 0;
        int r = tcp_build(frame, reply, 80, sport, g_tcp_srv.our_seq,
                          g_tcp_srv.their_seq, 0x12 /* SYN|ACK */, 0, 0);
        g_tcp_srv.our_seq += 1;
        return r;
    }
    if (!g_tcp_srv.active || sport != g_tcp_srv.sport) return 0;
    if (flags & 0x04) {                        /* RST */
        g_tcp_srv.active = 0;
        return 0;
    }
    if (dlen > 0) {                            /* the request itself */
        g_tcp_srv.their_seq = seq + (u32)dlen;
        if (!g_tcp_srv.replied) {
            g_tcp_srv.replied = 1;
            const char *page = vnet_pick_page(t + hlen, dlen);
            int blen = 0;
            while (page[blen]) blen++;
            int r = tcp_build(frame, reply, 80, sport, g_tcp_srv.our_seq,
                              g_tcp_srv.their_seq, 0x18 /* PSH|ACK */,
                              (const u8 *)page, blen);
            g_tcp_srv.our_seq += (u32)blen;
            return r;
        }
        return tcp_build(frame, reply, 80, sport, g_tcp_srv.our_seq,
                         g_tcp_srv.their_seq, 0x10 /* ACK */, 0, 0);
    }
    if (flags & 0x01) {                        /* FIN */
        g_tcp_srv.their_seq = seq + 1;
        int r = tcp_build(frame, reply, 80, sport, g_tcp_srv.our_seq,
                          g_tcp_srv.their_seq, 0x11 /* FIN|ACK */, 0, 0);
        g_tcp_srv.our_seq += 1;
        g_tcp_srv.active = 0;
        return r;
    }
    /* A bare ACK: if the page is out, close the way an HTTP/1.0 server does. */
    if (g_tcp_srv.replied && !g_tcp_srv.fin_sent) {
        g_tcp_srv.fin_sent = 1;
        int r = tcp_build(frame, reply, 80, sport, g_tcp_srv.our_seq,
                          g_tcp_srv.their_seq, 0x11 /* FIN|ACK */, 0, 0);
        g_tcp_srv.our_seq += 1;
        g_tcp_srv.active = 0;
        return r;
    }
    return 0;
}

static void vnet_send(const u8 *frame, int len)
{
    if (len < 42) return;                       /* pad short frames */
    if (len > 1514) return;

    u16 type = rd16be(frame + 12);
    u8 reply[1514];
    int rlen = 0;

    if (type == 0x0806 && len >= 42) {           /* ARP */
        const u8 *a = frame + 14;
        u16 op = rd16be(a + 6);
        u16 proto = rd16be(a + 2);
        if (op == 1 && proto == 0x0800 && a[4] == 6 && a[5] == 4) {
            const u8 *tpa = a + 24;
            g_arp_rx++;
            for (int k = 0; k < 4; k++) g_last_tpa[k] = tpa[k];
            if (tpa[0] == VNET_GUEST_IP0 && tpa[1] == VNET_GUEST_IP1 &&
                tpa[2] == VNET_GUEST_IP2 && tpa[3] == VNET_HOST_IP3) {
                mem_copy(reply, frame, 12);
                mem_copy(reply, g_host_mac, 6);          /* dst = host */
                mem_copy(reply + 6, g_par, 6);           /* src = guest */
                wr16be(reply + 12, 0x0806);
                u8 *r = reply + 14;
                wr16be(r, 1);                            /* Ethernet */
                wr16be(r + 2, 0x0800);                   /* IPv4 */
                r[4] = 6;
                r[5] = 4;
                wr16be(r + 6, 2);                        /* reply */
                mem_copy(r + 8, g_host_mac, 6);          /* sender MAC */
                mem_copy(r + 14, tpa, 4);                /* sender IP = host */
                mem_copy(r + 18, a + 8, 6);              /* target MAC = guest */
                mem_copy(r + 24, a + 14, 4);             /* target IP = guest */
                rlen = 42;
                g_match++;
            }
        }
    } else if (type == 0x0800 && len >= 34) {     /* IPv4 */
        const u8 *ip = frame + 14;
        int ihl = (ip[0] & 0x0F) * 4;
        int tot = (int)rd16be(ip + 2);
        if (ihl >= 20 && tot >= ihl && 14 + tot <= len) {
            u8 proto = ip[9];
            const u8 *dst = ip + 16;
            int to_host = (dst[0] == VNET_GUEST_IP0 && dst[1] == VNET_GUEST_IP1 &&
                           dst[2] == VNET_GUEST_IP2 && dst[3] == VNET_HOST_IP3);
            int to_bcast = (dst[0] == 255 && dst[1] == 255 &&
                            dst[2] == 255 && dst[3] == 255);
            if (proto == 1 && to_host && tot >= ihl + 8) {   /* ICMP */
                const u8 *icmp = ip + ihl;
                g_icmp_rx++;
                if (icmp[0] == 8) {                          /* echo request */
                    mem_copy(reply, g_host_mac, 6);
                    mem_copy(reply + 6, g_par, 6);
                    wr16be(reply + 12, 0x0800);
                    u8 *o = reply + 14;
                    mem_copy(o, ip, tot);
                    mem_copy(o + 16, ip + 12, 4);            /* src = old dst */
                    mem_copy(o + 12, ip + 16, 4);            /* dst = our IP */
                    o[8] = 64;                               /* TTL */
                    wr16be(o + 10, 0);                       /* checksum */
                    wr16be(o + 10, ip_checksum(o, ihl));
                    u8 *oc = o + ihl;
                    oc[0] = 0;                               /* echo reply */
                    wr16be(oc + 2, 0);
                    wr16be(oc + 2, ip_checksum(oc, tot - ihl));
                    rlen = 14 + tot;
                }
            } else if (proto == 17 && (to_host || to_bcast) && tot >= ihl + 8) {
                const u8 *udp = ip + ihl;                    /* UDP */
                u16 dport = rd16be(udp + 2);
                g_udp_rx++;
                if (dport == 67) {                           /* DHCP server port */
                    g_dhcp_rx++;
                    rlen = vnet_dhcp(frame, len, reply);
                } else if (to_host && dport == 53) {         /* DNS resolver */
                    rlen = vnet_dns(frame, len, reply);
                } else if (to_host && dport == 7) {          /* echo service */
                    mem_copy(reply, g_host_mac, 6);
                    mem_copy(reply + 6, g_par, 6);
                    wr16be(reply + 12, 0x0800);
                    u8 *o = reply + 14;
                    mem_copy(o, ip, tot);
                    mem_copy(o + 16, ip + 12, 4);
                    mem_copy(o + 12, ip + 16, 4);
                    o[8] = 64;
                    wr16be(o + 10, 0);
                    wr16be(o + 10, ip_checksum(o, ihl));
                    u8 *ou = o + ihl;
                    u16 sport = rd16be(ou);
                    wr16be(ou, dport);
                    wr16be(ou + 2, sport);
                    wr16be(ou + 6, 0);                       /* UDP checksum off */
                    rlen = 14 + tot;
                }
            } else if (proto == 6 && to_host && tot >= ihl + 20) {   /* TCP */
                rlen = vnet_tcp(frame, len, reply);
            }
        }
    }
    if (rlen > 0 && rlen < 60) rlen = 60;            /* minimum frame */
    if (rlen > 0) {
        g_puts++;
        nic_ring_put(reply, rlen);
    }
}

/* ---- NE2000 I/O -------------------------------------------------------- */
static void nic_dma_finish(void)
{
    g_dma_dir = 0;
    g_dma_pos = 0;
    g_rbcr = 0;
    g_cr = (u8)((g_cr & CR_PS) | CR_START);
}

static void nic_do_transmit(void)
{
    int len = (int)g_tbcr0 | ((int)g_tbcr1 << 8);
    u16 at = (u16)(g_tpsr << 8);
    if (len < 14 || len > 1514 || at < NIC_MEM || at + len > NIC_MEM + NIC_MEM_SZ) {
        g_isr |= ISR_TXE;
        g_cr = (u8)((g_cr & CR_PS) | CR_START);
        return;
    }
    const u8 *frame = g_mem + (at - NIC_MEM);
    nic_tx_record(frame, len);
    if (g_wire) {
        if (plat_net_send(frame, len) != 0) {
            g_wire_tx_err++;
            g_dropped++;
            g_isr |= ISR_TXE;
            g_cr = (u8)((g_cr & CR_PS) | CR_START);
            return;
        }
        g_wire_tx++;
    } else {
        vnet_send(frame, len);
    }
    g_tx_frames++;
    g_tx_bytes += (unsigned long)len;
    g_isr |= ISR_PTX;
    g_cr = (u8)((g_cr & CR_PS) | CR_START);
}

static u8 nic_read_reg(u16 off)
{
    int page = (g_cr & CR_PS) >> 6;
    if (page == 0) {
        switch (off) {
        case 0x00: return g_cr;
        case 0x01: return g_pstart;
        case 0x02: return g_pstop;
        case 0x03: return g_bnry;
        case 0x04: return g_tpsr;
        case 0x05: return g_tbcr0;
        case 0x06: return g_tbcr1;
        case 0x07: return g_isr;        /* reading clears the flags */
        case 0x08: return (u8)(g_rsar & 0xFF);
        case 0x09: return (u8)(g_rsar >> 8);
        case 0x0A: return (u8)(g_rbcr & 0xFF);
        case 0x0B: return (u8)(g_rbcr >> 8);
        case 0x0C: return g_rcr;
        case 0x0D: return g_tcr;
        case 0x0E: return g_dcr;
        case 0x0F: return g_imr;
        default:   return 0;
        }
    }
    if (page == 1) {
        if (off >= 0x01 && off <= 0x06) return g_par[off - 1];
        if (off == 0x07) return g_cur;
        if (off >= 0x08) return g_mar[off - 8];
        if (off == 0x00) return g_cr;
    }
    return 0;
}

static void nic_write_reg(u16 off, u8 v)
{
    int page = (g_cr & CR_PS) >> 6;
    if (off == 0x00) {
        u8 old = g_cr;
        g_cr = v;
        /* a transmit request is a command, not a state */
        if ((v & CR_TXP) && (v & CR_STA)) nic_do_transmit();
        if ((v & CR_RD0) && !(old & CR_RD0)) {
            g_dma_dir = 1;
            g_dma_pos = 0;
        } else if ((v & CR_RD1) && !(old & CR_RD1)) {
            g_dma_dir = 2;
            g_dma_pos = 0;
        } else if (!(v & (CR_RD0 | CR_RD1)) && (old & (CR_RD0 | CR_RD1))) {
            g_dma_dir = 0;
        }
        return;
    }
    if (page == 0) {
        switch (off) {
        case 0x01: g_pstart = v; break;
        case 0x02: g_pstop = v; break;
        case 0x03: g_bnry = v; break;
        case 0x04: g_tpsr = v; break;
        case 0x05: g_tbcr0 = v; break;
        case 0x06: g_tbcr1 = v; break;
        case 0x07: g_isr &= (u8)~v; break;         /* write 1 to clear */
        case 0x08: g_rsar = (u16)((g_rsar & 0xFF00) | v); break;
        case 0x09: g_rsar = (u16)((g_rsar & 0x00FF) | ((u16)v << 8)); break;
        case 0x0A: g_rbcr = (u16)((g_rbcr & 0xFF00) | v); g_dma_pos = 0; break;
        case 0x0B: g_rbcr = (u16)((g_rbcr & 0x00FF) | ((u16)v << 8)); g_dma_pos = 0; break;
        case 0x0C: g_rcr = v; break;
        case 0x0D: g_tcr = v; break;
        case 0x0E: g_dcr = v; break;
        case 0x0F: g_imr = v; break;
        default: break;
        }
        return;
    }
    if (page == 1) {
        if (off >= 0x01 && off <= 0x06) g_par[off - 1] = v;
        else if (off == 0x07) g_cur = v;
        else if (off >= 0x08) g_mar[off - 8] = v;
    }
}

/* One byte through the data port in whichever direction the CR selected. */
static u8 nic_dma_byte(u8 host_byte, int is_write, int *handled)
{
    *handled = 1;
    if (g_dma_dir == 1 && !is_write) {          /* NIC -> host */
        u8 v = 0;
        u16 off = (u16)(g_rsar + g_dma_pos);
        if (off >= NIC_MEM && off < NIC_MEM + NIC_MEM_SZ) v = g_mem[off - NIC_MEM];
        g_dma_pos++;
        if (g_dma_pos >= g_rbcr) nic_dma_finish();
        return v;
    }
    if (g_dma_dir == 2 && is_write) {           /* host -> NIC */
        u16 off = (u16)(g_rsar + g_dma_pos);
        if (off >= NIC_MEM && off < NIC_MEM + NIC_MEM_SZ) g_mem[off - NIC_MEM] = host_byte;
        g_dma_pos++;
        if (g_dma_pos >= g_rbcr) {
            nic_dma_finish();
            /* a TX programmed before the DMA ran starts when the DMA ends */
            if ((g_cr & CR_TXP) && (g_cr & CR_STA)) nic_do_transmit();
        }
        return host_byte;
    }
    return (u8)(is_write ? host_byte : 0xFF);
}

int nic_present(void)
{
    return 1;
}

void nic_reset(void)
{
    g_cr = CR_START;
    g_pstart = 0x46;
    g_pstop = 0x80;
    g_bnry = 0x46;
    /* A real NE2000 starts with CURR = PSTART+1 and leaves PSTART as the
     * driver's boundary, so the first received packet lands one page past where
     * the driver starts reading.  Our own clients (svc->net_recv and the INT 7Fh
     * driver) are the only readers, so start CURR on PSTART and keep the two
     * pointers aligned: the first frame appears exactly where the reader looks.
     * ring_pop() resyncs anyway if a driver programs CURR itself. */
    g_cur = 0x46;
    g_tpsr = 0x40;
    g_tbcr0 = g_tbcr1 = 0;
    g_isr = 0;
    g_imr = 0;
    g_rcr = 0;
    g_tcr = 0;
    g_dcr = 0x48;
    g_rsar = 0;
    g_rbcr = 0;
    g_dma_dir = 0;
    g_dma_pos = 0;
    nic_pick_media();                /* virtual LAN or the firmware NIC */
    g_wire_polled = 0;
    g_wire_skip = 0;
    g_nic_ready = 1;
    for (int i = 0; i < 8; i++) g_mar[i] = 0xFF;
    for (u32 i = 0; i < NIC_MEM_SZ; i++) g_mem[i] = 0;
    g_tx_frames = g_rx_frames = g_tx_bytes = g_rx_bytes = 0;
    g_arp_rx = g_icmp_rx = g_udp_rx = g_dropped = 0;
}

/* Port hooks called from emu_in_port()/emu_out_port().  Return 1 when this
 * module handled the port. */
int nic_in_port(u16 port, u16 *out)
{
    if (port < NIC_BASE || port > NIC_BASE + 0x1F) return 0;
    if (!g_nic_ready) nic_reset();
    nic_wire_poll();
    u16 off = (u16)(port - NIC_BASE);
    if (off == 0x10) {
        int handled = 0;
        u8 v = nic_dma_byte(0, 0, &handled);
        *out = v;
        return 1;
    }
    if (off < 0x10) {
        *out = nic_read_reg(off);
        return 1;
    }
    *out = 0xFF;
    return 1;
}

int nic_out_port(u16 port, u16 val)
{
    if (port < NIC_BASE || port > NIC_BASE + 0x1F) return 0;
    if (!g_nic_ready) nic_reset();
    nic_wire_poll();
    u16 off = (u16)(port - NIC_BASE);
    if (off == 0x10) {
        int handled = 0;
        nic_dma_byte((u8)val, 1, &handled);
        return 1;
    }
    if (off < 0x10) nic_write_reg(off, (u8)val);
    return 1;
}

/* ---- INT 7Fh: packet-driver calls ------------------------------------- *
 * A deliberately small, documented subset of the FTP/Crynwr interface -- no
 * handles, no upcalls, no per-handler type registration, because the only
 * thing on this machine that speaks it is our own stack:
 *
 *   AH=00  probe        -> AX=7F01h ("packet driver, version 1"), BX=MAC[0..1],
 *                          DX=MAC[2..3], SI=MAC[4..5]
 *   AH=01  reset card   -> AX=0000h
 *   AH=02  send         -> DS:SI frame, CX length; AX=0000h ok, 0001h error
 *   AH=03  receive      -> ES:DI buffer, CX max length; AX=length or 0 (none)
 *   AH=04  counters     -> AX=frames sent, BX=frames received,
 *                          CX=dropped, DX=1 when the ring holds data
 *   AH=05  ring state   -> AX=BNRY, BX=CURR, CX=PSTART, DX=PSTOP (diagnostics)
 */
static int ring_pop(u8 *dst, int max)
{
    if (!g_nic_ready || g_bnry == g_cur) return 0;
    u16 at = (u16)(g_bnry << 8);
    if (at < NIC_MEM || at + 4 > NIC_MEM + NIC_MEM_SZ) return 0;
    const u8 *h = g_mem + (at - NIC_MEM);
    int total = (int)rd16(h + 2);
    int next = h[1];
    if (total < 4 || total > 1518 || at + total > NIC_MEM + NIC_MEM_SZ) {
        /* Not a packet header: a driver that programmed CURR itself can leave
         * the boundary one page behind the ring.  Resynchronise instead of
         * walking garbage forever. */
        g_bnry = g_cur;
        g_isr &= (u8)~ISR_PRX;
        return 0;
    }
    int len = total - 4;
    if (len > max) len = max;
    mem_copy(dst, h + 4, len);
    g_bnry = (u8)next;
    if (g_bnry == g_cur) g_isr &= (u8)~ISR_PRX;
    return len;
}

void int7f_handler(Emu *e)
{
    u8 fn = (u8)(e->ax >> 8);
    if (!g_nic_ready) nic_reset();
    nic_wire_poll();
    switch (fn) {
    case 0x00:
        e->ax = 0x7F01;
        e->bx = (u16)((g_par[0] << 8) | g_par[1]);
        e->dx = (u16)((g_par[2] << 8) | g_par[3]);
        e->si = (u16)((g_par[4] << 8) | g_par[5]);
        return;
    case 0x01:
        nic_reset();
        e->ax = 0;
        return;
    case 0x02: {                        /* send: DS:SI, CX bytes */
        u8 frame[1514];
        int len = (int)e->cx;
        if (len < 14 || len > 1514) { e->ax = 1; return; }
        for (int i = 0; i < len; i++)
            frame[i] = emu_rb(e, e->ds, (u16)(e->si + i));
        e->ax = (u16)(nic_packet_send(frame, len) == 0 ? 0 : 1);
        return;
    }
    case 0x03: {                        /* receive into ES:DI */
        u8 frame[1514];
        int max = (int)e->cx;
        if (max <= 0 || max > 1514) max = 1514;
        int len = ring_pop(frame, max);
        if (len) {
            for (int i = 0; i < len; i++) emu_wb(e, e->es, (u16)(e->di + i), frame[i]);
            e->ax = len;
        } else {
            e->ax = 0;
        }
        return;
    }
    case 0x04: {
        unsigned short tx, rx, drop, pend;
        nic_packet_info(&tx, &rx, &drop, &pend);
        e->ax = tx;
        e->bx = rx;
        e->cx = drop;
        e->dx = pend;
        return;
    }
    case 0x05:
        e->ax = g_bnry;
        e->bx = g_cur;
        e->cx = g_pstart;
        e->dx = g_pstop;
        return;
    default:
        e->ax = 0xFFFF;
        return;
    }
}

/* ---- frame interface for native programs ------------------------------ */
int nic_packet_send(const void *frame, int len)
{
    if (!g_nic_ready) nic_reset();
    if (len < 14 || len > 1514) return -1;
    nic_tx_record((const u8 *)frame, len);
    if (g_wire) {
        if (plat_net_send(frame, len) != 0) { g_wire_tx_err++; g_dropped++; return -1; }
        g_wire_tx++;
    } else {
        vnet_send((const u8 *)frame, len);
    }
    g_tx_frames++;
    g_tx_bytes += (unsigned long)len;
    return 0;
}

int nic_packet_recv(void *buf, int max)
{
    if (!g_nic_ready) nic_reset();
    if (max <= 0) return 0;
    nic_wire_poll();
    u8 tmp[1514];
    if (max > 1514) max = 1514;
    int len = ring_pop(tmp, max);
    if (!len) return 0;
    mem_copy(buf, tmp, len);
    return (int)len;
}

void nic_packet_info(unsigned short *tx, unsigned short *rx,
                     unsigned short *dropped, unsigned short *pending)
{
    if (!g_nic_ready) nic_reset();
    if (tx) *tx = (unsigned short)(g_tx_frames & 0xFFFF);
    if (rx) *rx = (unsigned short)(g_rx_frames & 0xFFFF);
    if (dropped) *dropped = (unsigned short)(g_dropped & 0xFFFF);
    if (pending) *pending = (unsigned short)(g_bnry != g_cur ? 1 : 0);
}

void nic_packet_reset(void)
{
    nic_reset();
}

/* The card's own address -- the firmware's MAC when the card is wired, the
 * built-in 52:54:46:44:4F:53 otherwise.  nic_pick_media() decides that once. */
int nic_packet_mac(void *mac)
{
    if (!g_nic_ready) nic_reset();
    if (!mac) return 1;
    mem_copy(mac, g_par, MAC_SIZE);
    return 0;
}

/* Medium + firmware-NIC stage, packed for the DOS API (nic.h documents it).
 * Guests get this so a native program can say WHERE it is running: the
 * difference between "your cable" and "the LAN inside the emulator" is the
 * difference between a real network test and a comforting one. */
int nic_media_state(void)
{
    int m = 0;
    if (!g_nic_ready) nic_reset();
    if (g_wire) {
        m |= 1;
        if (plat_net_link()) m |= 2;
    } else if (g_wire_down) {
        m |= 4;                  /* firmware NIC present, no carrier */
    }
    m |= (plat_net_stage() & 0x3F) << 8;
    return m;
}

/* ---- shell support ----------------------------------------------------- */
static void put_dec(u32 v)
{
    char t[12];
    int n = 0;
    if (!v) { plat_putc('0'); return; }
    while (v) { t[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n) plat_putc(t[--n]);
}

static void put_hex_byte(u8 v)
{
    static const char *hex = "0123456789ABCDEF";
    plat_putc(hex[v >> 4]);
    plat_putc(hex[v & 0xF]);
}

static void put_hex_u32(u32 v)
{
    static const char *hex = "0123456789ABCDEF";
    for (int i = 28; i >= 0; i -= 4) plat_putc(hex[(v >> i) & 0xF]);
}

/* One line that answers the only question a failed hardware run asks. */
static const char *stage_text(int st)
{
    switch (st) {
    case 0:  return "not opened yet";
    case 1:  return "no boot services (host build)";
    case 2:  return "stage 2: the firmware publishes no EFI_SIMPLE_NETWORK";
    case 3:  return "stage 3: SNP instance found but incompletely implemented";
    case 4:  return "stage 4: SNP found but its address is not 6 bytes";
    case 5:  return "stage 5: opened (Start + Initialize + filters)";
    default: return "unknown stage";
    }
}

void nic_report(void)
{
    if (!g_nic_ready) nic_reset();
    plat_puts("NET: NE2000 (DP8390) at I/O 300h, no IRQ, polling\n");
    plat_puts("NET: media: ");
    if (g_wire) {
        plat_puts("physical wire -- frames go through the firmware NIC, link ");
        plat_puts(plat_net_link() ? "up\n" : "down\n");
    } else if (g_wire_down) {
        plat_puts("virtual LAN inside the emulator -- the firmware NIC is there "
                  "but it has NO LINK\n");
        plat_puts("NET:   (a Wi-Fi adapter reports no carrier under SNP; plug in "
                  "Ethernet or a USB\nNET:    Ethernet adapter and the medium "
                  "line becomes PHYSICAL WIRE)\n");
    } else {
        plat_puts("virtual LAN inside the emulator\n");
    }
    plat_puts("NET: firmware NIC: ");
    plat_puts(stage_text(plat_net_stage()));
    if (g_wire) {
        plat_puts(" (Start=0x");
        put_hex_u32(plat_net_status(0));
        plat_puts(" Initialize=0x");
        put_hex_u32(plat_net_status(1));
        plat_puts(")\n");
        /* A NIC that opened and then refuses to transmit should say why:
         * the firmware's own EFI_STATUS beats a count of failures. */
        plat_puts("NET: wire state ");
        put_dec((u32)plat_net_state());
        plat_puts(", last tx status 0x");
        put_hex_u32(plat_net_status(2));
        plat_puts(" last rx status 0x");
        put_hex_u32(plat_net_status(3));
        plat_puts("\n");
        plat_puts("NET: wire mode: hdr ");
        put_dec(plat_net_mode(0));
        plat_puts(" maxpkt ");
        put_dec(plat_net_mode(1));
        plat_puts(" iftype ");
        put_dec(plat_net_mode(2));
        plat_puts(" state ");
        put_dec(plat_net_mode(4));
        plat_puts(" hwaddr ");
        put_dec(plat_net_mode(5));
        plat_puts(" filters mask 0x");
        put_hex_u32(plat_net_mode(7));
        plat_puts(" status 0x");
        put_hex_u32(plat_net_mode(6));
        plat_puts("\n");
    } else if (g_wire_down) {
        plat_puts(" -- the card is there, its MAC was read, and it has no link\n");
    } else {
        plat_puts(" -- nothing on this machine is wired to a NIC\n");
    }
    {   /* every interface the firmware publishes, and which one is in use */
        int nif = plat_net_ifaces();
        if (nif > 0) {
            plat_puts("NET: firmware interfaces: ");
            put_dec((u32)nif);
            plat_puts("\n");
            for (int i = 0; i < nif; i++) {
                u8 m6[6];
                int media = 0, chosen = 0;
                if (!plat_net_iface(i, m6, &media, &chosen)) continue;
                plat_puts("NET:   #");
                put_dec((u32)i);
                plat_puts("  MAC ");
                for (int k = 0; k < MAC_SIZE; k++) {
                    if (k) plat_putc(':');
                    put_hex_byte(m6[k]);
                }
                plat_puts(media ? "  media: present" : "  media: no carrier");
                plat_puts(chosen ? "   <- this run uses it\n" : "\n");
            }
        }
    }
    plat_puts("NET: MAC ");
    for (int i = 0; i < MAC_SIZE; i++) {
        put_hex_byte(g_par[i]);
        if (i + 1 < MAC_SIZE) plat_putc(':');
    }
    if (g_wire) {
        plat_puts("\nNET: wire frames tx ");
        put_dec((u32)g_wire_tx);
        plat_puts(" rx ");
        put_dec((u32)g_wire_rx);
        plat_puts(", errors tx ");
        put_dec((u32)g_wire_tx_err);
        plat_puts(" rx ");
        put_dec((u32)g_wire_rx_err);
        plat_puts("\n");
    } else {
        plat_puts("\nNET: virtual LAN 10.0.2.0/24 -- guest .15, gateway .2, echo");
        plat_puts(" (ARP/ICMP/UDP:7) and a DHCP server (UDP:67)\n");
    }
    plat_puts("NET: tx ");
    put_dec((u32)g_tx_frames);
    plat_puts(" frames / ");
    put_dec((u32)g_tx_bytes);
    plat_puts(" bytes, rx ");
    put_dec((u32)g_rx_frames);
    plat_puts(" frames / ");
    put_dec((u32)g_rx_bytes);
    plat_puts(" bytes\n");
    plat_puts("NET: last arp target ");
    for (int i = 0; i < 4; i++) {
        put_dec(g_last_tpa[i]);
        if (i < 3) plat_putc('.');
    }
    plat_puts(" answered ");
    put_dec((u32)g_match);
    plat_puts(", frames queued for the guest ");
    put_dec((u32)g_puts);
    plat_puts("\nNET: seen arp ");
    put_dec((u32)g_arp_rx);
    plat_puts(", icmp ");
    put_dec((u32)g_icmp_rx);
    plat_puts(", udp ");
    put_dec((u32)g_udp_rx);
    plat_puts(", dropped ");
    put_dec((u32)g_dropped);
    plat_puts("\n");
    plat_puts("NET: ring bnry=");
    put_hex_byte(g_bnry);
    plat_puts(" cur=");
    put_hex_byte(g_cur);
    plat_puts(" pstart=");
    put_hex_byte(g_pstart);
    plat_puts(" pstop=");
    put_hex_byte(g_pstop);
    plat_puts(", driving svc->net_* and INT 7Fh\n");
    plat_puts("NET: last tx ");
    put_dec((u32)g_last_tx_len);
    plat_puts(" bytes:");
    for (int i = 0; i < 20; i++) {
        plat_putc(' ');
        put_hex_byte(g_last_tx[i]);
    }
    plat_puts("\n");
}
