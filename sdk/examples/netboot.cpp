/*
 * UEFI-DOS -- NETBOOT: the network test that works on a LAN nobody described.
 *
 * NETPROBE hardcodes the virtual LAN (guest 10.0.2.15, gateway 10.0.2.2), which
 * is right inside the emulator and wrong on a real cable.  NETBOOT asks the LAN
 * instead:
 *
 *   1. the card reports its own MAC (DOS API 1.04, svc->net_mac) -- not a guess,
 *   2. DHCP DISCOVER/OFFER gives us an address, a mask, a router and a DNS,
 *   3. ARP resolves that router,
 *   4. ICMP echo to the router round-trips, and the card counters move.
 *
 * It also prints WHERE the card is (DOS API 1.05, svc->net_media): the
 * in-emulator LAN answers ARP/ping/DHCP all by itself, so a green run there
 * proves the emulator and not a cable -- the medium line is what tells those
 * two apart, and a NOTE says so when it is the emulator talking.
 *
 * Nothing here knows the topology, so the same binary passes on the in-emulator
 * virtual LAN, on the harness's synthetic wire (UEFIDOS_WIRE=1, 192.168.1.0/24)
 * and on a real machine plugged into a home router -- which is the point: those
 * three media have no address in common.
 */
#include "uefidos/cxx.h"
#include "uefidos/net.h"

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

bool ip_zero(net_ip ip)
{
    return ip.b[0] == 0 && ip.b[1] == 0 && ip.b[2] == 0 && ip.b[3] == 0;
}

// "--name value" out of the command line; null when the option is not there.
const char *opt_value(const char *args, const char *name, char *out, int cap)
{
    if (!args || !out || cap < 2) return 0;
    int nl = 0;
    while (name[nl]) nl++;
    for (const char *p = args; *p; p++) {
        if (p[0] != '-' || p[1] != '-') continue;
        int i = 0;
        while (i < nl && p[2 + i] == name[i]) i++;
        if (i != nl) continue;
        const char *v = p + 2 + nl;
        if (*v != ' ' && *v != '\t' && *v != '=' && *v != 0) continue;
        while (*v == ' ' || *v == '\t' || *v == '=') v++;
        int n = 0;
        while (v[n] && v[n] != ' ' && v[n] != '\t' && n < cap - 1) {
            out[n] = v[n];
            n++;
        }
        out[n] = 0;
        return out;
    }
    return 0;
}

}   // namespace

extern "C" int uefidos_main(const uefidos_exports *api, const char *args)
{
    namespace u = uefidos::cxx11;
    u::begin(api, args);

    // ---- 0. --log FILE: leave a file behind ------------------------------
    // A green screen on somebody else's machine is not evidence we can read.
    // With --log every line printed here is also written to FILE, so the run
    // can be handed back as a file instead of a photograph.
    char log_path[64];
    log_path[0] = 0;
    if (args) {
        for (const char *p = args; *p; p++) {
            if (p[0] == '-' && p[1] == '-' && p[2] == 'l' && p[3] == 'o' && p[4] == 'g' &&
                (p[5] == ' ' || p[5] == '\t' || p[5] == '=' || p[5] == 0)) {
                const char *v = p + 5;
                while (*v == ' ' || *v == '\t' || *v == '=') v++;
                int n = 0;
                while (v[n] && v[n] != ' ' && v[n] != '\t' && n < (int)sizeof(log_path) - 1) {
                    log_path[n] = v[n];
                    n++;
                }
                log_path[n] = 0;
                break;
            }
        }
    }
    bool logging = log_path[0] != 0 && rt_log_open(log_path) != 0;
    struct LogGuard {
        ~LogGuard() { rt_log_close(); }
    } log_guard;

    u::puts("NETBOOT -- DHCP, then ARP and ICMP, on whatever LAN this is\n");
    if (logging) {
        u::puts("       log: ");
        u::puts(log_path);
        u::puts("  (every line below is also in that file)\n");
    }
    u::newline();

    // ---- 1. who is the card --------------------------------------------
    net_if ni;
    bool api_ok = net_probe(&ni, net_make_ip(0, 0, 0, 0)) == 0;
    say_ok("card reachable through svc->net_*", api_ok);
    if (!api_ok) {
        u::puts("       no network service (DOS API 1.03 or newer is required)\n");
        u::newline();
        u::puts("NETBOOT: ");
        u::putu((unsigned long)g_pass);
        u::puts(" ok, ");
        u::putu((unsigned long)g_fail);
        u::puts(" failed\n");
        return u::end(1);
    }
    bool have_mac = api && api->version >= 0x0104u && api->svc->net_mac &&
                    api->svc->net_mac(ni.mac) == 0;
    u::puts("       card MAC ");
    put_mac(ni.mac);
    u::puts(have_mac ? "  (from the card)\n" : "  (fallback: no svc->net_mac)\n");
    say_ok("the card reports its own address", have_mac);

    // ---- 1b. which medium, and how far the firmware NIC got --------------
    // The one line that decides whether this run proved anything: the LAN
    // inside the emulator answers everything, so passing there proves the
    // emulator, not your cable.
    int med = ni.medium;
    bool med_known = med >= 0;
    u::puts("       medium: ");
    if (!med_known) {
        u::puts("(the service table is older than 1.05, medium unknown)\n");
    } else if (med & NET_MEDIUM_WIRE) {
        u::puts("PHYSICAL WIRE -- frames go through the firmware NIC, link ");
        u::puts((med & NET_MEDIUM_LINK) ? "up\n" : "DOWN\n");
    } else if (med & NET_MEDIUM_NIC_DOWN) {
        u::puts("virtual LAN inside the emulator, because the firmware NIC has "
                "NO LINK\n");
        u::puts("       (a Wi-Fi adapter reports no carrier under SNP; the MAC "
                "above is that\n");
        u::puts("       card's real one.  Plug in Ethernet or a USB Ethernet "
                "adapter to reach\n");
        u::puts("       your own router.)\n");
    } else {
        u::puts("virtual LAN inside the emulator  <-- NOT your cable\n");
    }
    if (med_known) {
        u::puts("       firmware NIC: ");
        u::puts(net_stage_name(NET_MEDIUM_STAGE(med)));
        u::puts("\n");
    }

    unsigned short tx0, rx0, drop0, pend0;
    net_counters(&tx0, &rx0, &drop0, &pend0);
    u::puts("       counters at start: tx ");
    u::putu((unsigned long)tx0);
    u::puts(", rx ");
    u::putu((unsigned long)rx0);
    u::newline();

    // ---- 2. DHCP --------------------------------------------------------
    net_lease lease;
    bool dhcp_ok = net_dhcp(&ni, &lease, 180) == 0 && !ip_zero(lease.yiaddr);
    say_ok("DHCP: DISCOVER -> OFFER", dhcp_ok);
    if (!dhcp_ok) {
        u::puts("       no DHCP server answered in ~10 s; ARP/ICMP cannot run\n");
        u::newline();
        u::puts("NETBOOT: ");
        u::putu((unsigned long)g_pass);
        u::puts(" ok, ");
        u::putu((unsigned long)g_fail);
        u::puts(" failed\n");
        return u::end(1);
    }
    u::puts("       address ");
    put_ip(lease.yiaddr);
    u::puts("  mask ");
    if (lease.have_mask) put_ip(lease.mask);
    else u::puts("(none)");
    u::puts("  router ");
    if (lease.have_router) put_ip(lease.router);
    else u::puts("(none)");
    u::puts("  dns ");
    if (lease.have_dns) put_ip(lease.dns);
    else u::puts("(none)");
    u::newline();
    say_ok("the lease carries a usable mask", lease.have_mask);

    // The leased address is what the stack uses from now on.
    ni.ip = lease.yiaddr;
    ni.have_gw = 0;

    net_ip hop = lease.have_router ? lease.router : lease.yiaddr;

    // ---- 3. ARP ---------------------------------------------------------
    bool arp_ok = net_arp(&ni, hop, 64) == 0;
    say_ok("ARP resolves the next hop", arp_ok);
    if (arp_ok) {
        u::puts("       ");
        put_ip(hop);
        u::puts(" is at ");
        put_mac(ni.gw_mac);
        u::newline();
    }

    // ---- 4. ICMP echo ---------------------------------------------------
    char payload[56];
    for (int i = 0; i < 56; i++) payload[i] = (char)('a' + (i % 26));
    int rtt = 0;
    bool ping_ok = false;
    if (arp_ok) {
        for (int attempt = 0; attempt < 3 && !ping_ok; attempt++) {
            if (net_ping(&ni, hop, payload, 56, &rtt, 64) == 0) {
                ping_ok = true;
                u::puts("       echo reply #");
                u::putu((unsigned long)ni.seq);
                u::puts(" in ");
                u::putu((unsigned long)rtt);
                u::puts(" poll(s), 64 bytes on the wire\n");
            }
        }
    }
    say_ok("ICMP: echo request/reply through the card", ping_ok);

    // ---- 4b. DNS --------------------------------------------------------
    // No name exists on every LAN, so this counts as a check only when one is
    // named on the command line (`--dns www.example.com`); otherwise the answer
    // is information.  The harness wire and the virtual LAN resolve any name to
    // their own peer address, which still proves the query left as UDP and a
    // real answer came back and parsed.
    const char *dns_name = "uefidos.test";
    bool dns_is_check = false;
    if (args && api && api->version >= 0x0100u) {
        for (const char *p = args; *p; p++) {
            if (p[0] == '-' && p[1] == '-' && p[2] == 'd' && p[3] == 'n' && p[4] == 's' &&
                (p[5] == ' ' || p[5] == '\t' || p[5] == '=' || p[5] == 0)) {
                const char *v = p + 5;
                while (*v == ' ' || *v == '\t' || *v == '=') v++;
                // copy to the end of the word: the tail also carries --log FILE
                static char dns_buf[64];
                int n = 0;
                while (v[n] && v[n] != ' ' && v[n] != '\t' && n < (int)sizeof(dns_buf) - 1) {
                    dns_buf[n] = v[n];
                    n++;
                }
                dns_buf[n] = 0;
                if (n) { dns_name = dns_buf; dns_is_check = true; }
                break;
            }
        }
    }
    net_ip resolved;
    bool dns_ok = false;
    if (lease.have_dns)
        dns_ok = net_dns(&ni, lease.dns, dns_name, &resolved, 55) == 0 &&
                 !net_ip_eq(resolved, net_make_ip(0, 0, 0, 0));
    u::puts("       DNS: ");
    u::puts(dns_name);
    if (dns_ok) {
        u::puts(" -> ");
        put_ip(resolved);
        u::newline();
    } else if (lease.have_dns) {
        u::puts(" -- no A record came back");
        if (!dns_is_check)
            u::puts(" (this name exists only on the harness: pass --dns NAME)");
        u::newline();
    } else {
        u::puts(" -- the lease carried no DNS server\n");
    }
    if (dns_is_check) say_ok("DNS: the name resolved through the leased server", dns_ok);

    // ---- 4c. TCP: fetch a page ------------------------------------------
    // The only proof that TCP works is a conversation with a real server: SYN,
    // SYN-ACK, request out, response in, FIN.  `--http HOST` names one (a
    // dotted quad skips the resolver); without it nothing is sent, because not
    // every LAN has a web server and a test that assumes one is not a test.
    static char http_host[64];
    static char http_path[64];
    static char page[512];
    http_host[0] = 0;
    http_path[0] = 0;
    opt_value(args, "http", http_host, (int)sizeof(http_host));
    opt_value(args, "path", http_path, (int)sizeof(http_path));
    bool http_wanted = http_host[0] != 0;
    bool http_ok = false;
    if (http_wanted) {
        int got = net_http_get(&ni, http_host, http_path[0] ? http_path : "/",
                               lease.have_dns ? lease.dns : net_make_ip(0, 0, 0, 0),
                               page, (int)sizeof(page), 110);
        char status[32];
        int k = 0;
        for (int i = 0; i < got && i < 28 && page[i] != '\r' && page[i] != '\n'; i++)
            status[k++] = page[i];
        status[k] = 0;
        http_ok = got > 0 && status[0] == 'H' && status[1] == 'T' && status[2] == 'T' &&
                  status[3] == 'P' && status[4] == '/';
        u::puts("       TCP: GET ");
        u::puts(http_path[0] ? http_path : "/");
        u::puts(" from ");
        u::puts(http_host);
        if (http_ok) {
            u::puts(" -> ");
            u::puts(status);
            u::puts("  (");
            u::putu((unsigned long)got);
            u::puts(" bytes)\n");
        } else {
            u::puts(" -- no HTTP answer");
            if (got < 0) u::puts(" (the connection never opened)");
            u::newline();
            int seg = 0, fl = 0;
            unsigned char fb[16];
            net_tcp_debug(&seg, &fl, fb);
            static const char *hex = "0123456789ABCDEF";
            u::puts("       tcp debug: segments ");
            u::putu((unsigned long)seg);
            u::puts(", first ");
            u::putu((unsigned long)fl);
            u::puts(" byte(s):");
            for (int i = 0; i < fl; i++) {
                u::putc(' ');
                u::putc(hex[fb[i] >> 4]);
                u::putc(hex[fb[i] & 0xF]);
            }
            u::newline();
        }
        say_ok("TCP: a status line came back", http_ok);
    }

    // ---- 5. the counters saw the traffic --------------------------------
    unsigned short tx1, rx1, drop1, pend1;
    net_counters(&tx1, &rx1, &drop1, &pend1);
    u::puts("       counters at end: tx ");
    u::putu((unsigned long)tx1);
    u::puts(", rx ");
    u::putu((unsigned long)rx1);
    u::puts(", dropped ");
    u::putu((unsigned long)drop1);
    u::newline();
    say_ok("frames went out and came back", tx1 > tx0 && rx1 > rx0);
    say_ok("nothing dropped on the way", drop1 == drop0);

    // ---- 6. what this run actually proved -------------------------------
    u::newline();
    if (med_known && !(med & NET_MEDIUM_WIRE)) {
        u::puts("NOTE: this ran on the in-emulator LAN (10.0.2.0/24).  Every check above is\n");
        u::puts("      real code, but no frame reached a cable.  On a machine whose firmware\n");
        u::puts("      has a NIC with a carrier the medium line reads PHYSICAL WIRE and the\n");
        u::puts("      lease comes from your own router.\n");
        if (med & NET_MEDIUM_NIC_DOWN) {
            u::puts("      Here the firmware NIC was found and its MAC read, but its link is\n");
            u::puts("      down -- a Wi-Fi adapter never reports a carrier through SNP.  The\n");
            u::puts("      same run over a wired NIC, or a USB Ethernet dongle the firmware\n");
            u::puts("      knows, takes the physical-wire path.\n");
        }
        u::newline();
    }

    u::puts("NETBOOT: ");
    u::putu((unsigned long)g_pass);
    u::puts(" ok, ");
    u::putu((unsigned long)g_fail);
    u::puts(" failed\n");
    return u::end(g_fail ? 1 : 0);
}
