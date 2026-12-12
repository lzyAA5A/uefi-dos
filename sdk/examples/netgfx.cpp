/*
 * BROWSEG -- a graphical web browser for UEFI-DOS.
 *
 * The text browser (BROWSE.EXE) prints a page into the console.  This one
 * draws: a dithered desktop, a raised window with a title bar and a menu row,
 * the page laid out in the sixteen EGA/VGA colours with the kernel's 8x8 font,
 * a scroll bar and a status bar.  The pixels come from DOS API 1.07
 * (svc->gfx_*), the page buffer comes from the 64-bit native heap, and the
 * bytes come from the same tiny TCP stack over the emulated NE2000 or the
 * firmware NIC.
 *
 *   RUN64 BROWSEG.EXE http://10.0.2.2/            (virtual LAN)
 *   RUN64 BROWSEG.EXE http://example.com/ --dns 10.0.2.3
 *   RUN64 BROWSEG.EXE http://10.0.2.2/ --once     (draw, then exit on a key)
 *
 * Keys: SPACE/ENTER next page, B back, R reload, 1..9 follow that link,
 *       arrows scroll by one line, Q quit.
 */
#include "uefidos/cxx.h"
#include "uefidos/net.h"
#include "uefidos/gfx.h"

#define PAGE_MAX   24576
#define TEXT_MAX   16384
#define LINK_MAX   24
#define HREF_MAX   200
#define URL_MAX    200

#define WIN_X       6
#define WIN_Y       4
#define WIN_W     628
#define WIN_H     342
#define BODY_X     12
#define BODY_Y     46
#define BODY_W    596
#define BODY_H    256
#define COLS      (BODY_W / 8)
#define ROWS      (BODY_H / 8)

namespace u = uefidos::cxx11;

namespace {

struct Link {
    char href[HREF_MAX];
    int  number;
};

char   g_url[URL_MAX];
char   g_host[URL_MAX];
char   g_path[URL_MAX];
char   g_text[TEXT_MAX];
int    g_text_len;
Link   g_links[LINK_MAX];
int    g_link_count;
int    g_scroll;
int    g_status_ok;
char   g_status[128];
char   g_log_path[64];
unsigned long g_bytes;

void say(const char *s) { u::puts(s); }

/* decimal without printf (the SDK has no libc) */
char *num(char *buf, unsigned v)
{
    char tmp[12];
    int n = 0, i = 0;
    if (!v) tmp[n++] = '0';
    while (v) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (n) buf[i++] = tmp[--n];
    buf[i] = 0;
    return buf;
}

void set_status(const char *s, int ok)
{
    int i = 0;
    g_status_ok = ok;
    while (s && *s && i < (int)sizeof(g_status) - 1) g_status[i++] = *s++;
    g_status[i] = 0;
}

int  is_space(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
int  lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

int starts_with_ci(const char *s, const char *pre)
{
    while (*pre) {
        if (lower((unsigned char)*s) != lower((unsigned char)*pre)) return 0;
        s++; pre++;
    }
    return 1;
}

/* ---------------- HTML -> plain text, plus the links ---------------- */
void add_link(const char *href, int number)
{
    int i = 0;
    if (g_link_count >= LINK_MAX) return;
    while (href && *href && i < HREF_MAX - 1) { g_links[g_link_count].href[i] = *href++; i++; }
    g_links[g_link_count].href[i] = 0;
    g_links[g_link_count].number = number;
    g_link_count++;
}

void emit(char c)
{
    if (g_text_len < TEXT_MAX - 1) g_text[g_text_len++] = c;
}

/* URL of <a href="...">: returns the number of the link once inside the tag */
int parse_href(const char *tag, char *out, int outmax)
{
    const char *p = tag;
    while (*p) {
        if ((p[0] == 'h' || p[0] == 'H') && starts_with_ci(p, "href")) {
            p += 4;
            while (*p == ' ' || *p == '=' ) p++;
            if (*p == '"' || *p == '\'') {
                char q = *p++;
                int i = 0;
                while (*p && *p != q && i < outmax - 1) out[i++] = *p++;
                out[i] = 0;
                return i > 0;
            }
        }
        p++;
    }
    return 0;
}

int strip_html(const char *body, int len, int *nlink)
{
    int i = 0, skip = 0, title = 0, para = 0;
    char tag[512];
    char href[HREF_MAX];

    g_text_len = 0;
    g_link_count = 0;
    *nlink = 0;

    while (i < len) {
        char c = body[i];
        if (c == '<') {
            int t = 0;
            int j = i + 1;
            while (j < len && body[j] != '>' && t < (int)sizeof(tag) - 1) tag[t++] = body[j++];
            tag[t] = 0;
            if (starts_with_ci(tag, "script") || starts_with_ci(tag, "style")) skip = 1;
            else if (starts_with_ci(tag, "/script") || starts_with_ci(tag, "/style")) skip = 0;
            else if (!skip) {
                if (starts_with_ci(tag, "title")) title = 1;
                else if (starts_with_ci(tag, "/title")) title = 0;
                else if (starts_with_ci(tag, "br") || starts_with_ci(tag, "p>")
                         || starts_with_ci(tag, "/p") || starts_with_ci(tag, "/h")
                         || starts_with_ci(tag, "/div") || starts_with_ci(tag, "/tr")
                         || starts_with_ci(tag, "li")) para = 1;
                else if (starts_with_ci(tag, "a ")) {
                    href[0] = 0;
                    if (parse_href(tag, href, HREF_MAX)) {
                        add_link(href, g_link_count + 1);
                        emit('[');
                        emit((char)('0' + (g_link_count % 10)));
                        emit(']');
                        emit(' ');
                    }
                }
            }
            i = j + 1;
            if (para && !title) {
                emit('\n');
                emit('\n');
                para = 0;
            }
            continue;
        }
        i++;
        if (skip) continue;
        if (c == '&') {
            if (starts_with_ci(body + i, "amp;"))  { emit('&'); i += 4; continue; }
            if (starts_with_ci(body + i, "lt;"))  { emit('<'); i += 3; continue; }
            if (starts_with_ci(body + i, "gt;"))  { emit('>'); i += 3; continue; }
            if (starts_with_ci(body + i, "quot;")) { emit('"'); i += 5; continue; }
            if (starts_with_ci(body + i, "nbsp;")) { emit(' '); i += 5; continue; }
            if (starts_with_ci(body + i, "#39;")) { emit('\''); i += 4; continue; }
            emit('&');
            continue;
        }
        if (c == '\r') continue;
        emit(c);
    }
    while (g_text_len > 0 && is_space((unsigned char)g_text[g_text_len - 1])) g_text_len--;
    g_text[g_text_len] = 0;
    *nlink = g_link_count;
    return g_text_len;
}

/* hand the text to the caller as wrapped lines (destructive in place) */
int wrap_text(int width)
{
    int i = 0, col = 0, last_space = -1;
    while (i < g_text_len) {
        char c = g_text[i];
        if (c == '\n') { col = 0; last_space = -1; i++; continue; }
        if (col >= width) {
            if (last_space >= 0) { g_text[last_space] = '\n'; col = i - last_space - 1; last_space = -1; }
            else { g_text[i] = 0; /* hard break */ g_text[i] = '\n'; col = 0; }
        }
        if (c == ' ') last_space = i;
        col++;
        i++;
    }
    return g_text_len;
}

/* ---------------- drawing ---------------- */
void draw_chrome(void)
{
    int y;

    gfx_desktop(GFX_BLUE, GFX_CYAN);
    gfx_fill(WIN_X, WIN_Y, WIN_W, WIN_H, GFX_LIGHTGREY);
    gfx_bevel(WIN_X, WIN_Y, WIN_W, WIN_H, GFX_WHITE, GFX_DARKGREY);

    /* title bar */
    gfx_fill(WIN_X + 3, WIN_Y + 3, WIN_W - 6, 16, GFX_BLUE);
    gfx_text_clip(WIN_X + 8, WIN_Y + 7, "UEFI-DOS Browser", GFX_WHITE, GFX_TRANSPARENT, WIN_X + 200);
    gfx_text_clip(WIN_X + 224, WIN_Y + 7, g_url, GFX_LIGHTCYAN, GFX_TRANSPARENT, WIN_X + WIN_W - 40);
    gfx_fill(WIN_X + WIN_W - 27, WIN_Y + 5, 11, 11, GFX_LIGHTGREY);
    gfx_bevel(WIN_X + WIN_W - 27, WIN_Y + 5, 11, 11, GFX_WHITE, GFX_DARKGREY);
    gfx_text(WIN_X + WIN_W - 25, WIN_Y + 7, "x", GFX_BLACK, GFX_TRANSPARENT);

    /* menu row */
    gfx_fill(WIN_X + 3, WIN_Y + 21, WIN_W - 6, 16, GFX_LIGHTGREY);
    gfx_text(WIN_X + 8, WIN_Y + 25, "File   Page   Links   Help", GFX_BLACK, GFX_TRANSPARENT);
    gfx_hline(WIN_X + 3, WIN_Y + 38, WIN_W - 6, GFX_DARKGREY);

    /* page body */
    gfx_fill(BODY_X - 2, BODY_Y - 4, BODY_W + 8, BODY_H + 8, GFX_WHITE);
    gfx_box(BODY_X - 3, BODY_Y - 5, BODY_W + 10, BODY_H + 10, GFX_DARKGREY);

    /* scroll bar */
    gfx_fill(BODY_X + BODY_W + 6, BODY_Y - 4, 12, BODY_H + 8, GFX_LIGHTGREY);
    gfx_bevel(BODY_X + BODY_W + 6, BODY_Y - 4, 12, BODY_H + 8, GFX_DARKGREY, GFX_WHITE);
    for (y = 0; y < BODY_H + 8; y += 6)
        gfx_px_set(BODY_X + BODY_W + 12, BODY_Y - 4 + y, GFX_DARKGREY);

    /* status bar */
    gfx_fill(WIN_X + 3, WIN_Y + WIN_H - 22, WIN_W - 6, 18, GFX_LIGHTGREY);
    gfx_bevel(WIN_X + 3, WIN_Y + WIN_H - 22, WIN_W - 6, 18, GFX_DARKGREY, GFX_WHITE);
}

void draw_status(void)
{
    char line[200];
    int i = 0, w = WIN_W - 20;
    const char *keys = "  SPACE next   B back   R reload   1-9 link   Q quit";
    i = 0;
    while (g_status[i] && i < w - 90) { line[i] = g_status[i]; i++; }
    line[i] = 0;
    gfx_text(WIN_X + 8, WIN_Y + WIN_H - 21, line,
             g_status_ok ? GFX_BLACK : GFX_RED, GFX_TRANSPARENT);

    line[0] = 0;
    i = 0;
    while (keys[i]) { line[i] = keys[i]; i++; }
    line[i] = 0;
    gfx_text_clip(WIN_X + WIN_W - 12 - 8 * i, WIN_Y + WIN_H - 21, line,
                  GFX_DARKGREY, GFX_TRANSPARENT, WIN_X + WIN_W - 8);
}

void draw_page(void)
{
    int row, first = g_scroll;
    int max_rows = ROWS;

    for (row = 0; row < max_rows; row++) {
        int line = first + row;
        const char *p = g_text;
        int n = 0, col = 0;
        if (!g_text_len) break;
        /* walk to the wanted line */
        while (*p && n < line) { if (*p == '\n') n++; p++; }
        if (n < line) break;
        while (*p && *p != '\n' && col < COLS) {
            gfx_char(BODY_X + col * 8, BODY_Y + row * 8, (unsigned char)*p,
                     GFX_BLACK, GFX_TRANSPARENT);
            p++;
            col++;
        }
    }
    gfx_flip();
}

int total_lines(void)
{
    int n = 1, i;
    for (i = 0; i < g_text_len; i++) if (g_text[i] == '\n') n++;
    return n;
}

void scroll_to(int line)
{
    int maxs = total_lines() - ROWS;
    if (line < 0) line = 0;
    if (maxs < 0) maxs = 0;
    if (line > maxs) line = maxs;
    g_scroll = line;
}

/* ---------------- page fetch ---------------- */
int fetch(const char *host, const char *path, unsigned char *page, int maxpage)
{
    net_if ni;
    net_lease lease;
    net_ip dns;
    int n;

    say("BROWSEG: probing the card\n");
    if (net_probe(&ni, net_make_ip(0, 0, 0, 0)) != 0) {
        set_status("no network card", 0);
        return -1;
    }
    if (net_dhcp(&ni, &lease, 180) == 0) {
        ni.ip = lease.yiaddr;
        dns = lease.have_dns ? lease.dns : lease.router;
        {
            char note[96], nb[12];
            int i = 0;
            const char *pre = "dhcp ";
            while (*pre) note[i++] = *pre++;
            for (int k = 0; k < 4; k++) {
                num(nb, lease.yiaddr.b[k]);
                for (char *q = nb; *q; q++) note[i++] = *q;
                if (k < 3) note[i++] = '.';
            }
            note[i] = 0;
            set_status(note, 1);
        }
    } else {
        dns = net_make_ip(0, 0, 0, 0);
        set_status("no dhcp answer -- using the address in the URL", 1);
    }
    say("BROWSEG: fetching ");
    say(g_url);
    u::newline();
    n = net_http_get(&ni, host, path, dns, (char *)page, maxpage, 220);
    if (n < 0) {
        set_status("the fetch failed (no answer from the server)", 0);
        return -1;
    }
    g_bytes = (unsigned long)n;
    return n;
}

void split_url(const char *url)
{
    const char *p = url;
    int i = 0;
    g_host[0] = 0;
    g_path[0] = '/';
    g_path[1] = 0;
    if (starts_with_ci(p, "http://")) p += 7;
    while (*p && *p != '/' && i < URL_MAX - 1) g_host[i++] = *p++;
    g_host[i] = 0;
    if (*p == '/') {
        i = 0;
        while (*p && i < URL_MAX - 1) g_path[i++] = *p++;
        g_path[i] = 0;
    }
}

const char *arg_value(const char *args, const char *name, char *out, int cap)
{
    const char *p = args;
    int n = 0;
    while (name[n]) n++;
    while (p && *p) {
        if (starts_with_ci(p, name) && (p[n] == ' ' || p[n] == '=')) {
            int i = 0;
            p += n;
            while (*p == ' ' || *p == '=') p++;
            while (*p && *p != ' ' && i < cap - 1) out[i++] = *p++;
            out[i] = 0;
            return out;
        }
        p++;
    }
    return 0;
}

}  /* namespace */

extern "C" int uefidos_main(const uefidos_exports *api, const char *args)
{
    unsigned char *page = 0;
    int once = 0, failed = 0, ch, scan, nlink = 0, len;
    const char *p;

    u::begin(api, args);

    if (args && arg_value(args, "--log", g_log_path, sizeof g_log_path)) rt_log_open(g_log_path);
    for (p = args ? args : ""; *p; p++)
        if (starts_with_ci(p, "--once")) once = 1;

    g_url[0] = 0;
    if (args) {
        for (p = args; *p; p++) {
            if (starts_with_ci(p, "http://")) {
                int i = 0;
                while (*p && *p != ' ' && i < URL_MAX - 1) g_url[i++] = *p++;
                g_url[i] = 0;
                break;
            }
        }
    }
    if (!g_url[0]) {
        say("browse: usage: BROWSEG http://host/path [--once] [--log FILE]");
        return u::end(2);
    }
    split_url(g_url);

    if (gfx_begin(640, 350) != 0) {
        say("browse: this build has no framebuffer service (DOS API 1.07)");
        return u::end(3);
    }

    draw_chrome();
    gfx_text(BODY_X, BODY_Y + 8, "contacting the network ...", GFX_DARKGREY, GFX_TRANSPARENT);
    gfx_flip();

    page = new unsigned char[PAGE_MAX];
    if (!page) {
        say("browse: out of heap");
        gfx_end();
        return u::end(4);
    }

    set_status("", 1);
    len = fetch(g_host, g_path, page, PAGE_MAX);
    if (len > 0) {
        len = strip_html((const char *)page, len, &nlink);
        wrap_text(COLS);
        scroll_to(0);
        {
            char note[96], nb[24];
            int i = 0;
            num(nb, (unsigned)g_bytes);
            for (char *q = nb; *q; q++) note[i++] = *q;
            for (const char *q = " bytes, "; *q; q++) note[i++] = *q;
            num(nb, (unsigned)nlink);
            for (char *q = nb; *q; q++) note[i++] = *q;
            for (const char *q = " link(s)"; *q; q++) note[i++] = *q;
            note[i] = 0;
            set_status(note, 1);
        }
        u::puts("BROWSEG: ");
        u::puts(g_url);
        u::putc('\n');
        u::puts("BROWSEG: rendered ");
        u::putu((unsigned)g_bytes);
        u::puts(" bytes, ");
        u::putu((unsigned)nlink);
        u::puts(" link(s)");
        u::newline();
    } else {
        failed = 1;
        draw_chrome();
    }

    for (;;) {
        draw_chrome();
        draw_page();
        draw_status();
        gfx_flip();

        {
            u8 sc = 0;
            ch = rt_getkey_scan(&sc);
            scan = (int)sc;
        }
        if (ch == 'q' || ch == 'Q' || ch == 27) break;
        if (ch == ' ') { scroll_to(g_scroll + ROWS - 2); continue; }
        if (ch == '\r' || ch == '\n') { scroll_to(g_scroll + 1); continue; }
        if (ch == 'b' || ch == 'B') { scroll_to(g_scroll - (ROWS - 2)); continue; }
        if (ch == 'r' || ch == 'R') {
            set_status("reloading ...", 1);
            len = fetch(g_host, g_path, page, PAGE_MAX);
            if (len > 0) {
                len = strip_html((const char *)page, len, &nlink);
                wrap_text(COLS);
                scroll_to(0);
                set_status("reloaded", 1);
            } else {
                set_status("reload failed", 0);
            }
            continue;
        }
        if (scan == 0x48) { scroll_to(g_scroll - 1); continue; }   /* up */
        if (scan == 0x50) { scroll_to(g_scroll + 1); continue; }   /* down */
        if (ch >= '1' && ch <= '9') {
            int want = ch - '0';
            for (int i = 0; i < g_link_count; i++) {
                if (g_links[i].number == want) {
                    int j = 0;
                    while (g_links[i].href[j] && j < URL_MAX - 1) { g_url[j] = g_links[i].href[j]; j++; }
                    g_url[j] = 0;
                    split_url(g_url);
                    len = fetch(g_host, g_path, page, PAGE_MAX);
                    if (len > 0) {
                        len = strip_html((const char *)page, len, &nlink);
                        wrap_text(COLS);
                        scroll_to(0);
                        set_status("followed a link", 1);
                    } else {
                        set_status("link fetch failed", 0);
                    }
                    break;
                }
            }
            continue;
        }
        if (once) break;
    }

    draw_chrome();
    gfx_text(BODY_X, BODY_Y + 8, "press any key to leave the browser", GFX_DARKGREY, GFX_TRANSPARENT);
    gfx_flip();
    delete[] page;
    gfx_end();
    if (g_log_path[0]) rt_log_close();
    say(failed ? "BROWSEG: no page was drawn\n" : "BROWSEG: done\n");
    return u::end(failed ? 1 : 0);
}
