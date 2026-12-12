/*
 * NETBROWSE -- a text browser for UEFI-DOS.
 *
 * It speaks the same four protocols the rest of the network stack speaks and
 * nothing else: DHCP for an address, DNS for a name, TCP for a connection,
 * HTTP/1.0 for the document.  What it does with the document is the part that
 * makes it a browser rather than a downloader: tags are stripped, entities
 * decoded, text wrapped to the console width, links numbered so they can be
 * followed, and a history so you can walk back.
 *
 *     NETBROWSE http://example.com/
 *     NETBROWSE example.com/index.html --dump
 *     NETBROWSE --dump http://example.com/ --log \BROWSE.TXT
 *
 * Keys while reading:  1..N then ENTER = follow that link
 *                      b = back   r = reload   h = home   q = quit
 *
 * --dump renders one page, prints the links and exits: that is what the
 * automated runs (harness, QEMU, a real machine) use, because a browser that
 * needs a human cannot be a regression test.
 */
#include "uefidos/cxx.h"
#include "uefidos/net.h"

namespace u = uefidos::cxx11;

namespace {

/* ---- console width ------------------------------------------------------ */
const int COL = 78;

/* ---- scratch buffers ---------------------------------------------------- */
/* Everything is static: a freestanding app has no reason to grow the heap for
 * a page buffer, and a fixed size makes an over-long page a visible message
 * ("truncated") instead of an out-of-memory surprise. */
const int PAGE_MAX   = 24576;      /* raw response, headers included        */
const int TEXT_MAX   = 24576;      /* rendered text                          */
const int LINK_MAX   = 32;
const int HREF_MAX   = 160;
const int HIST_MAX   = 8;

char  g_url[HREF_MAX * 2];
char  g_host[64];
char  g_path[HREF_MAX];
int   g_port = 80;

char  g_page[PAGE_MAX + 1];
int   g_page_len;
int   g_status;                    /* HTTP status code, 0 when not HTTP     */
char  g_location[HREF_MAX];
char  g_ctype[48];
int   g_chunked;

char  g_text[TEXT_MAX + 1];
int   g_text_len;

struct Link { char href[HREF_MAX]; char label[72]; };
Link  g_links[LINK_MAX];
int   g_nlinks;

char  g_title[80];
int   g_got_title;

struct Hist { char url[HREF_MAX * 2]; };
Hist  g_hist[HIST_MAX];
int   g_nhist;                     /* number of entries                     */
int   g_hist_pos;                  /* index of the page being shown         */

int   g_dump;                      /* --dump: no keys, one page, exit       */
int   g_link;                      /* --link N: follow link N, then exit     */

/* ======================================================================== */
/* small string helpers                                                     */
/* ======================================================================== */

int s_len(const char *s) { int n = 0; while (s && s[n]) n++; return n; }

int s_eqn(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++) {
        char ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        if (!ca) return 1;
    }
    return 1;
}

int s_eq(const char *a, const char *b) { return s_eqn(a, b, s_len(b) + 1); }

void s_cpy(char *dst, const char *src, int cap)
{
    int i = 0;
    if (cap <= 0) return;
    while (src && src[i] && i < cap - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

void s_cat(char *dst, const char *src, int cap)
{
    int i = s_len(dst);
    int j = 0;
    while (src && src[j] && i < cap - 1) { dst[i++] = src[j++]; }
    dst[i] = 0;
}

char s_lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

/* case-insensitive "does hay start with needle" */
int s_prefix(const char *hay, const char *needle)
{
    return s_eqn(hay, needle, s_len(needle));
}

void put_ip(net_ip ip)
{
    u::putu(ip.b[0]); u::putc('.');
    u::putu(ip.b[1]); u::putc('.');
    u::putu(ip.b[2]); u::putc('.');
    u::putu(ip.b[3]);
}

void say(const char *s) { u::puts(s); }

void say_line(const char *s) { u::puts(s); u::newline(); }

/* ======================================================================== */
/* the tiny renderer                                                         */
/* ======================================================================== */

void text_reset(void)
{
    g_text_len = 0;
    g_text[0] = 0;
    g_nlinks = 0;
    g_title[0] = 0;
    g_got_title = 0;
}

void text_push(char c)
{
    if (g_text_len < TEXT_MAX) {
        g_text[g_text_len++] = c;
        g_text[g_text_len] = 0;
    }
}

/* A word-wrap state machine: `col` is where the cursor is on the current
 * output line, `pending_space` remembers that whitespace was seen so a run of
 * spaces or a newline in the source collapses to one space (or none at the
 * start of a line), and `line_start` is where the current line begins inside
 * g_text -- wrapping needs to look back for a space, and after it replaces that
 * space with a newline the tail becomes the next line in place.  (Cost measured
 * before this: a hard break at column 78 turned "This" into "T" / "his".) */
int g_col;
int g_pending_space;
int g_line_start;

void out_newline(void)
{
    text_push('\n');
    g_line_start = g_text_len;
    g_col = 0;
    g_pending_space = 0;
}

/* The line is full: break at the last space if there is one, otherwise let the
 * long word run over (a URL with nowhere to break is better long than cut). */
void wrap_line(void)
{
    for (int i = g_text_len - 1; i >= g_line_start; i--) {
        if (g_text[i] == ' ') {
            g_text[i] = '\n';
            g_line_start = i + 1;
            g_col = g_text_len - g_line_start;
            return;
        }
    }
    out_newline();
}

void out_char(char c)
{
    if (c == '\r') return;
    if (c == '\n') { out_newline(); return; }
    if (c == ' ' || c == '\t') { g_pending_space = 1; return; }
    if (g_pending_space && g_col > 0) {
        text_push(' ');
        g_col++;
    }
    g_pending_space = 0;
    if (g_col >= COL) wrap_line();
    text_push(c);
    g_col++;
}

void out_str(const char *s) { while (*s) out_char(*s++); }

void out_number(int v)
{
    char buf[12];
    int i = 0;
    if (v == 0) { out_char('0'); return; }
    while (v > 0) { buf[i++] = (char)('0' + v % 10); v /= 10; }
    while (i > 0) out_char(buf[--i]);
}

/* ======================================================================== */
/* HTML -> text                                                              */
/* ======================================================================== */

/* Map an entity name to its character; returns 0 when unknown. */
char entity_of(const char *name, int len)
{
    struct { const char *n; char c; } tab[] = {
        { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' },
        { "apos", '\'' }, { "nbsp", ' ' }, { "copy", '(' }, { "reg", 'R' },
        { "hellip", '.' }, { "mdash", '-' }, { "ndash", '-' }, { "rsquo", '\'' },
        { "lsquo", '\'' }, { "ldquo", '"' }, { "rdquo", '"' }, { "trade", 'T' },
        { "deg", 'o' }, { "middot", '.' }, { "bull", '*' }, { "eacute", 'e' },
    };
    for (unsigned i = 0; i < sizeof(tab) / sizeof(tab[0]); i++) {
        int n = s_len(tab[i].n);
        if (n == len && s_eqn(name, tab[i].n, n)) return tab[i].c;
    }
    return 0;
}

/* Copy an attribute value out of a tag body: find `name="..."` or `name=...`. */
int attr_of(const char *tag, int taglen, const char *name, char *out, int cap)
{
    char low[512];
    int i, n = taglen < 511 ? taglen : 511;
    for (i = 0; i < n; i++) low[i] = s_lower(tag[i]);
    low[n] = 0;
    int nl = s_len(name);
    for (i = 0; i + nl < n; i++) {
        if (i > 0 && low[i - 1] != ' ' && low[i - 1] != '\t' && low[i - 1] != '\n') continue;
        if (!s_eqn(low + i, name, nl)) continue;
        int p = i + nl;
        while (p < n && (low[p] == ' ' || low[p] == '\t' || low[p] == '\n')) p++;
        if (p >= n || low[p] != '=') continue;
        p++;
        while (p < n && (low[p] == ' ' || low[p] == '\t')) p++;
        char quote = 0;
        if (p < n && (low[p] == '"' || low[p] == '\'')) { quote = low[p]; p++; }
        int o = 0;
        while (p < n) {
            char c = tag[p];
            if (quote) { if (c == quote) break; }
            else if (c == ' ' || c == '\t' || c == '\n' || c == '>') break;
            if (o < cap - 1) out[o++] = c;
            p++;
        }
        out[o] = 0;
        return o > 0;
    }
    if (cap) out[0] = 0;
    return 0;
}

int add_link(const char *href, const char *label)
{
    if (g_nlinks >= LINK_MAX) return 0;
    s_cpy(g_links[g_nlinks].href, href, HREF_MAX);
    s_cpy(g_links[g_nlinks].label, label, 72);
    g_nlinks++;
    return g_nlinks;
}

/* Turn the body into text.  This is deliberately not a general HTML engine:
 * it knows blocks, links, entities and the tags that decide whether text is
 * visible at all (script/style), which is what a reader needs from the pages a
 * 1990s-shaped browser can fetch. */
void render_html(const char *body, int len)
{
    int i = 0;
    int skip = 0;              /* inside <script>/<style>                     */
    int in_anchor = 0;
    char anchor_href[HREF_MAX];
    char anchor_text[72];
    int anchor_n = 0;
    int anchor_id = 0;
    char pending_tag[512];
    int blanks = 0;

    anchor_href[0] = 0;
    anchor_text[0] = 0;

    while (i < len) {
        char c = body[i];
        if (c == '<') {
            int j = i + 1, n = 0;
            int closing = 0;
            if (j < len && body[j] == '/') { closing = 1; j++; }
            while (j < len && body[j] != '>' && n < 510) pending_tag[n++] = body[j++];
            pending_tag[n] = 0;
            if (j < len && body[j] == '>') i = j + 1; else i = j;

            if (s_prefix(pending_tag, "script") || s_prefix(pending_tag, "style")) {
                skip = !closing;
                if (!closing) blanks = 0;
                continue;
            }
            if (skip) continue;

            if (s_prefix(pending_tag, "title") && !closing) {
                /* the next text run is the title */
                g_got_title = -1;          /* -1 = collecting               */
                continue;
            }
            if (s_prefix(pending_tag, "title") && closing && g_got_title == -1) {
                g_got_title = 1;
                continue;
            }
            if (s_prefix(pending_tag, "a ") || s_eq(pending_tag, "a")) {
                if (closing) {
                    if (in_anchor && anchor_id) {
                        s_cpy(g_links[anchor_id - 1].label, anchor_text, 72);
                    }
                    in_anchor = 0;
                    anchor_href[0] = 0;
                    anchor_text[0] = 0;
                    anchor_n = 0;
                    anchor_id = 0;
                } else if (attr_of(pending_tag, n, "href", anchor_href, HREF_MAX)) {
                    in_anchor = 1;
                    anchor_text[0] = 0;
                    anchor_n = 0;
                    anchor_id = add_link(anchor_href, "");
                    /* the marker doubles as the visible link number */
                    out_char('[');
                    out_number(anchor_id);
                    out_char(']');
                }
                continue;
            }
            if (s_prefix(pending_tag, "img")) {
                char alt[64];
                if (attr_of(pending_tag, n, "alt", alt, sizeof(alt)) && alt[0]) {
                    out_str("[image: ");
                    out_str(alt);
                    out_str("] ");
                } else {
                    out_str("[image] ");
                }
                continue;
            }
            if (s_prefix(pending_tag, "br") || s_prefix(pending_tag, "p") ||
                s_prefix(pending_tag, "div") || s_prefix(pending_tag, "tr") ||
                s_prefix(pending_tag, "li") || s_prefix(pending_tag, "h1") ||
                s_prefix(pending_tag, "h2") || s_prefix(pending_tag, "h3") ||
                s_prefix(pending_tag, "h4") || s_prefix(pending_tag, "h5") ||
                s_prefix(pending_tag, "h6") || s_prefix(pending_tag, "table") ||
                s_prefix(pending_tag, "blockquote") || s_prefix(pending_tag, "ul") ||
                s_prefix(pending_tag, "ol") || s_prefix(pending_tag, "pre")) {
                if (blanks < 2) { out_newline(); blanks++; }
                continue;
            }
            if (s_prefix(pending_tag, "hr")) {
                out_newline();
                for (int k = 0; k < COL; k++) text_push('-');
                out_newline();
                blanks = 0;
                continue;
            }
            if (s_prefix(pending_tag, "td") || s_prefix(pending_tag, "th")) {
                out_str("  ");
                continue;
            }
            /* every other tag is invisible */
            continue;
        }
        if (skip) { i++; continue; }
        if (c == '&') {
            int j = i + 1, n = 0;
            char name[12];
            while (j < len && body[j] != ';' && body[j] != ' ' && n < 11 &&
                   j - i < 12) {
                name[n++] = body[j++];
            }
            name[n] = 0;
            char ch = 0;
            if (j < len && body[j] == ';' && n > 0) {
                if (name[0] == '#') {
                    int v = 0;
                    int k = 1;
                    if (name[1] == 'x' || name[1] == 'X') {
                        k = 2;
                        while (name[k]) {
                            char d = s_lower(name[k]);
                            int dv = (d >= '0' && d <= '9') ? d - '0'
                                   : (d >= 'a' && d <= 'f') ? d - 'a' + 10 : 99;
                            if (dv > 15) break;
                            v = v * 16 + dv;
                            k++;
                        }
                    } else {
                        while (name[k] >= '0' && name[k] <= '9') { v = v * 10 + (name[k] - '0'); k++; }
                    }
                    if (v >= 32 && v < 127) ch = (char)v;
                    i = j + 1;
                } else {
                    ch = entity_of(name, n);
                    i = j + 1;
                }
            }
            if (ch) {
                out_char(ch);
                if (in_anchor && anchor_n < 70) anchor_text[anchor_n++] = ch, anchor_text[anchor_n] = 0;
            } else if (!ch) {
                out_char('&');       /* not an entity after all */
                i++;
            }
            blanks = 0;
            continue;
        }
        if (g_got_title == -1) {
            /* collecting the title, which is printed as a heading */
            int tl = s_len(g_title);
            if ((c >= 32 && c < 127) && tl < 78) { g_title[tl] = c; g_title[tl + 1] = 0; }
            i++;
            continue;
        }
        out_char(c);
        if (in_anchor && anchor_n < 70 && c != '\n') {
            anchor_text[anchor_n++] = c;
            anchor_text[anchor_n] = 0;
        }
        if (c != ' ' && c != '\t' && c != '\n') blanks = 0;
        i++;
    }
    if (g_got_title == -1) g_got_title = 1;
}

/* ======================================================================== */
/* HTTP                                                                     */
/* ======================================================================== */

/* One CRLF-terminated line from `s` starting at `*pos`; returns its length and
 * leaves *pos on the next line.  Trailing CR/LF removed. */
int next_line(const char *s, int len, int *pos, char *out, int cap)
{
    int n = 0;
    int p = *pos;
    while (p < len && s[p] != '\n') {
        char c = s[p++];
        if (c != '\r' && n < cap - 1) out[n++] = c;
    }
    out[n] = 0;
    if (p < len && s[p] == '\n') p++;
    *pos = p;
    return n;
}

/* Undo chunked transfer-encoding in place; returns the new length. */
int dechunk(char *s, int len)
{
    int in = 0, out = 0;
    while (in < len) {
        int v = 0, digits = 0;
        while (in < len) {
            char c = s_lower(s[in]);
            int d = (c >= '0' && c <= '9') ? c - '0'
                  : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
            if (d < 0) break;
            v = v * 16 + d;
            digits++;
            in++;
        }
        while (in < len && s[in] != '\n') in++;
        if (in < len) in++;
        if (v <= 0) break;
        for (int i = 0; i < v && in < len; i++) s[out++] = s[in++];
        while (in < len && (s[in] == '\r' || s[in] == '\n')) in++;
        (void)digits;
    }
    s[out] = 0;
    return out;
}

/* Split "<a>://host[:port]/path" (or a bare host) into g_host/g_port/g_path. */
int parse_url(const char *url)
{
    const char *p = url;
    if (s_prefix(p, "http://")) p += 7;
    else if (s_prefix(p, "https://")) {
        say_line("NETBROWSE: https is not implemented (no TLS in this stack) -- "
                 "try the http:// form of the site");
        return -1;
    } else if (s_len(p) > 5 && s_eqn(p, "file:", 5)) {
        say_line("NETBROWSE: only http:// URLs are fetched");
        return -1;
    }
    int n = 0;
    while (p[n] && p[n] != '/' && p[n] != ':' && n < 63) {
        g_host[n] = p[n];
        n++;
    }
    g_host[n] = 0;
    if (!n) return -1;
    if (p[n] == ':') {
        int v = 0;
        n++;
        while (p[n] >= '0' && p[n] <= '9') { v = v * 10 + (p[n] - '0'); n++; }
        if (v > 0) g_port = v;
    }
    if (p[n] == '/') s_cpy(g_path, p + n, HREF_MAX);
    else s_cpy(g_path, "/", HREF_MAX);
    return 0;
}

/* Join a possibly relative href against the current URL. */
void resolve_href(const char *href, char *out, int cap)
{
    if (s_prefix(href, "http://") || s_prefix(href, "https://")) {
        s_cpy(out, href, cap);
        return;
    }
    if (href[0] == '/' && href[1] == '/') {          /* protocol-relative */
        s_cpy(out, "http:", cap);
        s_cat(out, href, cap);
        return;
    }
    if (href[0] == '/') {                             /* absolute path     */
        out[0] = 0;
        s_cat(out, "http://", cap);
        s_cat(out, g_host, cap);
        if (g_port != 80) {
            char pb[8];
            int i = 0, v = g_port;
            char rev[8];
            int k = 0;
            while (v > 0) { rev[k++] = (char)('0' + v % 10); v /= 10; }
            while (k > 0) pb[i++] = rev[--k];
            pb[i] = 0;
            s_cat(out, ":", cap);
            s_cat(out, pb, cap);
        }
        s_cat(out, href, cap);
        return;
    }
    if (href[0] == '#') {                             /* same page         */
        s_cpy(out, g_url, cap);
        return;
    }
    /* relative to the current directory of the path */
    out[0] = 0;
    s_cat(out, "http://", cap);
    s_cat(out, g_host, cap);
    if (g_port != 80) { /* keep the port */ }
    int dir = -1;
    for (int i = 0; g_path[i]; i++) if (g_path[i] == '/') dir = i;
    if (dir < 0) { s_cat(out, "/", cap); }
    else {
        char base[HREF_MAX];
        int i;
        for (i = 0; i <= dir && i < HREF_MAX - 1; i++) base[i] = g_path[i];
        base[i] = 0;
        s_cat(out, base, cap);
    }
    s_cat(out, href, cap);
}

void put_crlf(char *buf, int *len, int cap)
{
    if (*len < cap - 2) { buf[(*len)++] = 13; buf[(*len)++] = 10; }
}

void put_raw(char *buf, int *len, const char *s, int cap)
{
    while (*s && *len < cap - 1) buf[(*len)++] = *s++;
}

/* Fetch g_url into g_page once.  Returns the body length, or -1 when the
 * connection never opened, or 0 when it opened and nothing came back. */
int fetch_once(net_if *ni, net_ip dns)
{
    net_ip server;
    net_conn c;

    g_page_len = 0;
    g_status = 0;
    g_location[0] = 0;
    g_ctype[0] = 0;
    g_chunked = 0;

    if (net_parse_ip(g_host, &server) != 0) {
        u::puts("DNS: ");
        u::puts(g_host);
        if (net_ip_eq(dns, net_make_ip(0, 0, 0, 0))) {
            say_line(" -- no resolver in the lease, and the name is not a dotted quad");
            return -1;
        }
        if (net_dns(ni, dns, g_host, &server, 110) != 0) {
            say_line(" -- no answer");
            return -1;
        }
        say(" -> ");
        put_ip(server);
        u::newline();
    }

    if (net_tcp_open(ni, server, (unsigned short)g_port, &c, 160) != 0) {
        say_line("TCP: the connection never opened");
        return -1;
    }

    char req[400];
    int rl = 0;
    req[rl] = 0;
    put_raw(req, &rl, "GET ", sizeof(req));
    put_raw(req, &rl, g_path, sizeof(req));
    put_raw(req, &rl, " HTTP/1.0", sizeof(req));
    put_crlf(req, &rl, sizeof(req));
    put_raw(req, &rl, "Host: ", sizeof(req));
    put_raw(req, &rl, g_host, sizeof(req));
    put_crlf(req, &rl, sizeof(req));
    put_raw(req, &rl, "User-Agent: UEFI-DOS-NETBROWSE/1.0", sizeof(req));
    put_crlf(req, &rl, sizeof(req));
    put_raw(req, &rl, "Accept: text/html,text/plain,*/*", sizeof(req));
    put_crlf(req, &rl, sizeof(req));
    put_raw(req, &rl, "Connection: close", sizeof(req));
    put_crlf(req, &rl, sizeof(req));
    put_crlf(req, &rl, sizeof(req));

    if (net_tcp_send(ni, &c, req, rl) < 0) {
        say_line("TCP: the request could not be sent");
        net_tcp_close(ni, &c);
        return -1;
    }
    /* Say what the wire did.  A browser that prints nothing but "failed" turns
     * every network problem into the same bug report; these four numbers are
     * the difference between "the SYN-ACK never came", "the reply arrived with
     * the wrong sequence number" and "the peer sent an empty page". */
    int dbg_seg = 0, dbg_len = 0;
    unsigned char dbg_first[16];
    net_tcp_debug(&dbg_seg, &dbg_len, dbg_first);

    int total = 0, idle = 0;
    while (total < PAGE_MAX) {
        int n = net_tcp_recv(ni, &c, g_page + total, PAGE_MAX - total, 8);
        if (n > 0) { total += n; idle = 0; continue; }
        if (n < 0) break;                    /* closed or reset */
        if (++idle >= 4) break;              /* the peer said nothing more */
    }
    g_page[total] = 0;
    g_page_len = total;
    net_tcp_close(ni, &c);
    if (total == 0) {
        int seg2 = 0, len2 = 0;
        unsigned char first2[16];
        net_tcp_debug(&seg2, &len2, first2);
        u::puts("       tcp debug: segments ");
        u::putu((unsigned long)seg2);
        u::puts(", first ");
        u::putu((unsigned long)len2);
        say(" byte(s):");
        for (int i = 0; i < len2 && i < 16; i++) {
            u::putc(' ');
            u::putx(first2[i], 2);
        }
        u::newline();
    }
    (void)dbg_seg;
    (void)dbg_len;
    (void)dbg_first;
    return total;
}

/* One empty answer is not a diagnosis: a peer may close early, and a real
 * medium is allowed to lose a segment the stack has no retransmission timer
 * for.  A second attempt costs a moment and turns a flake into a page -- the
 * QEMU virtio run failed exactly once this way before this loop existed. */
int fetch(net_if *ni, net_ip dns)
{
    for (int attempt = 1; attempt <= 2; attempt++) {
        int n = fetch_once(ni, dns);
        if (n > 0) return n;
        if (attempt == 2) return n;
        say_line("       (no answer -- trying once more)");
    }
    return 0;
}

/* ======================================================================== */
/* page pipeline                                                            */
/* ======================================================================== */

int body_of(void)
{
    /* find the blank line that ends the headers */
    for (int i = 0; i + 1 < g_page_len; i++) {
        if (g_page[i] == '\n' && g_page[i + 1] == '\n') return i + 2;
        if (i + 3 < g_page_len && g_page[i] == '\r' && g_page[i + 1] == '\n' &&
            g_page[i + 2] == '\r' && g_page[i + 3] == '\n') return i + 4;
    }
    return -1;
}

/* Parse the head: status code, Location, Content-Type, chunked. */
void parse_head(int body_at)
{
    if (body_at < 0) body_at = g_page_len;
    int a = 0, b = 0;
    for (b = 0; b <= body_at && g_page[b]; b++) {
        if (g_page[b] == '\n') { (void)a; break; }
    }
    /* status line: "HTTP/1.x NNN ..." */
    if (s_prefix(g_page, "HTTP/")) {
        int i = 0;
        while (g_page[i] && g_page[i] != ' ') i++;
        while (g_page[i] == ' ') i++;
        int v = 0, d = 0;
        while (g_page[i] >= '0' && g_page[i] <= '9' && d < 4) { v = v * 10 + (g_page[i] - '0'); i++; d++; }
        if (d == 3) g_status = v;
    }
    /* header lines */
    int pos = 0, first = 1;
    char line[256];
    while (pos < body_at) {
        int n = next_line(g_page, body_at, &pos, line, sizeof(line));
        (void)n;
        if (first) { first = 0; continue; }
        if (!line[0]) break;
        if (s_prefix(line, "Location:")) {
            int p = 9;
            while (line[p] == ' ') p++;
            s_cpy(g_location, line + p, HREF_MAX);
        } else if (s_prefix(line, "Content-Type:")) {
            int p = 13;
            while (line[p] == ' ') p++;
            s_cpy(g_ctype, line + p, sizeof(g_ctype));
        } else if (s_prefix(line, "Transfer-Encoding:") &&
                   (s_prefix(line + 18, " chunked") || s_prefix(line + 18, "chunked"))) {
            g_chunked = 1;
        }
    }
}

int is_html(void)
{
    if (g_ctype[0]) return s_prefix(g_ctype, "text/html");
    return 1;                     /* no content type: look at the bytes */
}

/* Render the page currently in g_page.  Returns the body length. */
int render_page(void)
{
    int body_at = body_of();
    if (body_at < 0) {
        /* not an HTTP response at all */
        text_reset();
        g_col = 0;
        g_line_start = 0;
        g_pending_space = 0;
        for (int i = 0; i < g_page_len; i++) out_char(g_page[i]);
        return g_page_len;
    }
    parse_head(body_at);

    char *body = g_page + body_at;
    int blen = g_page_len - body_at;
    if (g_chunked) blen = dechunk(body, blen);

    text_reset();
    g_col = 0;
    g_line_start = 0;
    g_pending_space = 0;

    if (is_html()) {
        render_html(body, blen);
    } else {
        for (int i = 0; i < blen; i++) {
            if (body[i] == '\t') { out_str("  "); continue; }
            if (body[i] == '\r') continue;
            if (body[i] == '\n') { out_newline(); continue; }
            if (g_col >= COL) wrap_line();
            text_push(body[i]);
            g_col++;
        }
    }
    return blen;
}

/* Print the rendered text. */
void print_text(void)
{
    int i = 0;
    while (i < g_text_len) {
        int start = i;
        while (i < g_text_len && g_text[i] != '\n') i++;
        int n = i - start;
        if (n > 0) {
            char line[256];
            int k = n < 250 ? n : 250;
            for (int j = 0; j < k; j++) line[j] = g_text[start + j];
            line[k] = 0;
            u::puts(line);
        }
        u::newline();
        i++;
    }
}

void print_links(void)
{
    if (!g_nlinks) return;
    u::newline();
    say_line("---- links -------------------------------------------------");
    for (int i = 0; i < g_nlinks; i++) {
        u::putc('[');
        u::putu((unsigned long)(i + 1));
        u::puts("] ");
        if (g_links[i].label[0]) { u::puts(g_links[i].label); u::puts("  "); }
        u::puts(g_links[i].href);
        u::newline();
    }
}

void print_header_bar(void)
{
    u::newline();
    say_line("==============================================================");
    if (g_got_title == 1 && g_title[0]) {
        u::puts("  ");
        say_line(g_title);
        say_line("--------------------------------------------------------------");
    }
    u::puts("  ");
    u::puts(g_url);
    u::newline();
    u::puts("  ");
    if (g_status) { u::puts("HTTP "); u::putu((unsigned long)g_status); }
    else say("no status line");
    u::puts("  ");
    u::putu((unsigned long)g_page_len);
    say_line(" bytes");
    say_line("==============================================================");
}

/* ======================================================================== */
/* history + navigation                                                     */
/* ======================================================================== */

void hist_push(const char *url)
{
    if (g_hist_pos + 1 < g_nhist) {
        /* we are in the middle of history and went somewhere new */
        g_nhist = g_hist_pos + 1;
    }
    if (g_nhist < HIST_MAX) {
        s_cpy(g_hist[g_nhist].url, url, HREF_MAX * 2);
        g_hist_pos = g_nhist;
        g_nhist++;
    } else {
        /* roll the oldest out */
        for (int i = 1; i < HIST_MAX; i++) s_cpy(g_hist[i - 1].url, g_hist[i].url, HREF_MAX * 2);
        s_cpy(g_hist[HIST_MAX - 1].url, url, HREF_MAX * 2);
        g_hist_pos = HIST_MAX - 1;
    }
}

int ask(void)
{
    u::newline();
    say_line("[number] follow a link   b back   r reload   q quit");
    say("> ");
    char buf[8];
    int n = 0;
    for (;;) {
        int k = rt_getkey();
        if (k == 0x0D) break;
        if (k == 0x1B) { return 'q'; }
        if (k == 'q' || k == 'b' || k == 'r' || k == 'h') return k;
        if (k >= '0' && k <= '9' && n < 4) { buf[n++] = (char)k; u::putc((char)k); }
    }
    buf[n] = 0;
    u::newline();
    if (!n) return 'r';
    int v = 0;
    for (int i = 0; i < n; i++) v = v * 10 + (buf[i] - '0');
    if (v < 1 || v > g_nlinks) {
        say_line("no such link");
        return ' ';
    }
    return 1000 + v;
}

/* ======================================================================== */
/* main                                                                     */
/* ======================================================================== */

void print_banner(const net_lease *lease, net_if *ni)
{
    int m = ni->medium;
    say_line("NETBROWSE -- a text browser over DHCP/DNS/TCP");
    if (m >= 0) {
        say("medium: ");
        if (m & NET_MEDIUM_WIRE) {
            say("PHYSICAL WIRE -- frames go through the firmware NIC, link ");
            say_line((m & NET_MEDIUM_LINK) ? "up" : "DOWN");
        } else {
            say_line("virtual LAN inside the emulator  <-- NOT your cable");
        }
        /* Always, on both media: when the medium line looks wrong, the stage is
         * what says which call refused (see plat_net_stage()). */
        say("firmware NIC: ");
        say_line(net_stage_name(NET_MEDIUM_STAGE(m)));
    }
    say("card MAC ");
    for (int i = 0; i < 6; i++) {
        if (i) say(":");
        u::putx(ni->mac[i], 2);
    }
    u::newline();
    if (lease) {
        say("address ");
        put_ip(lease->yiaddr);
        say("  router ");
        put_ip(lease->have_router ? lease->router : lease->yiaddr);
        say("  dns ");
        if (lease->have_dns) put_ip(lease->dns);
        else say("(none offered)");
        u::newline();
    }
}

}   /* namespace */

/* ======================================================================== */
/* uefidos_main                                                             */
/* ======================================================================== */

extern "C" int uefidos_main(const uefidos_exports *api, const char *args)
{
    u::begin(api, args);

    /* ---- arguments ---- */
    char url_arg[HREF_MAX * 2];
    char log_path[64];
    url_arg[0] = 0;
    log_path[0] = 0;
    g_dump = 0;
    g_link = 0;

    const char *p = args ? args : "";
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (!rt_strncmp(p, "--dump", 6)) { g_dump = 1; p += 6; continue; }
        if (!rt_strncmp(p, "--link", 6)) {
            p += 6;
            while (*p == ' ' || *p == '\t') p++;
            int v = 0;
            while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; }
            g_link = v;
            g_dump = 1;
            continue;
        }
        if (!rt_strncmp(p, "--log", 5)) {
            p += 5;
            while (*p == ' ' || *p == '\t') p++;
            int n = 0;
            while (*p && *p != ' ' && *p != '\t' && n < 63) log_path[n++] = *p++;
            log_path[n] = 0;
            continue;
        }
        if (!url_arg[0]) {
            int n = 0;
            while (*p && *p != ' ' && *p != '\t' && n < HREF_MAX * 2 - 1) url_arg[n++] = *p++;
            url_arg[n] = 0;
            continue;
        }
        p++;
    }
    struct LogGuard {
        int on;
        ~LogGuard() { if (on) rt_log_close(); }
    } log_guard;
    log_guard.on = 0;
    if (log_path[0]) log_guard.on = rt_log_open(log_path);

    if (!url_arg[0]) {
        s_cpy(url_arg, "http://example.com/", sizeof(url_arg));
        say_line("(no URL given: trying http://example.com/)");
    }

    /* ---- network ---- */
    net_if ni;
    if (net_probe(&ni, net_make_ip(0, 0, 0, 0)) != 0) {
        say_line("NETBROWSE: no network card (the packet driver did not answer)");
        return u::end(1);
    }
    net_lease lease;
    int have_lease = (net_dhcp(&ni, &lease, 180) == 0);
    if (have_lease) {
        ni.ip = lease.yiaddr;
        ni.have_gw = 0;
    }
    print_banner(have_lease ? &lease : 0, &ni);
    if (!have_lease) {
        say_line("NETBROWSE: DHCP gave no answer -- the LAN has no server "
                 "(the emulator's own LAN and the harness wire both have one)");
        return u::end(2);
    }

    net_ip dns = lease.have_dns ? lease.dns : (lease.have_router ? lease.router
                                                               : lease.yiaddr);

    /* ---- page ---- */
    int checks_ok = 0, checks_bad = 0;
    int redirects = 0;

    hist_push(url_arg);
    s_cpy(g_url, url_arg, sizeof(g_url));

    for (;;) {
        if (parse_url(g_url) != 0) { checks_bad++; break; }
        u::puts("GET ");
        u::puts(g_url);
        u::newline();
        int got = fetch(&ni, dns);
        if (got <= 0) { checks_bad++; break; }
        checks_ok++;
        int bodylen = render_page();
        (void)bodylen;

        if (g_status >= 300 && g_status < 400 && g_location[0] && redirects < 3) {
            char next[HREF_MAX * 2];
            resolve_href(g_location, next, sizeof(next));
            redirects++;
            u::puts("  -> ");
            u::putu((unsigned long)g_status);
            u::puts(" redirect to ");
            u::puts(next);
            u::newline();
            s_cpy(g_url, next, sizeof(g_url));
            hist_push(g_url);
            continue;
        }
        break;
    }

    print_header_bar();
    if (g_status == 404) say_line("  (the server says this page does not exist)");
    if (g_status == 0) say_line("  (that was not an HTTP response -- see the raw text below)");
    u::newline();
    print_text();
    print_links();

    u::newline();
    say("page: ");
    u::putu((unsigned long)g_text_len);
    say(" chars of text, ");
    u::putu((unsigned long)g_nlinks);
    say(" link(s), ");
    u::putu((unsigned long)g_page_len);
    say_line(" bytes received");

    /* ---- --link N: the automated way to follow a link ---------------------
     * The key loop below is the human path; a regression test cannot press a
     * key, so the same navigation is reachable from the command line. */
    if (g_link > 0) {
        int idx = g_link - 1;
        if (idx >= g_nlinks) {
            u::puts("--link ");
            u::putu((unsigned long)g_link);
            say_line(": this page has no such link");
            checks_bad++;
        } else {
            char next[HREF_MAX * 2];
            resolve_href(g_links[idx].href, next, sizeof(next));
            u::newline();
            u::puts("following link ");
            u::putu((unsigned long)g_link);
            u::puts(" -> ");
            u::puts(next);
            u::newline();
            s_cpy(g_url, next, sizeof(g_url));
            hist_push(g_url);
            if (parse_url(g_url) == 0) {
                int got = fetch(&ni, dns);
                if (got > 0) {
                    checks_ok++;
                    render_page();
                    print_header_bar();
                    print_text();
                    print_links();
                } else {
                    say_line("that link did not load");
                    checks_bad++;
                }
            } else {
                checks_bad++;
            }
        }
    }

    /* ---- reading ---- */
    while (!g_dump) {
        int k = ask();
        if (k == 'q' || k == 0x1B) break;
        if (k == 'r') {
            int got = fetch(&ni, dns);
            if (got > 0) { render_page(); print_header_bar(); print_text(); print_links(); }
            continue;
        }
        if (k == 'b') {
            if (g_hist_pos > 0) {
                g_hist_pos--;
                s_cpy(g_url, g_hist[g_hist_pos].url, sizeof(g_url));
                if (parse_url(g_url) == 0 && fetch(&ni, dns) > 0) {
                    render_page();
                    print_header_bar();
                    print_text();
                    print_links();
                }
            } else {
                say_line("no earlier page");
            }
            continue;
        }
        if (k >= 1001) {
            int idx = k - 1001;
            if (idx < 0 || idx >= g_nlinks) continue;
            char next[HREF_MAX * 2];
            resolve_href(g_links[idx].href, next, sizeof(next));
            s_cpy(g_url, next, sizeof(g_url));
            hist_push(g_url);
            if (parse_url(g_url) == 0) {
                u::puts("GET ");
                u::puts(g_url);
                u::newline();
                int got = fetch(&ni, dns);
                if (got > 0) {
                    render_page();
                    print_header_bar();
                    print_text();
                    print_links();
                } else {
                    say_line("that link did not load");
                }
            }
            continue;
        }
    }

    u::newline();
    say("NETBROWSE: ");
    u::putu((unsigned long)checks_ok);
    say(" page(s) fetched, ");
    u::putu((unsigned long)checks_bad);
    say_line(" failed");
    return u::end(checks_bad ? 1 : 0);
}
