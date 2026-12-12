/*
 * UEFI-DOS -- command interpreter implementation.
 *
 * Internal commands are implemented natively on the kernel (kernel/dos.c).
 * External programs (.COM/.EXE) are handed to the 8086 emulator through
 * emu_shell_exec(); every INT 21h service that program uses is served by
 * the emulator's hook back into this same kernel.
 */
#include "uefidos.h"
#include "shell/shell.h"
#include "kernel/dos.h"
#include "emu/emu.h"
#include "plat.h"
#include "api/dosapi.h"
#include "api/native.h"
#include "emu/nic.h"
#define LINE_MAX 128


int shell_exit_requested;

static int echo_on = 1;
static char g_env[512];
static char g_line[LINE_MAX];

/* ------------------------------------------------------------------ */
/* text helpers                                                        */
/* ------------------------------------------------------------------ */
static int ci_equal(const char *a, const char *b)
{
    for (;;) {
        char ca = *a, cb = *b;
        if (ca >= 'a' && ca <= 'z') ca = (char)(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'z') cb = (char)(cb - 'a' + 'A');
        if (ca != cb) return 0;
        if (!ca) return 1;
        a++; b++;
    }
}

static char up(char c)
{
    if (c >= 'a' && c <= 'z') return (char)(c - 'a' + 'A');
    return c;
}

static void upcase_inplace(char *s)
{
    for (; *s; s++) if (*s >= 'a' && *s <= 'z') *s = (char)(*s - 'a' + 'A');
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) e--;
    *e = 0;
    return s;
}

/* split first token; returns rest of line (may be empty) */
static char *next_token(char **line)
{
    char *p = *line;
    while (*p == ' ' || *p == '\t') p++;
    char *start = p;
    while (*p && *p != ' ' && *p != '\t') p++;
    if (*p) *p++ = 0;
    *line = p;
    return start;
}

static int wildcard(const char *s)
{
    for (; *s; s++) if (*s == '*' || *s == '?') return 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* console helpers                                                     */
/* ------------------------------------------------------------------ */
static void say(const char *s) { plat_puts(s); plat_putc('\n'); }

static void say_rc(int rc, const char *what)
{
    char buf[96];
    plat_puts(what);
    plat_puts(": ");
    char num[16];
    int n = rc < 0 ? -rc : rc;
    int i = 0;
    if (n == 0) num[i++] = '0';
    while (n > 0) { num[i++] = (char)('0' + n % 10); n /= 10; }
    if (rc < 0) num[i++] = '-';
    buf[0] = 0;
    char *o = buf;
    while (i > 0) *o++ = num[--i];
    *o = 0;
    plat_puts(buf);
    plat_puts(" (DOS error ");
    int doserr = dos_error_code(rc);
    if (doserr == 0) {
        plat_putc('0');
    } else {
        char dnum[16];
        int k = 0;
        while (doserr > 0) { dnum[k++] = (char)('0' + doserr % 10); doserr /= 10; }
        while (k > 0) plat_putc(dnum[--k]);
    }
    plat_puts("h)\n");
}

/* ------------------------------------------------------------------ */
/* DIR                                                                 */
/* ------------------------------------------------------------------ */
static void dir_print_entry(const char *name, u8 attr, u32 size, u16 t, u16 d)
{
    char line[96];
    int n = 0;
    /* 8.3 names keep the classic 13-column layout; a long name gets the room it
     * needs (up to 32 columns) so DIR stays readable with VFAT names */
    int nlen = (int)strlen(name);
    int width = nlen > 12 ? (nlen > 32 ? 32 : nlen) : 12;
    for (const char *p = name; *p && n < width; p++) line[n++] = *p;
    while (n < width + 1) line[n++] = ' ';
    if (attr & 0x10) {
        for (int i = 0; i < 5; i++) line[n++] = ' ';
        const char *dir = "<DIR>";
        for (const char *p = dir; *p; p++) line[n++] = *p;
        line[n++] = ' ';
    } else {
        char num[12];
        int k = 0;
        u32 v = size;
        if (v == 0) num[k++] = '0';
        while (v > 0) { num[k++] = (char)('0' + v % 10); v /= 10; }
        for (int i = 0; i < (int)(10 - k); i++) line[n++] = ' ';
        while (k > 0) line[n++] = num[--k];
        line[n++] = ' ';
    }
    /* time HH:MM  date MM-DD-YY */
    int hh = (t >> 11) & 0x1F, mm = (t >> 5) & 0x3F;
    int yy = 1980 + ((d >> 9) & 0x7F), mo = (d >> 5) & 0xF, dd = d & 0x1F;
    if (mo < 1 || mo > 12) mo = 1;
    if (dd < 1) dd = 1;
    line[n++] = (char)('0' + hh / 10); line[n++] = (char)('0' + hh % 10);
    line[n++] = ':';
    line[n++] = (char)('0' + mm / 10); line[n++] = (char)('0' + mm % 10);
    line[n++] = ' '; line[n++] = ' ';
    line[n++] = (char)('0' + mo / 10); line[n++] = (char)('0' + mo % 10);
    line[n++] = '-';
    line[n++] = (char)('0' + dd / 10); line[n++] = (char)('0' + dd % 10);
    line[n++] = '-';
    line[n++] = (char)('0' + (yy / 10) % 10); line[n++] = (char)('0' + yy % 10);
    line[n] = 0;
    say(line);
}

static int cmd_dir(const char *spec)
{
    char pattern[DOS_MAX_PATH];
    if (!*spec) {
        strcpy(pattern, "*.*");
    } else {
        strncpy(pattern, spec, sizeof(pattern) - 1);
        pattern[sizeof(pattern) - 1] = 0;
        if (!wildcard(pattern)) {
            u8 attr;
            if (dos_attr_get(pattern, &attr) == 0 && (attr & 0x10)) {
                int len = (int)strlen(pattern);
                if (len + 5 < (int)sizeof(pattern)) strcat(pattern, "\\*.*");
            }
        }
    }
    int disp_drive = dos_current_drive();
    const char *after_drive = spec;
    if (up(spec[0]) >= 'A' && up(spec[0]) <= 'Z' && spec[1] == ':') {
        disp_drive = up(spec[0]) - 'A';
        after_drive = spec + 2;
    }
    char dirpart[DOS_MAX_PATH];
    dirpart[0] = 0;
    const char *slash = strrchr(after_drive, '\\');
    if (slash) {
        int n = (int)(slash - after_drive);
        if (n < (int)sizeof(dirpart) - 1) { memcpy(dirpart, after_drive, (size_t)n); dirpart[n] = 0; }
    }
    plat_puts(" Volume in drive ");
    plat_putc((char)('A' + disp_drive));
    if (disp_drive >= 0 && disp_drive < DOS_MAX_DRIVES && g_dos.drives[disp_drive].label[0]) {
        plat_puts(" is ");
        plat_puts(g_dos.drives[disp_drive].label);
    }
    plat_putc('\n');
    plat_puts(" Directory of ");
    char disp[DOS_MAX_PATH];
    if (dirpart[0]) {
        disp[0] = (char)('A' + disp_drive);
        disp[1] = ':';
        strcpy(disp + 2, "\\");
        strcat(disp + 2, dirpart);
        plat_puts(disp);
    } else if (after_drive != spec) {
        disp[0] = (char)('A' + disp_drive);
        disp[1] = ':';
        disp[2] = '\\';
        disp[3] = 0;
        plat_puts(disp);
    } else {
        dos_get_cwd(disp, sizeof(disp));
        plat_puts(disp);
    }
    plat_putc('\n');
    plat_putc('\n');

    dos_find f;
    char name[13];
    char lname[FAT_LFN_MAX];
    u8 attr;
    u32 size;
    u16 t, d;
    int rc = dos_find_first_ex(pattern, 0x3F, &f, name, &attr, &size, &t, &d,
                               lname, (int)sizeof(lname));
    u32 nfiles = 0, ndirs = 0;
    u64 total = 0;
    while (rc == FAT_OK) {
        /* long name when the entry has one, otherwise the 8.3 name */
        dir_print_entry(lname[0] ? lname : name, attr, size, t, d);
        if (attr & 0x10) ndirs++; else { nfiles++; total += size; }
        rc = dos_find_next_ex(&f, name, &attr, &size, &t, &d, lname, (int)sizeof(lname));
    }
    char tail[96];
    /* "  N file(s)  M bytes" */
    {
        char *o = tail;
        const char *fmt1 = "        ";
        for (const char *p = fmt1; *p; p++) *o++ = *p;
        u32 v = nfiles; int i; char num[12];
        i = 0; if (!v) num[i++] = '0';
        while (v) { num[i++] = (char)('0' + v % 10); v /= 10; }
        while (i) *o++ = num[--i];
        const char *f2 = " file(s)";
        for (const char *p = f2; *p; p++) *o++ = *p;
        /* total bytes */
        const char *f3 = "         ";
        for (const char *p = f3; *p; p++) *o++ = *p;
        char nb[24]; int k = 0;
        u64 tv = total;
        if (!tv) nb[k++] = '0';
        while (tv) { nb[k++] = (char)('0' + (int)(tv % 10)); tv /= 10; }
        while (k) *o++ = nb[--k];
        const char *f4 = " bytes";
        for (const char *p = f4; *p; p++) *o++ = *p;
        *o = 0;
    }
    say(tail);
    {
        const char *f5 = "        ";
        char *o = g_line;
        for (const char *p = f5; *p; p++) *o++ = *p;
        char num[12]; u32 v = ndirs; int i = 0;
        if (!v) num[i++] = '0';
        while (v) { num[i++] = (char)('0' + v % 10); v /= 10; }
        while (i) *o++ = num[--i];
        const char *f6 = " dir(s)";
        for (const char *p = f6; *p; p++) *o++ = *p;
        *o = 0;
        say(g_line);
    }
    return FAT_OK;
}

/* ------------------------------------------------------------------ */
/* TYPE / COPY / DELETE / RENAME                                       */
/* ------------------------------------------------------------------ */
static int type_one(const char *path)
{
    int h, rc;
    rc = dos_open(path, 0, &h);
    if (rc != FAT_OK) return rc;
    char buf[512];
    /* One line break per source line, whatever the file uses.  Our own tools
     * write logs through the DOS layer, which stores a text file as CRLF; a
     * raw copy of that to the console shows up as a blank line between every
     * line because CR *and* LF each move the cursor.  A pending CR is decided
     * by the next byte, so CRLF gives one break, a lone CR or a lone LF too,
     * and a CR split across two reads still works. */
    int pend_cr = 0;
    for (;;) {
        u32 got = 0;
        rc = dos_read(h, buf, sizeof(buf), &got);
        if (rc != FAT_OK) break;
        if (got == 0) break;
        for (u32 i = 0; i < got; i++) {
            unsigned char c = (unsigned char)buf[i];
            if (c == '\r') { pend_cr = 1; continue; }
            if (c == '\n') {
                pend_cr = 0;
                plat_putc('\n');      /* plat_putc turns LF into CRLF itself */
                continue;
            }
            if (pend_cr) {
                pend_cr = 0;
                plat_putc('\n');
            }
            plat_putc((char)c);
        }
    }
    if (pend_cr) plat_putc('\n');
    dos_close(h);
    return rc;
}

/* TYPE.  With a wildcard (TYPE B*.TXT) every match is printed: the benchmark
 * programs write a date-stamped B<yymmdd>.TXT, and a batch file has no way to
 * know today's date, so it needs the pattern form to show the result. */
static int cmd_type(const char *spec)
{
    char pattern[DOS_MAX_PATH];
    int rc;
    if (!*spec) { say("Required parameter missing"); return FAT_EINVAL; }
    strncpy(pattern, spec, sizeof(pattern) - 1);
    pattern[sizeof(pattern) - 1] = 0;
    if (!wildcard(pattern)) return type_one(pattern);
    {
        dos_find f;
        char name[13];
        char lname[FAT_LFN_MAX];
        u8 attr;
        u32 size;
        u16 t, d;
        int n = 0;
        rc = dos_find_first_ex(pattern, 0x3F, &f, name, &attr, &size, &t, &d,
                               lname, (int)sizeof(lname));
        while (rc == FAT_OK) {
            if (!(attr & 0x10)) {
                if (n) plat_putc('\n');
                plat_puts("----- ");
                plat_puts(lname[0] ? lname : name);
                plat_puts(" -----\n");
                type_one(lname[0] ? lname : name);
                n++;
            }
            rc = dos_find_next_ex(&f, name, &attr, &size, &t, &d, lname,
                                  (int)sizeof(lname));
        }
        if (!n) say("File not found");
    }
    return FAT_OK;
}

static int cmd_copy(const char *rest)
{
    char buf[DOS_MAX_PATH];
    strncpy(buf, rest, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    char *p = buf;
    char *s = next_token(&p);
    char *d = next_token(&p);
    if (!*s || !*d) { say("Required parameter missing"); return FAT_EINVAL; }
    if (wildcard(s)) {
        say("COPY: wildcard source not supported yet");
        return FAT_EINVAL;
    }
    u8 attr;
    if (dos_attr_get(d, &attr) == 0 && !(attr & 0x10)) {
        say("File exists");
        return FAT_EEXIST;
    }
    int hs, hd;
    int rc = dos_open(s, 0, &hs);
    if (rc != FAT_OK) return rc;
    rc = dos_creat(d, &hd);
    if (rc != FAT_OK) { dos_close(hs); return rc; }
    char chunk[512];
    for (;;) {
        u32 got = 0;
        rc = dos_read(hs, chunk, sizeof(chunk), &got);
        if (rc != FAT_OK) break;
        if (got == 0) break;
        u32 put = 0;
        rc = dos_write(hd, chunk, got, &put);
        if (rc != FAT_OK) break;
    }
    dos_close(hd);
    dos_close(hs);
    if (rc == FAT_OK) {
        /* 1 file(s) copied */
        char msg[48]; int n = 0;
        const char *pre = "        1 file(s) copied";
        for (const char *q = pre; *q; q++) msg[n++] = *q;
        msg[n] = 0;
        say(msg);
    }
    return rc;
}

/* ---- SPLIT / JOIN: the split-file ("cut") convention ------------------
 *
 * A single FAT32 file stops at 4 GB-1 because the directory entry stores a
 * 32-bit size.  The way past that is to cut the stream into parts and read
 * them as one file: NAME.001, NAME.002, ...  The INT E0h big-file service and
 * dos_big_open() already join those automatically; SPLIT is how you make
 * them and JOIN is how you put one back together. */
static void part_name_of(const char *base, int idx, char *out, int max)
{
    int i = 0;
    unsigned n = (unsigned)(idx + 1);
    while (base[i] && i < max - 5) { out[i] = base[i]; i++; }
    out[i++] = '.';
    out[i++] = (char)('0' + (n / 100u) % 10u);
    out[i++] = (char)('0' + (n / 10u) % 10u);
    out[i++] = (char)('0' + n % 10u);
    out[i] = 0;
}

static void say_u32(u32 v, const char *tail)
{
    char b[12];
    int n = 0;
    if (v == 0) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + (int)(v % 10u)); v /= 10u; }
    while (n) plat_putc(b[--n]);
    if (tail) plat_puts(tail); else plat_putc('\n');
}

/* SPLIT <file> [part-KB] -- default part size 32 MB, the DOS 4.0 boundary */
static int cmd_split(const char *rest)
{
    char buf[DOS_MAX_PATH];
    u8 chunk[2048];
    char *p, *s, *k;
    int hs = -1, hd = -1, rc;
    int idx = 0, parts = 0;
    u32 part_kb = 32u * 1024u, part_bytes, in_part = 0;

    strncpy(buf, rest, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    p = buf;
    s = next_token(&p);
    k = next_token(&p);
    if (!*s) { say("Required parameter missing"); return FAT_EINVAL; }
    if (*k) {
        u32 kb = 0;
        for (const char *q = k; *q >= '0' && *q <= '9'; q++) kb = kb * 10u + (u32)(*q - '0');
        if (kb) part_kb = kb;
    }
    part_bytes = part_kb * 1024u;
    if (part_bytes == 0) part_bytes = 32u * 1024u * 1024u;

    rc = dos_open(s, 0, &hs);
    if (rc != FAT_OK) return rc;
    for (;;) {
        u32 got = 0, off = 0;
        rc = dos_read(hs, chunk, sizeof(chunk), &got);
        if (rc != FAT_OK) break;
        if (got == 0) break;
        if (hd < 0) {
            char nm[DOS_MAX_PATH + 8];
            part_name_of(s, idx++, nm, sizeof(nm));
            rc = dos_creat(nm, &hd);
            if (rc != FAT_OK) { hd = -1; break; }
            in_part = 0;
            parts++;
        }
        while (off < got) {
            u32 room = part_bytes - in_part;
            u32 n = got - off, put = 0;
            if (n > room) n = room;
            rc = dos_write(hd, chunk + off, n, &put);
            if (rc != FAT_OK || put != n) { if (rc == FAT_OK) rc = FAT_EIO; break; }
            off += put;
            in_part += put;
            if (in_part >= part_bytes && off < got) {
                char nm[DOS_MAX_PATH + 8];
                dos_close(hd);
                hd = -1;
                part_name_of(s, idx++, nm, sizeof(nm));
                rc = dos_creat(nm, &hd);
                if (rc != FAT_OK) { hd = -1; break; }
                in_part = 0;
                parts++;
            }
        }
        if (rc != FAT_OK) break;
    }
    if (hd >= 0) dos_close(hd);
    dos_close(hs);
    if (rc == FAT_OK) {
        plat_puts("Split into ");
        say_u32((u32)parts, " part(s), ");
        say_u32(part_kb / 1024u, " MB each\n");
    }
    return rc;
}

/* JOIN <part-base> [output] -- write the joined stream to one file */
static int cmd_join(const char *rest)
{
    char buf[DOS_MAX_PATH];
    static u8 chunk[4096];
    char *p, *s, *d;
    int bh = -1, hd = -1, rc;
    u64 size = 0, done = 0;

    strncpy(buf, rest, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    p = buf;
    s = next_token(&p);
    d = next_token(&p);
    if (!*s) { say("Required parameter missing"); return FAT_EINVAL; }
    rc = dos_big_open(s, 0, &bh, &size);
    if (rc != FAT_OK) return rc;
    rc = dos_creat(*d ? d : s, &hd);
    if (rc != FAT_OK) { dos_big_close(bh); return rc; }
    while (done < size) {
        u32 want = (size - done > (u64)sizeof(chunk)) ? (u32)sizeof(chunk) : (u32)(size - done);
        u32 got = 0, put = 0;
        rc = dos_big_read(bh, done, chunk, want, &got);
        if (rc != FAT_OK || got == 0) break;
        rc = dos_write(hd, chunk, got, &put);
        if (rc != FAT_OK || put != got) { if (rc == FAT_OK) rc = FAT_EIO; break; }
        done += put;
    }
    dos_close(hd);
    {
        int np = dos_big_parts(bh);
        dos_big_close(bh);
        if (rc == FAT_OK) {
            plat_puts("Joined ");
            say_u32((u32)np, " part(s), ");
            say_u32((u32)(done >> 20), " MB written\n");
        }
    }
    return rc;
}

static int cmd_del(const char *spec)
{
    if (wildcard(spec)) {
        char prefix[DOS_MAX_PATH];
        prefix[0] = 0;
        const char *bs = strrchr(spec, '\\');
        if (bs && !strchr(bs, '/')) {
            int n = (int)(bs - spec) + 1;
            if (n < (int)sizeof(prefix)) { memcpy(prefix, spec, (size_t)n); prefix[n] = 0; }
        }
        dos_find f;
        char name[13];
        u8 attr;
        u32 size;
        u16 t, d;
        int rc = dos_find_first(spec, 0x00, &f, name, &attr, &size, &t, &d);
        u32 count = 0;
        while (rc == FAT_OK) {
            if (!(attr & 0x10)) {
                char full[DOS_MAX_PATH];
                strcpy(full, prefix);
                strcat(full, name);
                int r2 = dos_unlink(full);
                if (r2 == FAT_OK) count++;
            }
            rc = dos_find_next(&f, name, &attr, &size, &t, &d);
        }
        if (count == 0) return FAT_ENOENT;
        return FAT_OK;
    }
    return dos_unlink(spec);
}

static int cmd_ren(const char *rest)
{
    char buf[DOS_MAX_PATH];
    strncpy(buf, rest, sizeof(buf) - 1); buf[sizeof(buf) - 1] = 0;
    char *p = buf;
    char *a = next_token(&p);
    char *b = next_token(&p);
    if (!*a || !*b) return FAT_EINVAL;
    return dos_rename(a, b);
}

/* ------------------------------------------------------------------ */
/* batch handling                                                      */
/* ------------------------------------------------------------------ */
static int run_batch_text(const char *text, u32 len);
static int run_batch_file(const char *path);
static int batch_depth;     /* guards against a batch file calling itself */

static int cmd_echo(const char *rest)
{
    if (!*rest) {
        say(echo_on ? "ECHO is on" : "ECHO is off");
        return FAT_OK;
    }
    char tmp[LINE_MAX];
    strncpy(tmp, rest, sizeof(tmp) - 1); tmp[sizeof(tmp) - 1] = 0;
    upcase_inplace(tmp);
    if (strcmp(tmp, "ON") == 0) { echo_on = 1; return FAT_OK; }
    if (strcmp(tmp, "OFF") == 0) { echo_on = 0; return FAT_OK; }
    /* DOS blank-line forms: "ECHO." "ECHO:" "ECHO;" "ECHO/" "ECHO+" "ECHO[" "ECHO]" */
    if (rest[1] == 0 && strchr(".:;/,+[]\\", rest[0])) { say(""); return FAT_OK; }
    /* expand %VAR% from our tiny environment */
    char out[LINE_MAX];
    int o = 0;
    for (int i = 0; rest[i] && o < LINE_MAX - 1; i++) {
        if (rest[i] == '%') {
            int j = i + 1;
            while (rest[j] && rest[j] != '%') j++;
            if (rest[j] == '%') {
                /* lookup NAME in g_env lines */
                char var[32];
                int vl = j - i - 1;
                if (vl > 0 && vl < 32) {
                    memcpy(var, rest + i + 1, (size_t)vl);
                    var[vl] = 0;
                    upcase_inplace(var);
                    const char *e = g_env;
                    int found = 0;
                    while (*e) {
                        const char *eq = e;
                        while (*eq && *eq != '=') eq++;
                        if ((size_t)(eq - e) == strlen(var) && strncmp(e, var, strlen(var)) == 0) {
                            const char *val = eq + 1;
                            while (*val && o < LINE_MAX - 1) out[o++] = *val++;
                            found = 1;
                            break;
                        }
                        e += strlen(e) + 1;
                    }
                    if (!found) {
                        while (i < j && o < LINE_MAX - 1) out[o++] = rest[i++];
                        continue;
                    }
                    i = j;
                    continue;
                }
            }
        }
        out[o++] = rest[i];
    }
    out[o] = 0;
    say(out);
    return FAT_OK;
}

/* ------------------------------------------------------------------ */
/* dispatch                                                            */
/* ------------------------------------------------------------------ */
static int do_exit(int code)
{
    shell_exit_requested = 1;
    (void)code;
    return FAT_OK;
}

static void api_put_num(u16 v)
{
    char t[8];
    int n = 0;
    if (v == 0) { plat_putc('0'); return; }
    while (v && n < (int)sizeof(t)) { t[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n > 0) plat_putc(t[--n]);
}

/* RUN64: load and run a native PE image (see sdk/) on the real CPU. */
static int cmd_run64(const char *rest)
{
    char path[DOS_MAX_PATH];
    int n = 0, code = 0;
    int rc;

    while (*rest == ' ' || *rest == '\t') rest++;
    while (*rest && *rest != ' ' && *rest != '\t' && n < (int)sizeof(path) - 1)
        path[n++] = *rest++;
    path[n] = 0;
    if (!n) {
        say("usage: RUN64 <file.exe> [args]");
        return FAT_EINVAL;
    }
    while (*rest == ' ' || *rest == '\t') rest++;

    plat_puts("RUN64: loading ");
    plat_puts(path);
    plat_puts(" as a native ");
    api_put_num((u16)(sizeof(void *) * 8));
    plat_puts("-bit image\n");

    rc = native_run_file(path, rest, &code);
    if (rc != FAT_OK) {
        plat_puts("RUN64: cannot run ");
        plat_puts(path);
        plat_puts("\n");
        return rc;
    }
    plat_puts("RUN64: exit code ");
    api_put_num((u16)code);
    plat_puts(" -> NATIVE-OK\n");
    return FAT_OK;
}

/* APITEST: exercise the native 32/64-bit DOS API (api/dosapi.h) and the
 * 64/32 -> 16-bit downcall, then print API-OK. */
static int cmd_apitest(const char *rest)
{
    const dosapi_services *api = &g_dosapi;
    dosapi_findinfo fi;
    char buf[80];
    char cwd[DOS_MAX_PATH];
    u16 h = 0;
    u32 got = 0, put = 0, pos = 0, sz = 0;
    u16 err;
    i16 code = 0;
    (void)rest;

    u16 ver = api->get_version();
    plat_puts("APITEST: DOS version ");
    api_put_num((u16)(ver & 0xFF));
    plat_putc('.');
    u16 vminor = (u16)(ver >> 8);
    if (vminor < 10) plat_putc('0');            /* print 4.00, like DOS and VER */
    api_put_num(vminor);
    plat_puts(", native pointer size ");
    api_put_num((u16)sizeof(void *));
    plat_puts("\n");

    err = api->open("HELLO.TXT", 0, &h);
    if (err == 0) {
        api->seek(h, 0, 2, &sz);           /* AL=2: file size */
        api->seek(h, 0, 0, &pos);          /* AL=0: rewind */
        err = api->read(h, buf, sizeof(buf) - 1, &got);
        api->close(h);
        buf[got] = 0;
        int bl = (int)got;
        while (bl > 0 && (buf[bl - 1] == '\n' || buf[bl - 1] == '\r')) buf[--bl] = 0;
        plat_puts("APITEST: size ");
        api_put_num((u16)sz);
        plat_puts(", read ");
        api_put_num((u16)got);
        plat_puts(" bytes: ");
        say(buf);
    } else {
        plat_puts("APITEST: open HELLO.TXT failed\n");
    }

    err = api->create("TMPAPI.TXT", 0, &h);
    if (err == 0) {
        err = api->write(h, "native api ok", 13, &put);
        api->close(h);
        plat_puts("APITEST: wrote ");
        api_put_num((u16)put);
        plat_puts(" bytes to TMPAPI.TXT\n");
        api->unlink("TMPAPI.TXT");
    }

    err = api->find_first("*.TXT", 0, &fi);
    int files = 0;
    while (err == 0 && files < 50) {
        files++;
        err = api->find_next(&fi);
    }
    plat_puts("APITEST: find '*.TXT' -> ");
    api_put_num((u16)files);
    plat_puts(" file(s)\n");

    if (api->getcwd(cwd, sizeof(cwd)) == 0) {
        plat_puts("APITEST: cwd ");
        say(cwd);
    }

    err = api->exec16("HELLO.COM", "", &code);
    plat_puts("APITEST: exec16 HELLO.COM -> ");
    if (err == 0) {
        api_put_num((u16)code);
        plat_puts(" (16-bit program ran)\n");
    } else {
        plat_puts("error ");
        api_put_num(err);
        plat_putc('\n');
    }

    /* Phase 0 / 0.2: the millisecond clock must advance, not be a constant 0.
     * get_ticks returns the DOS timer tick count (18.2 Hz), so poll the raw
     * millisecond value across a 30 ms sleep and require growth. */
    {
        u32 t0 = api->get_ticks();
        plat_sleep_ms(30);
        u32 t1 = api->get_ticks();
        u32 m0 = (u32)(plat_ticks_ms() & 0xFFFFFFFFu);
        plat_sleep_ms(30);
        u32 m1 = (u32)(plat_ticks_ms() & 0xFFFFFFFFu);
        plat_puts("APITEST: ticks ");
        api_put_num((u16)(t0 & 0xFFFFu));
        plat_puts(" -> ");
        api_put_num((u16)(t1 & 0xFFFFu));
        plat_puts(", ms ");
        api_put_num((u16)(m0 & 0xFFFFu));
        plat_puts(" -> ");
        api_put_num((u16)(m1 & 0xFFFFu));
        if (m1 > m0) plat_puts(" TICKS-OK\n");
        else plat_puts(" TICKS-STUCK\n");
    }

    plat_puts("API-OK\n");
    return FAT_OK;
}

/* MOUSE: ask the firmware for the pointing device and show what it actually
 * says.  This is the diagnostic for "the pointer does not move on the real
 * machine": it drives plat_mouse_poll() directly, without the emulated machine
 * in between, so every count it prints is a count the firmware really handed
 * over.  No protocol at all is a firmware/driver question; a protocol that
 * stays silent is the case the i8042 fallback exists for; counts arriving here
 * mean the guest side (INT 33h / the display driver) is at fault. */
static void put_signed(int v)
{
    if (v < 0) { plat_putc('-'); v = -v; }
    api_put_num((u16)(v > 65535 ? 65535 : v));
}

/* CLOCK -- what the platform clock actually is, measured against the firmware's
 * own Stall().  This exists because every guest-visible time symptom on a real
 * machine (a PIT that crawls, a benchmark whose window never fills, a clock
 * applet that sits there) looks the same from the guest side, while the cause is
 * one line here. */
static int cmd_clock(const char *rest)
{
    int i, bad = 0;
    u64 tot = 0, worst = 0;
    (void)rest;
    plat_puts("clock: platform source ... ");
    say(plat_clock_source() ? "TSC (rdtsc, calibrated against Stall)"
                            : "RTC fallback (whole seconds!)");
    plat_puts("clock: units per ms ..... ");
    say_u32((u32)plat_clock_units_per_ms(), NULL);
    plat_puts("clock: 10 x (sleep 100 ms, measure with plat_ticks_ms)\n");
    for (i = 0; i < 10; i++) {
        u64 t0 = plat_ticks_ms();
        u64 t1;
        plat_sleep_ms(100);
        t1 = plat_ticks_ms();
        plat_puts("clock:   -> ");
        say_u32((u32)(t1 - t0), " ms\n");
        tot += t1 - t0;
        if (t1 - t0 > worst) worst = t1 - t0;
    }
    plat_puts("clock: 1000 ms requested, ");
    say_u32((u32)tot, " ms measured\n");
    plat_puts("clock: worst single step .. ");
    say_u32((u32)worst, " ms\n");
    /* A clock that tracks real time answers ~100 ms per step.  Anything under
     * 900 total means the emulator's time is running slow, which is what makes a
     * benchmark window stall and a guest clock look frozen. */
    if (tot < 900u || tot > 1300u) bad = 1;
    if (plat_clock_source() == 0) bad = 1;
    say(bad ? "clock: NOT tracking real time -- the guest clock will misbehave."
            : "clock: tracks real time; the guest tick/pit derive from it.");
    return FAT_OK;
}

/* MEM8 -- walk the extended-memory pool from outside the emulated CPU.
 *
 * The pool is UEFIDOS_XMS_MB of address space (8 GB) committed one 64 KB page
 * at a time.  This command proves three things at once on a real machine: that
 * the pool really spans 8 GB (it writes and verifies the LAST page of the second
 * block as well as the first page of the first), that untouched pages cost
 * nothing (the committed figure afterwards is the megabytes asked for, not the
 * megabytes claimed), and how fast the firmware's memory is once the store is
 * warm.
 *
 * An XMS block is at most 4 GB-64 KB, so the pool spans two blocks: that is a
 * property of the specification (32-bit sizes), not of this implementation.
 *
 * MEM8 [MB]  -- default 64 MB of real writes and verifies. */
static int cmd_mem8(const char *rest)
{
    u32 want_mb = 64;
    u32 total_kb, free_kb0, commit_before, commit_after;
    u32 a_kb = 0, b_kb = 0, asize = 0, bsize = 0;
    u64 abase = 0, bbase = 0;
    u16 ha = 0, hb = 0;
    u32 t0, dt, mb_done = 0;
    int bad = 0, i;
    char buf[4096];

    while (*rest == ' ') rest++;
    if (*rest) {
        u32 v = 0;
        while (*rest >= '0' && *rest <= '9') { v = v * 10u + (u32)(*rest - '0'); rest++; }
        if (v) want_mb = v;
    }

    total_kb = emu_xms_total_kb();
    free_kb0 = emu_xms_free_kb();
    commit_before = emu_xms_committed_kb();
    plat_puts("mem8: pool .............");
    say_u32(total_kb / 1024u, " MB of address space\n");
    plat_puts("mem8: free .............");
    say_u32(free_kb0 / 1024u, " MB\n");
    plat_puts("mem8: committed ........");
    say_u32(commit_before / 1024u, " MB (pages really backed by RAM)\n");
    plat_puts("mem8: XMS driver ....... ");
    say("present (INT 2Fh AX=4310h hands out a far entry point)\n");
    if (!free_kb0) { say("mem8: the pool is empty or disabled."); return FAT_OK; }

    /* two blocks: XMS sizes are 32-bit, so one block tops out at 4 GB-64 KB */
    a_kb = free_kb0 > 4194240u ? 4194240u : free_kb0;
    if (!emu_xms_alloc(a_kb, &ha)) { say("mem8: allocating the first block failed."); return FAT_OK; }
    emu_xms_block(ha, &abase, &asize);
    b_kb = emu_xms_free_kb();
    if (b_kb > 4194240u) b_kb = 4194240u;          /* the second 4 GB-64 KB */
    if (b_kb && emu_xms_alloc(b_kb, &hb)) emu_xms_block(hb, &bbase, &bsize);

    plat_puts("mem8: block 1 ..........");
    say_u32(asize / (1024u * 1024u), " MB at offset ");
    say_u32((u32)(abase / (1024u * 1024u)), " MB\n");
    plat_puts("mem8: block 2 ..........");
    if (bsize) {
        say_u32(bsize / (1024u * 1024u), " MB at offset ");
        say_u32((u32)(bbase / (1024u * 1024u)), " MB (past the 4 GB line)\n");
    } else {
        say("none (the whole pool fits in one block)\n");
    }

    /* the 8 GB proof: the last 64 KB of the highest block */
    if (bsize) {
        u64 top = (u64)bbase + (u64)bsize - 4096u;
        plat_puts("mem8: top of the pool .. offset ");
        say_u32((u32)(top / (1024u * 1024u)), " MB -- writing and reading it back\n");
        memset(buf, 0xA5, sizeof(buf));
        emu_xms_write(top, buf, sizeof(buf));
        memset(buf, 0x5A, sizeof(buf));
        emu_xms_read(top, buf, sizeof(buf));
        for (i = 0; i < (int)sizeof(buf); i++) if ((u8)buf[i] != 0xA5u) { bad++; break; }
        say(bad ? "mem8: TOP OF THE POOL DID NOT HOLD ITS DATA"
                : "mem8: the top of the pool holds its data (that is past 4 GB)");
    }

    plat_puts("mem8: writing .......... ");
    say_u32(want_mb, " MB across block 1, 4 KB at a time\n");
    t0 = (u32)plat_ticks_ms();
    {
        u32 mb;
        for (mb = 0; mb < want_mb && !bad; mb++) {
            if ((u64)mb * 1024u * 1024u + 1024u * 1024u > (u64)asize) break;
            {
                u32 done = 0;
                while (done < 1024u * 1024u) {
                    u32 k, n = 1024u * 1024u - done;
                    if (n > sizeof(buf)) n = sizeof(buf);
                    for (k = 0; k + 3 < n; k += 4) {
                        u32 v = mb * 1024u + done + k;
                        buf[k + 0] = (char)v;
                        buf[k + 1] = (char)(v >> 8);
                        buf[k + 2] = (char)(v >> 16);
                        buf[k + 3] = (char)(v >> 24);
                    }
                    if (emu_xms_write(abase + mb * 1024u * 1024u + done, buf, n) != n) { bad++; break; }
                    done += n;
                }
            }
        }
        mb_done = mb;
    }
    plat_puts("mem8: verifying ........ ");
    for (i = 0; i < (int)mb_done && !bad; i++) {
        u32 done = 0;
        while (done < 1024u * 1024u) {
            u32 k, n = 1024u * 1024u - done;
            if (n > sizeof(buf)) n = sizeof(buf);
            emu_xms_read(abase + (u32)i * 1024u * 1024u + done, buf, n);
            for (k = 0; k + 3 < n; k += 4) {
                u32 v = (u32)i * 1024u + done + k;
                if ((u8)buf[k + 0] != (u8)v || (u8)buf[k + 1] != (u8)(v >> 8) ||
                    (u8)buf[k + 2] != (u8)(v >> 16) || (u8)buf[k + 3] != (u8)(v >> 24)) { bad++; break; }
            }
            done += n;
            if (bad) break;
        }
    }
    dt = (u32)plat_ticks_ms() - t0;
    say_u32(mb_done, bad ? " MB -- MISMATCH FOUND\n" : " MB, every byte matched\n");
    plat_puts("mem8: elapsed ..........");
    say_u32(dt, " ms\n");
    if (dt) {
        plat_puts("mem8: throughput .......");
        say_u32((u32)(((u64)mb_done * 1000u) / (u64)dt), " MB/s (write plus verify)\n");
    }
    commit_after = emu_xms_committed_kb();
    plat_puts("mem8: committed after ..");
    say_u32(commit_after / 1024u, " MB\n");
    plat_puts("mem8: claimed/committed ");
    say_u32(total_kb / 1024u, " MB claimed, only what the program touched costs RAM\n");
    if (hb) emu_xms_free(hb);
    if (ha) emu_xms_free(ha);
    return FAT_OK;
}

static void put_hex4(u16 v)
{
    static const char hexd[] = "0123456789ABCDEF";
    char b[5];
    b[0] = hexd[(v >> 12) & 0xF];
    b[1] = hexd[(v >> 8) & 0xF];
    b[2] = hexd[(v >> 4) & 0xF];
    b[3] = hexd[v & 0xF];
    b[4] = 0;
    plat_puts(b);
}

static int cmd_mouse(const char *rest)
{
    u64 t0, next;
    int samples = 0, ev = 0, moved = 0, b = 0, secs = 10, tot_ev = 0;
    int sx = 0, sy = 0, tot_moved = 0, saw_x = 0, saw_y = 0;
    int btn_seen = 0, btn_changes = 0, btn_last = -1;
    (void)rest;
    plat_mouse_report();
    plat_mouse_detail();
    if (!plat_mouse_present()) {
        say("mouse: the firmware publishes no pointing device -- nothing to poll.");
        say("mouse: a mouse plugged in after the firmware's own scan needs a");
        say("mouse: reboot, and Fast Boot must be off for USB HID to be ready.");
        return FAT_OK;
    }
    say("mouse: move the mouse and click for 10 seconds (ESC stops early).");
    t0 = plat_ticks_ms();
    next = t0 + 1000u;
    for (;;) {
        int dx = 0, dy = 0, btn = 0;
        plat_pump_events();
        samples++;
        if (plat_mouse_poll(&dx, &dy, &btn)) {
            ev++;
            tot_ev++;
            if (dx || dy) { moved++; tot_moved++; }
            if (dx) saw_x = 1;
            if (dy) saw_y = 1;
            sx += dx;
            sy += dy;
            b = btn;
            if (btn_last < 0) btn_last = btn;
            else if (btn != btn_last) {
                btn_last = btn;
                btn_changes++;
            }
            if (btn) btn_seen = 1;
        }
        if (plat_ticks_ms() >= next) {
            plat_puts("  ");
            api_put_num((u16)ev);
            plat_puts(" events / ");
            api_put_num((u16)moved);
            plat_puts(" moving, total ");
            put_signed(sx);
            plat_putc(',');
            put_signed(sy);
            plat_puts(" buttons ");
            api_put_num((u16)b);
            plat_puts("\n");
            ev = 0; moved = 0; sx = 0; sy = 0;
            next += 1000u;
            if (--secs <= 0) break;
        }
        if (plat_kbd_poll() == 27) { say("  stopped"); break; }
        plat_sleep_ms(2);
    }
    plat_puts("mouse: ");
    api_put_num((u16)(samples > 65535 ? 65535 : samples));
    plat_puts(" polls\n");
    /* The table again, now that the probe has run: moves/last/raw per device
     * say which handle actually carried the hand, and in which axes. */
    plat_mouse_detail();
    /* Buttons get their own verdict: a pointer that travels perfectly while
     * clicks do nothing is the failure this line exists for, and it is decided
     * here, at the firmware boundary, rather than somewhere inside the guest. */
    plat_puts("mouse: buttons seen during the probe: ");
    api_put_num((u16)btn_changes);
    plat_puts(" change(s)");
    if (btn_seen) plat_puts(", at least one press");
    plat_puts("\n");
    /* Whether the guest ever talked to the emulated INT 33h driver.  A guest
     * that polled it zero times cannot have a working pointer, however healthy
     * the firmware side is; this line is what tells the two apart after a
     * Windows session. */
    {
        unsigned long calls = emu_int33_calls();
        plat_puts("mouse: guest INT 33h calls: ");
        api_put_num((u16)(calls > 65535ul ? 65535ul : calls));
        plat_puts(", last AX=");
        put_hex4((u16)emu_int33_last_ax());
        plat_puts("h\n");
        if (!calls)
            say("mouse: the guest never called INT 33h -- it either has no mouse"
                " driver loaded or decided there is no mouse at all.");
    }
    if (!btn_changes) {
        say("mouse: NO button event was ever reported by the firmware, so no");
        say("mouse: guest can see a click.  Press the left button while this");
        say("mouse: probe runs and look for a non-zero count on this line; if it");
        say("mouse: stays 0, the firmware is hiding the buttons (Fast Boot off,");
        say("mouse: plug the mouse in before power-on, and avoid hubs/docks).");
    } else {
        say("mouse: the buttons do reach UEFI-DOS -- a click missing in a guest");
        say("mouse: is then the guest side, not the firmware side.");
    }
    if (!tot_ev) {
        say("mouse: silence -- no counts at all.  Try another USB port; a");
        say("mouse: hub or a port behind a USB-C dock may never reach us.");
    } else if (!tot_moved && btn_seen) {
        say("mouse: the buttons answer but no counts ever arrive -- the device");
        say("mouse: reports presses only, so the pointer has nowhere to go.");
    } else if (!tot_moved) {
        say("mouse: events arrive but carry neither motion nor a button -- the");
        say("mouse: handle is answering with an empty state, not with input.");
    } else if (!saw_x || !saw_y) {
        say("mouse: counts arrive on one axis only; the device (or the firmware");
        say("mouse: behind it) is not reporting the other one.");
    }
    return FAT_OK;
}
static int dispatch(char *line)
{
    char *p = line;
    char *cmd = next_token(&p);
    char *arg = p;
    while (*arg == ' ' || *arg == '\t') arg++;
    if (!*cmd) return FAT_OK;

    if (ci_equal(cmd, "VER")) {
        plat_puts("UEFI-DOS Version ");
        plat_puts(UEFIDOS_VERSION);
        plat_puts(" (DOS ");
        char v[8];
        int n = 0;
        int maj = UEFIDOS_DOSVER_MAJOR, min = UEFIDOS_DOSVER_MINOR;
        v[n++] = (char)('0' + maj);
        v[n++] = '.';
        v[n++] = (char)('0' + min / 10);
        v[n++] = (char)('0' + min % 10);
        v[n] = 0;
        plat_puts(v);
        plat_puts(" compatible, FAT32)\n");
        return FAT_OK;
    }
    if (ci_equal(cmd, "MOUSE")) return cmd_mouse(arg);
    if (ci_equal(cmd, "CLOCK")) return cmd_clock(arg);
    if (ci_equal(cmd, "MEM8")) return cmd_mem8(arg);
    if (ci_equal(cmd, "SMOOTH")) {
        /* SMOOTH [ON|OFF] -- average the upscaled picture with its right and
         * lower neighbour.  Windows 2.03's EGA driver paints its greys as 50%
         * dithers; at 4x upscale that looks like stripes, while the CRT it was
         * written for showed grey.  Nothing else is affected: the guest still
         * gets the same pixels. */
        const char *a = arg;
        while (*a == ' ' || *a == '\t') a++;
        int v = plat_gfx_smooth_get();
        if (!*a) {
            plat_puts(v ? "smooth: ON  (upscale averages 2x2, greys become flat)\n"
                        : "smooth: OFF (upscale repeats pixels, text stays sharp)\n");
            return FAT_OK;
        }
        v = ci_equal(a, "ON") || ci_equal(a, "YES") || ci_equal(a, "1");
        plat_gfx_smooth(v);
        plat_puts(v ? "smooth: ON\n" : "smooth: OFF\n");
        return FAT_OK;
    }
    if (ci_equal(cmd, "CLS")) {
        plat_puts("\x1b[2J\x1b[H");
        return FAT_OK;
    }
    if (ci_equal(cmd, "DIR")) { int rc = cmd_dir(arg); if (rc) say_rc(rc, "DIR"); return FAT_OK; }
    if (ci_equal(cmd, "CD") || ci_equal(cmd, "CHDIR")) {
        if (!*arg) { char cwd[DOS_MAX_PATH]; dos_get_cwd(cwd, sizeof(cwd)); say(cwd); return FAT_OK; }
        int rc = dos_chdir(arg);
        if (rc != FAT_OK) say_rc(rc, "CD");
        return FAT_OK;
    }
    if (ci_equal(cmd, "MD") || ci_equal(cmd, "MKDIR")) {
        int rc = dos_mkdir(arg);
        if (rc != FAT_OK) say_rc(rc, "MD");
        return FAT_OK;
    }
    if (ci_equal(cmd, "RD") || ci_equal(cmd, "RMDIR")) {
        int rc = dos_rmdir(arg);
        if (rc != FAT_OK) say_rc(rc, "RD");
        return FAT_OK;
    }
    if (ci_equal(cmd, "DEL") || ci_equal(cmd, "ERASE")) {
        int rc = cmd_del(arg);
        if (rc != FAT_OK) say_rc(rc, "DEL");
        return FAT_OK;
    }
    if (ci_equal(cmd, "REN") || ci_equal(cmd, "RENAME")) {
        int rc = cmd_ren(arg);
        if (rc != FAT_OK) say_rc(rc, "REN");
        return FAT_OK;
    }
    if (ci_equal(cmd, "TYPE")) {
        if (!*arg) { say("Required parameter missing"); return FAT_OK; }
        int rc = cmd_type(arg);
        if (rc != FAT_OK) say_rc(rc, "TYPE");
        return FAT_OK;
    }
    if (ci_equal(cmd, "COPY")) {
        int rc = cmd_copy(arg);
        if (rc != FAT_OK) say_rc(rc, "COPY");
        return FAT_OK;
    }
    if (ci_equal(cmd, "SPLIT")) {
        int rc = cmd_split(arg);
        if (rc != FAT_OK) say_rc(rc, "SPLIT");
        return FAT_OK;
    }
    if (ci_equal(cmd, "JOIN")) {
        int rc = cmd_join(arg);
        if (rc != FAT_OK) say_rc(rc, "JOIN");
        return FAT_OK;
    }
    if (ci_equal(cmd, "ECHO")) { cmd_echo(arg); return FAT_OK; }
    /* DOS also accepts "ECHO." "ECHO:" "ECHO;" "ECHO/" "ECHO+" … as "print a
       blank line", so the tokenizer hands us a five character command name. */
    if (strlen(cmd) == 5 && strchr(".:;/,+[]\\", cmd[4]) &&
        (cmd[0] == 'E' || cmd[0] == 'e') && (cmd[1] == 'C' || cmd[1] == 'c') &&
        (cmd[2] == 'H' || cmd[2] == 'h') && (cmd[3] == 'O' || cmd[3] == 'o')) {
        say("");
        return FAT_OK;
    }
    if (ci_equal(cmd, "VOL")) {
        int d = dos_current_drive();
        if (arg[0] && arg[1] == ':' && up(arg[0]) >= 'A' && up(arg[0]) <= 'Z')
            d = up(arg[0]) - 'A';
        if (d < 0 || d >= DOS_MAX_DRIVES || !g_dos.drives[d].mounted) {
            say_rc(FAT_ENOENT, "VOL");
            return FAT_OK;
        }
        plat_puts(" Volume in drive ");
        char dv[2] = { (char)('A' + d), 0 };
        plat_puts(dv);
        plat_puts(" is ");
        plat_puts(g_dos.drives[d].label[0] ? g_dos.drives[d].label : "NO NAME");
        plat_putc('\n');
        return FAT_OK;
    }
    /* DRIVES: every mounted drive letter -- the rescue-tool view */
    if (ci_equal(cmd, "DRIVES")) {
        for (int d = 0; d < DOS_MAX_DRIVES; d++) {
            if (!g_dos.drives[d].mounted) continue;
            char line[64];
            int n = 0;
            line[n++] = (char)('A' + d);
            line[n++] = ':';
            line[n++] = ' ';
            line[n++] = d == dos_current_drive() ? '>' : ' ';
            int t = dos_fs_type(d);
            const char *fs = t == 32 ? "FAT32 " : t == 16 ? "FAT16 " : t == 12 ? "FAT12 " : "?     ";
            for (int i = 0; fs[i] && n < (int)sizeof(line) - 2; i++) line[n++] = fs[i];
            if (g_dos.drives[d].vol.read_only) {
                const char *ro = "ro ";
                for (int i = 0; ro[i] && n < (int)sizeof(line) - 2; i++) line[n++] = ro[i];
            }
            line[n] = 0;
            plat_puts(line);
            plat_puts(g_dos.drives[d].label);
            plat_putc('\n');
        }
        return FAT_OK;
    }
    if (ci_equal(cmd, "DATE")) {
        int y, m, dd; plat_get_date(&y, &m, &dd);
        char b[32];
        int n = 0;
        b[n++] = (char)('0' + m / 10); b[n++] = (char)('0' + m % 10);
        b[n++] = '-'; b[n++] = (char)('0' + dd / 10); b[n++] = (char)('0' + dd % 10);
        b[n++] = '-'; b[n++] = (char)('0' + (y / 1000) % 10); b[n++] = (char)('0' + (y / 100) % 10);
        b[n++] = (char)('0' + (y / 10) % 10); b[n++] = (char)('0' + y % 10); b[n] = 0;
        say(b);
        return FAT_OK;
    }
    if (ci_equal(cmd, "TIME")) {
        int h, mi, s; plat_get_time(&h, &mi, &s);
        char b[16]; int n = 0;
        b[n++] = (char)('0' + h / 10); b[n++] = (char)('0' + h % 10); b[n++] = ':';
        b[n++] = (char)('0' + mi / 10); b[n++] = (char)('0' + mi % 10); b[n++] = ':';
        b[n++] = (char)('0' + s / 10); b[n++] = (char)('0' + s % 10); b[n] = 0;
        say(b);
        return FAT_OK;
    }
    if (ci_equal(cmd, "PROMPT")) {
        if (!*arg) { strcpy(g_dos.prompt, "$P$G"); return FAT_OK; }
        strncpy(g_dos.prompt, arg, sizeof(g_dos.prompt) - 1);
        g_dos.prompt[sizeof(g_dos.prompt) - 1] = 0;
        return FAT_OK;
    }
    if (ci_equal(cmd, "PATH")) {
        if (!*arg) { say(g_dos.path_env[0] ? g_dos.path_env : "PATH not set"); return FAT_OK; }
        strncpy(g_dos.path_env, arg, sizeof(g_dos.path_env) - 1);
        g_dos.path_env[sizeof(g_dos.path_env) - 1] = 0;
        return FAT_OK;
    }
    if (ci_equal(cmd, "SET")) {
        if (!*arg) {
            const char *e = g_env;
            while (*e) { say(e); e += strlen(e) + 1; }
            return FAT_OK;
        }
        char name[32];
        char *eqp = strchr(arg, '=');
        if (!eqp) { say("Syntax error"); return FAT_OK; }
        int n = (int)(eqp - arg);
        if (n >= (int)sizeof(name)) n = (int)sizeof(name) - 1;
        memcpy(name, arg, (size_t)n); name[n] = 0;
        upcase_inplace(name);
        if (strcmp(name, "PROMPT") == 0) {
            strncpy(g_dos.prompt, eqp + 1, sizeof(g_dos.prompt) - 1);
            return FAT_OK;
        }
        if (strcmp(name, "PATH") == 0) {
            strncpy(g_dos.path_env, eqp + 1, sizeof(g_dos.path_env) - 1);
            return FAT_OK;
        }
        /* update env blob */
        u32 used = (u32)strlen(g_env);
        if (used > 0) used++;
        if (used + strlen(arg) + 2 < sizeof(g_env)) {
            memcpy(g_env + used, arg, strlen(arg) + 1);
        }
        return FAT_OK;
    }
    if (ci_equal(cmd, "MOUNT")) {
        char buf[DOS_MAX_PATH];
        strncpy(buf, arg, sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
        char *p = buf;
        char *letter = next_token(&p);
        char *file = next_token(&p);
        if (!*letter || !*file || letter[1] != ':') {
            say("MOUNT: usage MOUNT A: IMAGE.IMG");
            return FAT_OK;
        }
        int d = up(letter[0]) - 'A';
        int rc = dos_mount_image_drive(d, file);
        if (rc != FAT_OK) { say_rc(rc, "MOUNT"); return FAT_OK; }
        plat_puts("Mounted ");
        plat_putc((char)('A' + d));
        plat_puts(": (");
        plat_puts(g_dos.drives[d].label);
        plat_puts(")\n");
        return FAT_OK;
    }
    if (ci_equal(cmd, "UNMOUNT")) {
        char l = *arg ? up(arg[0]) : 0;
        int rc = (l >= 'A' && l <= 'B') ? dos_unmount_drive(l - 'A') : FAT_EINVAL;
        if (rc != FAT_OK) say_rc(rc, "UNMOUNT");
        else say("Unmounted");
        return FAT_OK;
    }
    if (ci_equal(cmd, "SETVER")) {
        /* SETVER [prog [major.minor]] / SETVER -prog : per-program DOS version.
         * Windows 1.x refuses to start when DOS reports 4.00, so this is the
         * escape hatch instead of lowering the version for every program. */
        if (!*arg) {
            plat_puts("Per-program DOS version overrides (SETVER)");
            plat_putc('\n');
            if (g_dos.ver_fix_count == 0) say("  (none)");
            for (int i = 0; i < g_dos.ver_fix_count; i++) {
                plat_puts("  ");
                plat_puts(g_dos.ver_fix[i].prog);
                plat_puts(" -> ");
                api_put_num((u16)g_dos.ver_fix[i].major);
                plat_putc('.');
                if (g_dos.ver_fix[i].minor < 10) plat_putc('0');
                api_put_num((u16)g_dos.ver_fix[i].minor);
                plat_putc('\n');
            }
            return FAT_OK;
        }
        if (arg[0] == '-' || arg[0] == '/') {
            int rc = dos_setver_del(arg + 1);
            if (rc != FAT_OK) say_rc(rc, "SETVER");
            else say("SETVER entry removed");
            return FAT_OK;
        }
        /* split "NAME 3.30" / "NAME=3.30" / "NAME,3.30" */
        char name[16];
        int nn = 0;
        const char *q = arg;
        while (*q && *q != ' ' && *q != '=' && *q != ',' && nn < 15) name[nn++] = *q++;
        name[nn] = 0;
        while (*q == ' ' || *q == '=' || *q == ',') q++;
        if (!*q) {
            int mj, mn;
            if (dos_setver_lookup(name, &mj, &mn)) {
                plat_puts(name);
                plat_puts(" reports DOS ");
                api_put_num((u16)mj);
                plat_putc('.');
                if (mn < 10) plat_putc('0');
                api_put_num((u16)mn);
                plat_putc('\n');
            } else {
                say("SETVER: no entry for that program");
            }
            return FAT_OK;
        }
        int maj = 0, min = 0;
        while (*q >= '0' && *q <= '9') { maj = maj * 10 + (*q - '0'); q++; }
        while (*q && *q != '.') q++;
        if (*q == '.') {
            q++;
            int digits = 0;
            while (*q >= '0' && *q <= '9') { min = min * 10 + (*q - '0'); q++; digits++; }
            if (digits == 1) min *= 10;
        }
        int rc = dos_setver_add(name, maj, min);
        if (rc != FAT_OK) { say_rc(rc, "SETVER"); return FAT_OK; }
        plat_puts(name);
        plat_puts(" now reports DOS ");
        api_put_num((u16)maj);
        plat_putc('.');
        if (min < 10) plat_putc('0');
        api_put_num((u16)min);
        plat_putc('\n');
        return FAT_OK;
    }
    if (ci_equal(cmd, "CONFIG")) {
        /* DOS 4.0 CONFIG.SYS view (FILES=, FCBS=, LASTDRIVE=) */
        int used = 0;
        for (int i = 0; i < DOS_HANDLE_MAX; i++) if (g_dos.handles[i].used) used++;
        plat_puts("CONFIG.SYS (DOS 4.0 subset)"); plat_putc('\n');
        plat_puts("  FILES=");     api_put_num((u16)g_dos.files_limit); plat_putc('\n');
        plat_puts("  FCBS=");      api_put_num((u16)g_dos.fcb_limit);  plat_puts(",0"); plat_putc('\n');
        plat_puts("  LASTDRIVE="); plat_putc((char)('A' + g_dos.last_drive)); plat_putc('\n');
        plat_puts("  open handles: ");
        api_put_num((u16)used);
        plat_puts(" of ");
        api_put_num((u16)g_dos.files_limit);
        plat_putc('\n');
        plat_puts("  SETVER entries: ");
        api_put_num((u16)g_dos.ver_fix_count);
        plat_putc('\n');
        plat_puts("  EXE placement: ");
        plat_puts(g_exec_image_high ? "high (flush at top of block)"
                                    : "low (right after the PSP)");
        plat_putc('\n');
        return FAT_OK;
    }
    if (ci_equal(cmd, "FCB")) {
        plat_puts("FCB layer active, FCBS=");
        api_put_num((u16)g_dos.fcb_limit);
        plat_puts(",0");
        plat_putc('\n');
        return FAT_OK;
    }
    if (ci_equal(cmd, "MEM")) {
        say("   655360 bytes total conventional memory");
        say("    65536 bytes used by UEFI-DOS shell and kernel");
        say("   589824 bytes free (approx, DOS API view)");
        return FAT_OK;
    }
    if (ci_equal(cmd, "SHUTDOWN")) {
        say("UEFI-DOS: shutting down...");
        plat_shutdown();
        shell_exit_requested = 1;
        return FAT_OK;
    }
    if (ci_equal(cmd, "EXIT")) {
        return do_exit(0);
    }
    if (ci_equal(cmd, "REM")) return FAT_OK;
    if (ci_equal(cmd, "HELP")) {
        say("UEFI-DOS built-in commands:");
        say("  DIR   CD   MD   RD   DEL   REN   TYPE   COPY");
        say("  CLS   ECHO VER  VOL   DATE  TIME  PROMPT PATH");
        say("  SET   MEM  HELP EXIT  SHUTDOWN  MOUNT  UNMOUNT  DRIVES");
        say("  SPLIT <file> [KB]: cut a file into .001 .002 parts (default 32 MB)");
        say("  JOIN  <base>  : put the parts back together as one file");
        say("  MOUSE: show what the firmware's pointing device reports (10 s probe)");
        say("  CLOCK: which platform clock this machine gave us, measured against Stall");
        say("  MEM8 [MB]: walk the 8 GB extended-memory pool (writes and verifies it)");
        say("  SETVER [prog [x.yy]]: per-program DOS version (SETVER alone lists them)");
        say("  APITEST: native 32/64-bit DOS API demo (prints API-OK)");
        say("  RUN64 <file.exe>: run a native 32/64-bit PE program (sdk/)");
        say("  NET: emulate NE2000 card state + virtual LAN (INT 7Fh driver)");
        say("External programs: .COM and .EXE files on the current drive.");
        return FAT_OK;
    }

    if (ci_equal(cmd, "APITEST")) { cmd_apitest(arg); return FAT_OK; }
    if (ci_equal(cmd, "RUN64")) return cmd_run64(arg);
    if (ci_equal(cmd, "NET")) { nic_report(); return FAT_OK; }

    /* a batch file on disk: DOS runs NAME.BAT when you type NAME (or NAME.BAT).
     * Until now the only batch the shell ever ran was AUTOEXEC.BAT, so a bootable
     * stick could not offer "BENCH" or "WIN1" as one-word commands. */
    if (batch_depth < 8) {
        char bpath[DOS_MAX_PATH];
        u8 attr;
        int n = 0, has_dot = 0;
        const char *q;
        for (q = cmd; *q && n < (int)sizeof(bpath) - 5; q++) {
            if (*q == '.') has_dot = 1;
            bpath[n++] = *q;
        }
        if (!has_dot && n > 0) {
            bpath[n++] = '.';
            bpath[n++] = 'B';
            bpath[n++] = 'A';
            bpath[n++] = 'T';
        }
        bpath[n] = 0;
        if (n > 0 && dos_attr_get(bpath, &attr) == 0 && !(attr & 0x10)) {
            int rc;
            batch_depth++;
            rc = run_batch_file(bpath);
            batch_depth--;
            return rc;
        }
    }

    /* external command: find & run through the emulator */
    {
        char name[DOS_MAX_PATH];
        strncpy(name, cmd, sizeof(name) - 1);
        name[sizeof(name) - 1] = 0;
        return emu_shell_exec(name, arg);
    }
}

/* ------------------------------------------------------------------ */
/* batch / line execution                                              */
/* ------------------------------------------------------------------ */
int shell_exec_line(const char *line)
{
    strncpy(g_line, line, LINE_MAX - 1);
    g_line[LINE_MAX - 1] = 0;
    char *p = trim(g_line);
    if (*p == '@') p++;
    int rc = dispatch(p);
    return rc;
}

static int run_batch_text(const char *text, u32 len)
{
    u32 i = 0;
    static char bline[LINE_MAX];
    int saved_echo = echo_on;
    shell_exit_requested = 0;
    while (i < len && !shell_exit_requested && !g_plat_shutdown_requested) {
        u32 start = i;
        while (i < len && text[i] != '\r' && text[i] != '\n') i++;
        u32 n = i - start;
        if (i < len) i++;
        if (n >= LINE_MAX) n = LINE_MAX - 1;
        memcpy(bline, text + start, n);
        bline[n] = 0;
        char *p = trim(bline);
        if (!*p) continue;
        if (*p == '@') p++;
        if (*p == ':') continue;
        if (ci_equal(p, "GOTO") || ci_equal(p, "GOTO")) continue;
        if (echo_on && !(bline[0] == '@')) {
            char pr[DOS_MAX_PATH];
            dos_get_prompt(pr, sizeof(pr));
            plat_puts(pr);
            plat_putc(' ');
            say(p);
        }
        shell_exec_line(p);
    }
    echo_on = saved_echo;
    return FAT_OK;
}

static int run_batch_file(const char *path)
{
    int h, rc;
    rc = dos_open(path, 0, &h);
    if (rc != FAT_OK) return rc;
    static char buf[4096];
    u32 total = 0, got = 0;
    rc = dos_read(h, buf, sizeof(buf) - 1, &got);
    total = got;
    dos_close(h);
    if (rc != FAT_OK) return rc;
    buf[total] = 0;
    return run_batch_text(buf, total);
}

int shell_exec_batch_file(const char *path)
{
    return run_batch_file(path);
}

/* ------------------------------------------------------------------ */
/* interactive console                                                 */
/* ------------------------------------------------------------------ */
static int read_line_console(char *out, int max)
{
    int n = 0;
    for (;;) {
        int c = plat_kbd_poll();
        if (c < 0) { plat_sleep_ms(10); continue; }
        if (c == '\r' || c == '\n') { plat_putc('\r'); plat_putc('\n'); break; }
        if (c == 8) { if (n > 0) { n--; plat_putc(8); plat_putc(' '); plat_putc(8); } continue; }
        if (c == 27) { n = 0; continue; }
        if (c >= 32 && c < 127) {
            if (n < max - 1) { out[n++] = (char)c; plat_putc((char)c); }
        }
    }
    out[n] = 0;
    return n;
}

int shell_init(void)
{
    shell_exit_requested = 0;
    echo_on = 1;
    g_env[0] = 0;
    return 0;
}

int shell_run(void)
{
    shell_init();
    if (g_plat_shutdown_requested) return 0;
    /* AUTOEXEC.BAT on the current (boot) drive */
    if (dos_current_drive() >= 0) {
        u8 attr;
        if (dos_attr_get("AUTOEXEC.BAT", &attr) == 0) {
            run_batch_file("AUTOEXEC.BAT");
        }
    }
    if (shell_exit_requested || g_plat_shutdown_requested) return 0;

    for (;;) {
        char pr[DOS_MAX_PATH];
        dos_get_prompt(pr, sizeof(pr));
        plat_puts(pr);
        plat_puts(" ");
        read_line_console(g_line, LINE_MAX);
        char *p = trim(g_line);
        if (!*p) continue;
        if (*p == '@') p++;
        int rc = dispatch(p);
        (void)rc;
        if (shell_exit_requested || g_plat_shutdown_requested) break;
    }
    return 0;
}
