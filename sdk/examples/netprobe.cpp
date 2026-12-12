/*
 * UEFI-DOS -- NETPROBE: the network half of the C++11 SDK, in one program.
 *
 * Uses the emulated NE2000 through the DOS API (svc->net_*) and a small
 * header-only stack (uefidos/net.h) to prove, end to end:
 *
 *   1. the card answers and its counters move,
 *   2. ARP resolves the virtual gateway 10.0.2.2,
 *   3. ICMP echo request/reply round trips with the payload intact,
 *   4. a UDP datagram to the gateway's port 7 comes back with the same bytes.
 *
 * Environment: a deterministic virtual LAN inside the emulator (10.0.2.0/24,
 * guest .15, gateway .2).  No host networking is involved, so the program gives
 * the same answer on a laptop with no cable.
 */
#include "uefidos/cxx.h"
#include "uefidos/net.h"

#include <string>

namespace {

int g_pass, g_fail;

void say_ok(const char *name, bool ok)
{
    if (ok) {
        g_pass++;
        uefidos::cxx11::puts("[ok]   ");
    } else {
        g_fail++;
        uefidos::cxx11::puts("[fail] ");
    }
    uefidos::cxx11::puts(name);
    uefidos::cxx11::newline();
}

void put_mac(const unsigned char *mac)
{
    static const char *hex = "0123456789ABCDEF";
    for (int i = 0; i < 6; i++) {
        uefidos::cxx11::putc(hex[mac[i] >> 4]);
        uefidos::cxx11::putc(hex[mac[i] & 0xF]);
        if (i < 5) uefidos::cxx11::putc(':');
    }
}

void put_ip(net_ip ip)
{
    for (int i = 0; i < 4; i++) {
        uefidos::cxx11::putu((unsigned long)ip.b[i]);
        if (i < 3) uefidos::cxx11::putc('.');
    }
}

}   // namespace

extern "C" int uefidos_main(const uefidos_exports *api, const char *args)
{
    uefidos::cxx11::begin(api, args);
    namespace u = uefidos::cxx11;

    const net_ip me = net_make_ip(10, 0, 2, 15);
    const net_ip gw = net_make_ip(10, 0, 2, 2);

    u::puts("UEFI-DOS network probe (emulated NE2000, virtual LAN 10.0.2.0/24)\n");
    u::puts("API version: ");
    u::putx(api->version, 4);
    u::newline();

    net_if ni;
    bool have = (net_probe(&ni, me) == 0);
    say_ok("DOS API exposes net_send/net_recv (1.03+)", have);
    if (!have) {
        u::puts("       this kernel predates the network service; nothing to test\n");
        return u::end(1);
    }

    u::puts("       our address ");
    put_ip(ni.ip);
    u::puts("  MAC ");
    put_mac(ni.mac);
    u::newline();

    net_reset();
    unsigned short tx0, rx0, drop0, pend0;
    net_counters(&tx0, &rx0, &drop0, &pend0);

    // ---- 2. ARP -------------------------------------------------------
    int arp_rc = net_arp(&ni, gw, 64);
    say_ok("ARP: gateway 10.0.2.2 resolved", arp_rc == 0);
    if (arp_rc == 0) {
        u::puts("       gateway MAC ");
        put_mac(ni.gw_mac);
        u::newline();
    }

    // ---- 3. ICMP echo --------------------------------------------------
    char payload[56];
    for (int i = 0; i < 56; i++) payload[i] = (char)('a' + (i % 26));
    int rtt = 0;
    bool ping_ok = false;
    for (int attempt = 0; attempt < 3 && !ping_ok; attempt++) {
        int rc = net_ping(&ni, gw, payload, 56, &rtt, 64);
        if (rc == 0) {
            ping_ok = true;
            u::puts("       echo reply #");
            u::putu((unsigned long)ni.seq);
            u::puts(" in ");
            u::putu((unsigned long)rtt);
            u::puts(" poll(s), 64 bytes on the wire\n");
        }
    }
    say_ok("ICMP: echo request/reply through the card", ping_ok);

    // ---- 4. UDP echo ---------------------------------------------------
    static const char msg[] = "UEFI-DOS C++11 says hello over UDP:7";
    char echoed[128];
    int got = net_udp_echo(&ni, gw, 7, msg, (int)sizeof(msg) - 1, echoed, (int)sizeof(echoed), 64);
    bool udp_ok = false;
    if (got == (int)sizeof(msg) - 1) {
        udp_ok = true;
        for (int i = 0; i < got; i++)
            if (echoed[i] != msg[i]) udp_ok = false;
    }
    say_ok("UDP: datagram echoed by 10.0.2.2:7, payload identical", udp_ok);
    if (udp_ok) {
        std::string back(echoed, (unsigned long)got);
        u::puts("       echoed: \"");
        u::puts(back);
        u::puts("\"\n");
    }

    // ---- 5. counters moved ---------------------------------------------
    unsigned short tx1, rx1, drop1, pend1;
    net_counters(&tx1, &rx1, &drop1, &pend1);
    u::puts("       card counters: tx ");
    u::putu((unsigned long)tx1);
    u::puts(" (was ");
    u::putu((unsigned long)tx0);
    u::puts("), rx ");
    u::putu((unsigned long)rx1);
    u::puts(" (was ");
    u::putu((unsigned long)rx0);
    u::puts("), dropped ");
    u::putu((unsigned long)drop1);
    u::newline();
    say_ok("card counters advanced in both directions", tx1 > tx0 && rx1 > rx0);
    say_ok("no frames dropped by the receive ring", drop1 == drop0);

    u::newline();
    u::puts("network probe: ");
    u::putu((unsigned long)g_pass);
    u::puts(" ok, ");
    u::putu((unsigned long)g_fail);
    u::puts(" failed\n");
    return u::end(g_fail ? 1 : 0);
}
