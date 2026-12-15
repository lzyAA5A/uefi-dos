/*
 * UEFI-DOS -- Windows host platform (test harness only).
 * Console via stdio, block device backed by an image file.
 */
#include <windows.h>
#include <conio.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "uefidos.h"
#include "plat.h"

int g_plat_shutdown_requested = 0;

static HANDLE g_img = INVALID_HANDLE_VALUE;
static int g_last_scan = 0;

void plat_banner(const char *s) { UFD_UNUSED(s); }

u64 plat_timer_units_per_ms(void) { return 1000u; }

int plat_abi_selftest(u32 *year_out)
{
    if (year_out) *year_out = 2026;
    return 0;
}

int plat_init(void *sys_table, void *image_handle)
{
    UFD_UNUSED(sys_table);
    UFD_UNUSED(image_handle);
    return 0;
}

void plat_putc(char c) { fputc((unsigned char)c, stdout); }
void plat_puts(const char *s) { fputs(s, stdout); }
void plat_putmem(const char *buf, u32 len) { fwrite(buf, 1, len, stdout); }

/* render the emulated 80x25 text screen (attributes ignored on the host) */
/* Only rows whose characters changed are printed: a program that repaints one
 * line per keypress used to dump the whole 25-row screen every time, which
 * buried the harness output under repeated full screens. */
static u8 g_vid_shadow[25 * 80];

void plat_video_show(const u8 *vram)
{
    for (int y = 0; y < 25; y++) {
        char line[81];
        int last = 0, changed = 0;
        for (int x = 0; x < 80; x++) {
            u8 c = vram[(y * 80 + x) * 2];
            if (g_vid_shadow[y * 80 + x] != c) { changed = 1; g_vid_shadow[y * 80 + x] = c; }
            if (c < 32 || c > 126) c = ' ';
            line[x] = (char)c;
            if (c != ' ') last = x + 1;
        }
        if (!changed) continue;
        line[last] = 0;
        fputs(line, stdout);
        fputc('\n', stdout);
    }
    fflush(stdout);
}

/* ---- scripted key injection (automated compatibility tests) ---------- *
 * UEFIDOS_KBD        comma separated keys, e.g. "DOWN,DOWN,ENTER,ESC"
 *                    single characters, or names: ENTER ESC SPACE TAB
 *                    BACKSPACE UP DOWN LEFT RIGHT
 * UEFIDOS_KBD_MAX_MS after this many ms without scripted keys left, poll
 *                    returns ESC forever so "wait for key" loops finish.
 */
static int  g_kb_keys[64];
static int  g_kb_n = 0;
static int  g_kb_idx = 0;
static unsigned long long g_kb_polls = 0;
static unsigned long long g_kb_next_poll = 0;
static unsigned long long g_kb_max_polls = 100000;
static int  g_kb_inited = 0;
static int  g_kb_guard[8] = { 27 }; /* keys cycled once the script runs out */
static int  g_kb_guard_n = 1;
static int  g_kb_guard_i = 0;

static int key_token(const char *t)
{
    if (!t[0]) return -1;
    if (!t[1]) return (unsigned char)t[0];
    if (!_stricmp(t, "ENTER")) return 13;
    if (!_stricmp(t, "ESC")) return 27;
    if (!_stricmp(t, "SPACE")) return 32;
    if (!_stricmp(t, "TAB")) return 9;
    if (!_stricmp(t, "BACKSPACE")) return 8;
    if (!_stricmp(t, "UP")) return 0x100 | 0x48;
    if (!_stricmp(t, "DOWN")) return 0x100 | 0x50;
    if (!_stricmp(t, "LEFT")) return 0x100 | 0x4B;
    if (!_stricmp(t, "RIGHT")) return 0x100 | 0x4D;
    if (!_stricmp(t, "HOME")) return 0x100 | 0x47;
    if (!_stricmp(t, "END")) return 0x100 | 0x4F;
    if (!_stricmp(t, "PGUP")) return 0x100 | 0x49;
    if (!_stricmp(t, "PGDN")) return 0x100 | 0x51;
    if (!_stricmp(t, "DEL")) return 0x100 | 0x53;
    if (!_stricmp(t, "INS")) return 0x100 | 0x52;
    if (!_stricmp(t, "F1")) return 0x100 | 0x3B;
    if (!_stricmp(t, "F2")) return 0x100 | 0x3C;
    if (!_stricmp(t, "F3")) return 0x100 | 0x3D;
    if (!_stricmp(t, "F4")) return 0x100 | 0x3E;
    if (!_stricmp(t, "F5")) return 0x100 | 0x3F;
    if (!_stricmp(t, "F6")) return 0x100 | 0x40;
    if (!_stricmp(t, "F7")) return 0x100 | 0x41;
    if (!_stricmp(t, "F8")) return 0x100 | 0x42;
    if (!_stricmp(t, "F9")) return 0x100 | 0x43;
    if (!_stricmp(t, "F10")) return 0x100 | 0x44;
    /* CTRLA .. CTRLZ: control characters, e.g. CTRLX leaves the editor */
    if (!strnicmp(t, "CTRL", 4) && t[4] >= 'A' && t[4] <= 'Z' && !t[5])
        return t[4] - 'A' + 1;
    if (!_stricmp(t, "CTRLSPACE")) return 0;
    return (unsigned char)t[0];
}

/* wall-clock gate for the scripted key stream.  A program blocked in an
 * INT 16h wait only polls a handful of times (2 ms apart), so a pure
 * poll-count gate would never hand it a key; games that spin poll thousands
 * of times per millisecond, where the poll gate keeps the timing predictable. */
static unsigned long long g_kb_next_ms = 0;
static int kb_wall_ready(void)
{
    unsigned long long now = GetTickCount64();
    if (!g_kb_next_ms) g_kb_next_ms = now + 400;
    return now >= g_kb_next_ms;
}

static void kb_script_init(void)
{
    const char *s, *m;
    if (g_kb_inited) return;
    g_kb_inited = 1;
    s = getenv("UEFIDOS_KBD");
    if (s && *s) {
        char buf[512];
        char *p;
        strncpy(buf, s, sizeof buf - 1);
        buf[sizeof buf - 1] = 0;
        p = buf;
        while (p && *p && g_kb_n < 64) {
            char *comma = strchr(p, ',');
            int k;
            if (comma) *comma = 0;
            k = key_token(p);
            if (k >= 0) g_kb_keys[g_kb_n++] = k;
            p = comma ? comma + 1 : 0;
        }
    }
    m = getenv("UEFIDOS_KBD_MAX_POLLS");
    if (m) g_kb_max_polls = strtoull(m, 0, 10);
    /* UEFIDOS_KBD_GUARD: the key handed out when the script is exhausted.
     * Menu-driven installers treat ESC as "abort", so tests that only want to
     * walk the default path set it to ENTER. */
    {
        /* UEFIDOS_KBD_GUARD may be a comma-separated list; the entries are
         * cycled, one key per 250 ms, once the script is exhausted.  Windows
         * 2.x SETUP ends on a screen answered with "C" while every earlier
         * screen wants ENTER, so the test needs both without knowing when. */
        const char *g = getenv("UEFIDOS_KBD_GUARD");
        g_kb_guard[0] = 27;
        g_kb_guard_n = 1;
        g_kb_guard_i = 0;
        if (g && *g) {
            char buf[128];
            char *p;
            strncpy(buf, g, sizeof buf - 1);
            buf[sizeof buf - 1] = 0;
            g_kb_guard_n = 0;
            p = buf;
            while (p && *p && g_kb_guard_n < 8) {
                char *comma = strchr(p, ',');
                int k;
                if (comma) *comma = 0;
                k = key_token(p);
                if (k >= 0) g_kb_guard[g_kb_guard_n++] = k;
                p = comma ? comma + 1 : 0;
            }
            if (g_kb_guard_n == 0) { g_kb_guard[0] = 27; g_kb_guard_n = 1; }
        }
    }
    g_kb_next_poll = 5000;      /* let the program draw its first frame */
    g_kb_next_ms = GetTickCount64() + 400;
}

/* ------------------------------------------------------------------ */
/* pointing device                                                     */
/* ------------------------------------------------------------------ */
/* UEFIDOS_MOUSE: scripted events "dx,dy,buttons; dx,dy,buttons; ..." so the
 * mouse path is testable without a physical device.  Without it the real
 * Windows cursor and buttons are used (relative to the previous sample). */
static char g_mouse_script[4096];
static int  g_mouse_loaded;
static POINT g_mouse_last;
static int  g_mouse_have_last;
static u64  g_mouse_next_ms;

int plat_mouse_present(void)
{
    if (!g_mouse_loaded) {
        const char *m = getenv("UEFIDOS_MOUSE");
        g_mouse_loaded = 1;
        if (m) {
            strncpy(g_mouse_script, m, sizeof(g_mouse_script) - 1);
            g_mouse_script[sizeof(g_mouse_script) - 1] = 0;
        }
    }
    return 1;
}

static int mouse_script_next(int *dx, int *dy, int *btn)
{
    char *s = g_mouse_script;
    while (*s == ' ' || *s == ';') s++;
    if (!*s) return 0;
    int v[3] = { 0, 0, 0 };
    for (int i = 0; i < 3; i++) {
        int sign = 1;
        while (*s == ' ') s++;
        if (*s == '-') { sign = -1; s++; }
        int n = 0;
        while (*s >= '0' && *s <= '9') { n = n * 10 + (*s - '0'); s++; }
        v[i] = sign * n;
        while (*s == ' ') s++;
        if (*s == ',') s++;
        else break;
    }
    while (*s && *s != ';') s++;
    if (*s == ';') s++;
    memmove(g_mouse_script, s, strlen(s) + 1);
    *dx = v[0];
    *dy = v[1];
    *btn = v[2];
    return 1;
}

/* The host harness always has a pointer (the real one, or UEFIDOS_MOUSE), so
 * the report line just says which flavour is being driven. */
void plat_mouse_report(void)
{
    if (!g_mouse_loaded) plat_mouse_present();
    plat_puts("mouse: host harness (");
    plat_puts(g_mouse_script[0] ? "UEFIDOS_MOUSE script" : "Windows cursor");
    plat_puts(")\n");
}

/* The harness has exactly one pointer, so the per-device table is one line. */
void plat_mouse_detail(void)
{
    if (!g_mouse_loaded) plat_mouse_present();
    plat_puts("mouse: host harness (one device: ");
    plat_puts(g_mouse_script[0] ? "UEFIDOS_MOUSE script" : "Windows cursor");
    plat_puts(")\n");
}

int plat_mouse_poll(int *dx, int *dy, int *buttons)
{
    if (!dx || !dy || !buttons) return 0;
    if (!g_mouse_loaded) plat_mouse_present();
    /* UEFIDOS_MOUSE_AUTO=<ms>: instead of a finite script, wiggle the mouse for
     * ever at that interval and press/release the left button every 40 events.
     * A soak test needs thousands of packets, which does not fit a script. */
    {
        static int auto_ms = -2;
        static unsigned long auto_n;
        if (auto_ms == -2) {
            const char *a = getenv("UEFIDOS_MOUSE_AUTO");
            auto_ms = a ? atoi(a) : -1;
            if (auto_ms == 0) auto_ms = 30;
        }
        if (auto_ms > 0) {
            u64 now = plat_ticks_ms();
            static u64 next_ms;
            if (now < next_ms) return 0;
            next_ms = now + (u64)auto_ms;
            auto_n++;
            *dx = (auto_n & 1) ? 9 : -9;
            *dy = (auto_n & 2) ? 5 : -5;
            *buttons = ((auto_n % 40) == 38) ? 1 : 0;
            return 1;
        }
    }
    if (g_mouse_script[0]) {
        u64 now = plat_ticks_ms();
        /* UEFIDOS_MOUSE_WAIT=<ms>: hold the script back so that the events land
         * after a slowly starting guest (Windows takes minutes) has armed its
         * mouse interrupt, instead of being swallowed by the splash screen. */
        static int wait_loaded = 0;
        if (!wait_loaded) {
            const char *w = getenv("UEFIDOS_MOUSE_WAIT");
            wait_loaded = 1;
            if (w) g_mouse_next_ms = now + (u64)atol(w);
        }
        if (now < g_mouse_next_ms) return 0;
        int ok = mouse_script_next(dx, dy, buttons);
        if (!ok) return 0;
        /* One scripted event per interval.  120 ms mimics a human; a soak test
         * that needs thousands of packets shortens it with
         * UEFIDOS_MOUSE_MS=<ms>. */
        {
            static int interval = -1;
            if (interval < 0) {
                const char *ms = getenv("UEFIDOS_MOUSE_MS");
                interval = ms ? atoi(ms) : 120;
                if (interval < 1) interval = 1;
            }
            g_mouse_next_ms = now + (u64)interval;
        }
        return 1;
    }
    /* real pointer: GetCursorPos works for the whole desktop */
    POINT p;
    if (!GetCursorPos(&p)) return 0;
    int ddx = 0, ddy = 0;
    if (g_mouse_have_last) {
        ddx = (int)(p.x - g_mouse_last.x);
        ddy = (int)(p.y - g_mouse_last.y);
    }
    g_mouse_last = p;
    g_mouse_have_last = 1;
    if (ddx == 0 && ddy == 0 && GetAsyncKeyState(VK_LBUTTON) == 0 &&
        GetAsyncKeyState(VK_RBUTTON) == 0 &&
        GetAsyncKeyState(VK_MBUTTON) == 0)
        return 0;
    *dx = ddx;
    *dy = ddy;
    *buttons = ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) ? 1 : 0) |
               ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) ? 2 : 0) |
               ((GetAsyncKeyState(VK_MBUTTON) & 0x8000) ? 4 : 0);
    return 1;
}

int plat_kbd_poll(void)
{
    kb_script_init();
    g_kb_polls++;
    /* Scripted keys are injected by poll count -- independent of wall clock and
     * of the instruction budget, so a spinning "any key?" loop still sees them.
     * The wall-clock gate is the fallback for programs that block on a key. */
    if (g_kb_idx < g_kb_n && (g_kb_polls >= g_kb_next_poll || kb_wall_ready())) {
        int k = g_kb_keys[g_kb_idx++];
        g_kb_next_poll = g_kb_polls + 20000;
        g_kb_next_ms = GetTickCount64() + 250;
        return k;
    }
    if (g_kb_idx >= g_kb_n && g_kb_polls > g_kb_max_polls && kb_wall_ready()) {
        int k = g_kb_guard[g_kb_guard_i % g_kb_guard_n];
        g_kb_guard_i++;
        g_kb_next_ms = GetTickCount64() + 250;
        return k;
    }
    if (_kbhit()) {
        int c = _getch();
        if (c == 0 || c == 0xE0) {
            /* extended key: the second byte is the PC scan code (arrows, F-keys) */
            g_last_scan = _getch();
            return 0x100 | (g_last_scan & 0xFF);
        }
        return c;
    }
    return -1;
}
int plat_kbd_scan(void) { return g_last_scan; }

void plat_shutdown(void) { g_plat_shutdown_requested = 1; }

/* Millisecond clock for the pacing loop and guest timing.  GetTickCount64 is
 * quantised to the 15.6 ms scheduler tick, which is too coarse for timer_pace()
 * (it re-measures the emulator's speed over a 125 ms window): the estimate came
 * out 30% off, so guest time ran fast enough to matter for double-click timing.
 * The performance counter is sub-microsecond. */
u64 plat_ticks_ms(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    if (!freq.QuadPart) return GetTickCount64();
    return (u64)((now.QuadPart * 1000ull) / freq.QuadPart);
}
void plat_sleep_ms(u32 ms) { Sleep(ms); }
void plat_pump_events(void) { }   /* the host has no firmware event queue */
int  plat_clock_source(void) { return 1; }          /* QueryPerformanceCounter */
u64  plat_clock_units_per_ms(void) { return 0; }    /* not a TSC count */

void plat_get_date(int *y, int *m, int *d)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    *y = st.wYear; *m = st.wMonth; *d = st.wDay;
}
void plat_get_time_ms(int *h, int *mi, int *s, int *ms)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    *h = st.wHour; *mi = st.wMinute; *s = st.wSecond;
    if (ms) *ms = (int)st.wMilliseconds;
}

void plat_get_time(int *h, int *mi, int *s)
{
    int ms;
    plat_get_time_ms(h, mi, s, &ms);
}

void *plat_alloc(u32 size) { return malloc(size); }
void plat_free(void *p) { free(p); }
void *plat_alloc_code(u32 size)
{
    return VirtualAlloc(NULL, size ? size : 4096, MEM_COMMIT | MEM_RESERVE,
                        PAGE_EXECUTE_READWRITE);
}
void plat_free_code(void *p, u32 size) { (void)size; if (p) VirtualFree(p, 0, MEM_RELEASE); }

/* ---- file-backed block device ---- */
static int hbd_read(blockdev *bd, u64 lba, void *buf, u32 count)
{
    HANDLE f = (HANDLE)bd->ctx;
    LARGE_INTEGER off;
    off.QuadPart = (LONGLONG)lba * bd->blk_size;
    if (f == INVALID_HANDLE_VALUE || f == NULL) return 1;
    if (!SetFilePointerEx(f, off, NULL, FILE_BEGIN)) return 1;
    DWORD want = count * bd->blk_size;
    DWORD got = 0;
    if (!ReadFile(f, buf, want, &got, NULL)) return 1;
    return got == want ? 0 : 1;
}

static int hbd_write(blockdev *bd, u64 lba, const void *buf, u32 count)
{
    HANDLE f = (HANDLE)bd->ctx;
    LARGE_INTEGER off;
    off.QuadPart = (LONGLONG)lba * bd->blk_size;
    if (bd->read_only || f == INVALID_HANDLE_VALUE || f == NULL) return 1;
    if (!SetFilePointerEx(f, off, NULL, FILE_BEGIN)) return 1;
    DWORD want = count * bd->blk_size;
    DWORD put = 0;
    if (!WriteFile(f, buf, want, &put, NULL)) return 1;
    return put == want ? 0 : 1;
}

int plat_open_image(const char *path)
{
    g_img = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL,
                        OPEN_EXISTING, 0, NULL);
    return g_img == INVALID_HANDLE_VALUE ? 1 : 0;
}

static int hbd_setup(blockdev *bd, HANDLE f)
{
    LARGE_INTEGER size;
    if (f == INVALID_HANDLE_VALUE || !GetFileSizeEx(f, &size)) return 1;
    bd->blk_size = 512;
    bd->nblocks = (u64)size.QuadPart / 512;
    bd->read_only = 0;
    bd->read = hbd_read;
    bd->write = hbd_write;
    bd->ctx = (void *)f;
    return 0;
}

int plat_boot_blockdev(blockdev *bd)
{
    if (g_img == INVALID_HANDLE_VALUE) return 1;
    return hbd_setup(bd, g_img);
}

/* Host stand-in for firmware device enumeration: the image passed on the
 * command line is device 0, and every image listed in UEFIDOS_EXTRA_DRIVES
 * (semicolon separated) becomes another drive.  That is how the multi-drive
 * mount path is exercised without QEMU. */
/* ---- graphics modes ------------------------------------------------ */
static int g_gfx_on = 0;
static int g_gfx_w = 0, g_gfx_h = 0;
static const char *g_gfx_dump = NULL;
static int g_gfx_frames = 0;

void plat_serial_puts(const char *s) { fputs(s, stdout); fflush(stdout); }
void plat_serial_hex(const char *tag, u64 v) { printf("%s%016llx\n", tag, (unsigned long long)v); }

int plat_video_gfx_begin(int w, int h)
{
    g_gfx_w = w;
    g_gfx_h = h;
    g_gfx_on = 1;
    if (!g_gfx_dump) g_gfx_dump = getenv("UEFIDOS_GFX_DUMP");
    printf("gfx: mode set %dx%dx8%s\n", w, h, g_gfx_dump ? " (frames go to UEFIDOS_GFX_DUMP)" : "");
    fflush(stdout);
    return 0;
}

/* UEFIDOS_SMOOTH=1 reproduces, on the host, what the UEFI platform layer does
 * with SMOOTH on: an 8x2 box average over the palette-expanded frame, so a
 * Windows 1.x/2.x dither cell (0x86, 0xAA/0x55, 0xE0 ...) becomes one flat
 * tone instead of a stripe pattern.  Without it the dumped frames show the raw
 * dither, which is what a 640x350 CRT averaged away and a modern panel does
 * not. */
static int host_smooth_env(void)
{
    static int on = -1;
    if (on < 0) on = getenv("UEFIDOS_SMOOTH") ? 1 : 0;
    return on;
}

/* The emulator declares where it just drew the mouse arrow; the host mirror
 * leaves that rectangle sharp exactly like the UEFI layer does, so a dumped
 * frame shows what the panel would show. */
static int h_keep_on, h_keep_x0, h_keep_y0, h_keep_x1, h_keep_y1;
void plat_gfx_keep_rect(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) { h_keep_on = 0; return; }
    h_keep_on = 1;
    h_keep_x0 = x < 0 ? 0 : x;
    h_keep_y0 = y < 0 ? 0 : y;
    h_keep_x1 = x + w;
    h_keep_y1 = y + h;
}

/* dump the 8bpp framebuffer as a P6 PPM (the tests convert it to PNG) */
static void gfx_write_ppm(const char *path, const u8 *fb, int w, int h, const u8 *dac)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    char hdr[32];
    int n = snprintf(hdr, sizeof(hdr), "P6\n%d %d\n255\n", w, h);
    fwrite(hdr, 1, (size_t)n, f);
    if (host_smooth_env()) {
        /* one shot: take the keep rectangle and forget it */
        int k_on = h_keep_on, kx0 = h_keep_x0, kx1 = h_keep_x1;
        int ky0 = h_keep_y0, ky1 = h_keep_y1;
        h_keep_on = 0;
        /* sliding 8-wide, 2-tall box over the expanded frame */
        static unsigned char *rgb;
        static int cap;
        size_t need = (size_t)w * (size_t)h * 3u;
        if ((int)need > cap) {
            unsigned char *nn = (unsigned char *)realloc(rgb, need);
            if (!nn) { fclose(f); return; }
            rgb = nn;
            cap = (int)need;
        }
        for (int i = 0; i < w * h; i++) {
            u8 idx = fb[i];
            rgb[i * 3 + 0] = (u8)(dac[idx * 3 + 0] << 2);
            rgb[i * 3 + 1] = (u8)(dac[idx * 3 + 1] << 2);
            rgb[i * 3 + 2] = (u8)(dac[idx * 3 + 2] << 2);
        }
        {
            /* the frame's paper: its two most frequent colours, counted by
             * colour because several indices can share one RGB */
            static u32 col[32], cnt[32];
            int ncol = 0, t1 = -1, t2 = -1;
            u32 p1 = 0, p2 = 1, flat = 0;
            for (int i = 0; i < w * h; i++) {
                u32 c = ((u32)rgb[i * 3 + 0] << 16) | ((u32)rgb[i * 3 + 1] << 8) | rgb[i * 3 + 2];
                int j;
                for (j = 0; j < ncol; j++) if (col[j] == c) break;
                if (j == ncol) {
                    if (ncol >= 32) continue;
                    col[ncol] = c;
                    cnt[ncol] = 0;
                    ncol++;
                }
                cnt[j]++;
            }
            for (int j = 0; j < ncol; j++) {
                if (t1 < 0 || cnt[j] > cnt[t1]) { t2 = t1; t1 = j; }
                else if (t2 < 0 || cnt[j] > cnt[t2]) t2 = j;
            }
            if (ncol >= 2 && t1 >= 0 && t2 >= 0) {
                u32 tot = cnt[t1] + cnt[t2];
                p1 = col[t1];
                p2 = col[t2];
                if (tot) {
                    unsigned r = (unsigned)((((p1 >> 16) & 0xFFu) * cnt[t1] + ((p2 >> 16) & 0xFFu) * cnt[t2]) / tot);
                    unsigned g = (unsigned)((((p1 >> 8) & 0xFFu) * cnt[t1] + ((p2 >> 8) & 0xFFu) * cnt[t2]) / tot);
                    unsigned bb = (unsigned)(((p1 & 0xFFu) * cnt[t1] + (p2 & 0xFFu) * cnt[t2]) / tot);
                    flat = ((r & 0xFF) << 16) | ((g & 0xFF) << 8) | (bb & 0xFF);
                }
            }
            if (ncol > 2) {
                /* flatten the paper of every 8-pixel cell that is a dither
                 * (holds both paper colours); solid paper cells stay as they
                 * are, content colours are never touched */
                static unsigned char *out;
                static int cap2;
                size_t need2 = (size_t)w * (size_t)h * 3u;
                if ((int)need2 > cap2) {
                    unsigned char *nn = (unsigned char *)realloc(out, need2);
                    if (!nn) { fclose(f); return; }
                    out = nn;
                    cap2 = (int)need2;
                }
                for (int y = 0; y < h; y++) {
                    const unsigned char *r0 = rgb + (size_t)y * w * 3;
                    unsigned char *o = out + (size_t)y * w * 3;
                    int cov = 0;
                    for (int c = 0; c + 8 <= w; c += 8) {
                        int a = 0, b = 0, k;
                        int keepc = k_on && y >= ky0 && y < ky1 && c < kx1 && c + 8 > kx0;
                        cov = c + 8;
                        for (k = 0; k < 8; k++) {
                            const unsigned char *p0 = r0 + (size_t)(c + k) * 3;
                            u32 c0 = ((u32)p0[0] << 16) | ((u32)p0[1] << 8) | p0[2];
                            if (c0 == p1) a++;
                            else if (c0 == p2) b++;
                        }
                        for (k = 0; k < 8; k++) {
                            const unsigned char *p0 = r0 + (size_t)(c + k) * 3;
                            unsigned char *q = o + (size_t)(c + k) * 3;
                            u32 c0 = ((u32)p0[0] << 16) | ((u32)p0[1] << 8) | p0[2];
                            if (a && b && !keepc && (c0 == p1 || c0 == p2)) {
                                q[0] = (unsigned char)((flat >> 16) & 0xFF);
                                q[1] = (unsigned char)((flat >> 8) & 0xFF);
                                q[2] = (unsigned char)(flat & 0xFF);
                            } else {
                                q[0] = p0[0];
                                q[1] = p0[1];
                                q[2] = p0[2];
                            }
                        }
                    }
                    for (int x = cov; x < w; x++) memcpy(o + (size_t)x * 3, r0 + (size_t)x * 3, 3);
                }
                fwrite(out, 1, need2, f);
                (void)flat;
                fclose(f);
                return;
            }
            /* Two-colour frame (2.10, 1.01): ink and paper are the same two
             * colours, so only TEXTURE separates them.  Count the frame's
             * 8-pixel paper masks and keep the ones the driver repeats -- its
             * dither.  A glyph stem, a reverse-video menu highlight or the
             * mouse pointer produce a mask used nowhere else and stay sharp,
             * which is what stops SMOOTH from eating the text, the highlights
             * and the cursor. */
            u16 key[512];
            int num[512];
            int nkey = 0, nk = 0, p;
            u8 keep[4];
            int cpr = w / 8, cells = cpr * h;
            u8 fpx[3];
            fpx[0] = (u8)((flat >> 16) & 0xFF);
            fpx[1] = (u8)((flat >> 8) & 0xFF);
            fpx[2] = (u8)(flat & 0xFF);
            for (int y = 0; y < h; y++) {
                const unsigned char *r0 = rgb + (size_t)y * w * 3;
                for (int c = 0; c + 8 <= w; c += 8) {
                    int mask = 0, bad = 0;
                    for (int k = 0; k < 8; k++) {
                        const unsigned char *q = r0 + (size_t)(c + k) * 3;
                        u32 v = ((u32)q[0] << 16) | ((u32)q[1] << 8) | q[2];
                        if (v == p1) mask |= 1 << k;
                        else if (v != p2) { bad = 1; break; }
                    }
                    if (bad) continue;
                    for (p = 0; p < nkey; p++) if (key[p] == (u16)mask) break;
                    if (p == nkey) {
                        if (nkey >= 512) continue;
                        key[nkey] = (u16)mask;
                        num[nkey] = 0;
                        nkey++;
                    }
                    num[p]++;
                }
            }
            for (p = 0; p < 4; p++) {
                int best = -1;
                for (int j = 0; j < nkey; j++) {
                    int m = (int)key[j];
                    if (num[j] < (cells ? cells / 20 : 1)) continue;
                    if (m == 0 || m == 0xFF) continue;
                    if (best < 0 || num[j] > num[best]) best = j;
                }
                if (best < 0) break;
                keep[nk++] = (u8)key[best];
                num[best] = 0;
            }
            for (int y = 0; y < h; y++) {
                const unsigned char *r0 = rgb + (size_t)y * w * 3;
                int cov = 0;
                int keeprow = k_on && y >= ky0 && y < ky1;
                for (int c = 0; c + 8 <= w; c += 8) {
                    int mask = 0, bad = 0, hit = 0;
                    cov = c + 8;
                    for (int k = 0; k < 8; k++) {
                        const unsigned char *q = r0 + (size_t)(c + k) * 3;
                        u32 v = ((u32)q[0] << 16) | ((u32)q[1] << 8) | q[2];
                        if (v == p1) mask |= 1 << k;
                        else if (v != p2) { bad = 1; break; }
                    }
                    if (!bad) {
                        for (int j = 0; j < nk; j++) if ((int)keep[j] == mask) hit = 1;
                    }
                    if (hit && keeprow && c < kx1 && c + 8 > kx0) hit = 0;
                    if (!hit) {
                        for (int k = 0; k < 8; k++) fwrite(r0 + (size_t)(c + k) * 3, 1, 3, f);
                        continue;
                    }
                    for (int k = 0; k < 8; k++) fwrite(fpx, 1, 3, f);
                }
                for (int x = cov; x < w; x++) fwrite(r0 + (size_t)x * 3, 1, 3, f);
            }
            fclose(f);
            return;
        }
    }
    for (int i = 0; i < w * h; i++) {
        u8 idx = fb[i];
        u8 rgb3[3];
        rgb3[0] = (u8)(dac[idx * 3 + 0] << 2);
        rgb3[1] = (u8)(dac[idx * 3 + 1] << 2);
        rgb3[2] = (u8)(dac[idx * 3 + 2] << 2);
        fwrite(rgb3, 1, 3, f);
    }
    fclose(f);
}

void plat_video_gfx_show(const u8 *fb, int w, int h, const u8 *dac)
{
    static int every = -1;
    if (!g_gfx_dump) return;
    if (every < 0) {
        const char *s = getenv("UEFIDOS_GFX_DUMP_EVERY");
        every = (s && *s) ? atoi(s) : 0;
    }
    gfx_write_ppm(g_gfx_dump, fb, w, h, dac);
    if (every > 0 && (g_gfx_frames % every) == 0) {
        /* keep a numbered history so a run can be reviewed step by step */
        char path[512];
        snprintf(path, sizeof(path), "%s.%05d.ppm", g_gfx_dump, g_gfx_frames);
        gfx_write_ppm(path, fb, w, h, dac);
    }
    if (g_gfx_frames == 0) {
        printf("gfx: %dx%d framebuffer -> %s (first pixel index %u = %u,%u,%u)\n",
               w, h, g_gfx_dump, (unsigned)fb[0],
               (unsigned)(dac[fb[0] * 3] << 2), (unsigned)(dac[fb[0] * 3 + 1] << 2),
               (unsigned)(dac[fb[0] * 3 + 2] << 2));
        fflush(stdout);
    }
    g_gfx_frames++;
}

/* The host build only writes whole frames to a PPM on request and the
 * caller keeps the expanded buffer coherent row by row, so the span
 * information is not needed here. */
void plat_video_gfx_show_dirty(const u8 *fb, int w, int h, const u8 *dac,
                               const u8 *rows, const u16 *lo, const u16 *hi, int all)
{
    (void)rows; (void)lo; (void)hi; (void)all;
    plat_video_gfx_show(fb, w, h, dac);
}

static int g_host_smooth;
void plat_gfx_smooth(int on) { g_host_smooth = on ? 1 : 0; }
int  plat_gfx_smooth_get(void) { return g_host_smooth; }

void plat_video_text(void)
{
    if (!g_gfx_on) return;
    g_gfx_on = 0;
    printf("gfx: back to 80x25 text mode\n");
    fflush(stdout);
}

int plat_enum_blockdevs(blockdev *out, int max, char labels[][12])
{
    int n = 0;
    if (max <= 0) return 0;
    if (g_img != INVALID_HANDLE_VALUE && n < max) {
        if (!hbd_setup(&out[n], g_img)) {
            if (labels) strcpy(labels[n], "BOOT");
            n++;
        }
    }
    const char *extra = getenv("UEFIDOS_EXTRA_DRIVES");
    while (extra && *extra && n < max) {
        char path[MAX_PATH];
        int k = 0;
        while (*extra && *extra != ';' && k < (int)sizeof(path) - 1) path[k++] = *extra++;
        path[k] = 0;
        if (*extra == ';') extra++;
        if (!path[0]) continue;
        HANDLE f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        int ro = 0;
        if (f == INVALID_HANDLE_VALUE) {
            f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            ro = 1;
        }
        if (f == INVALID_HANDLE_VALUE) continue;   /* unreadable: skip the device */
        if (hbd_setup(&out[n], f)) { CloseHandle(f); continue; }
        out[n].read_only = ro;
        if (labels) {
            const char *base = path;
            for (const char *p = path; *p; p++) if (*p == '\\' || *p == '/') base = p + 1;
            int i = 0;
            while (*base && *base != '.' && i < 11) labels[n][i++] = *base++;
            labels[n][i] = 0;
            if (!labels[n][0]) strcpy(labels[n], "IMG");
        }
        n++;
    }
    return n;
}

/* ---- CPU identity / temperature (host harness) ---------------------------
 * The harness runs as a Windows user process: CPUID is fine, RDMSR is not, so
 * the temperature is reported as unavailable and AUTOBANCH says "n/a". */
int plat_cpu_describe(char *buf, int max)
{
    u32 a = 0, b = 0, c = 0, d = 0, i, n = 0;
    u64 brand_ok = 0;
    if (!buf || max < 32) return -1;
#if defined(__x86_64__) || defined(__i386__)
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                         : "a"(0), "c"(0));
    { u32 maxext;
      __asm__ __volatile__("cpuid" : "=a"(maxext), "=b"(b), "=c"(c), "=d"(d)
                           : "a"(0x80000000u), "c"(0));
      if (maxext >= 0x80000004u) {
          u32 leaf;
          for (leaf = 0x80000002u; leaf <= 0x80000004u; leaf++) {
              __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                                   : "a"(leaf), "c"(0));
              { u32 w[4]; int j, m; w[0] = a; w[1] = b; w[2] = c; w[3] = d;
                for (m = 0; m < 4; m++) for (j = 0; j < 4; j++)
                    if (n < (u32)max - 1) buf[n++] = (char)((w[m] >> (j * 8)) & 0xFF); }
          }
          brand_ok = 1;
      }
    }
    if (brand_ok) {
        u32 k = 0; while (k < n && buf[k] == ' ') k++;
        if (k) { for (i = 0; i + k < n; i++) buf[i] = buf[i + k]; n -= k; }
    } else {
        __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                             : "a"(0), "c"(0));
        for (i = 0; i < 4; i++) if (n < (u32)max - 1) buf[n++] = (char)((b >> (i * 8)) & 0xFF);
        for (i = 0; i < 4; i++) if (n < (u32)max - 1) buf[n++] = (char)((d >> (i * 8)) & 0xFF);
        for (i = 0; i < 4; i++) if (n < (u32)max - 1) buf[n++] = (char)((c >> (i * 8)) & 0xFF);
    }
#else
    { const char *h = "unknown cpu"; for (i = 0; h[i] && n < (u32)max - 1; i++) buf[n++] = h[i]; }
#endif
    buf[n] = 0;
    return (int)n;
}
int plat_cpu_temp_c10(int *c10, int *tjmax10, int *src)
{
    if (c10) *c10 = 0;
    if (tjmax10) *tjmax10 = 0;
    if (src) *src = 0;
    return -1;                       /* RDMSR needs ring 0: not available here */
}

int plat_cpu_numbers(int *fam, int *mod, int *stp, int *base_mhz, int *cur_mhz)
{
    u32 a = 0, b = 0, c = 0, d = 0, f, m, s;
    if (!fam || !mod || !stp || !base_mhz || !cur_mhz) return -1;
#if defined(__x86_64__) || defined(__i386__)
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
#else
    a = 0;
#endif
    f = (a >> 8) & 0x0Fu; m = (a >> 4) & 0x0Fu; s = a & 0x0Fu;
    if (f == 0x0Fu) f += (a >> 20) & 0xFFu;
    if (f == 0x06u || f == 0x0Fu) m += ((a >> 16) & 0x0Fu) << 4;
    *fam = (int)f; *mod = (int)m; *stp = (int)s;
    *base_mhz = 0; *cur_mhz = 0;
    return 0;
}

/* ---- physical wire ----------------------------------------------------- *
 * Plain harness runs have no firmware to ask for a NIC, so the emulated card
 * stays on the in-emulator virtual LAN (10.0.2.0/24 with an ARP/ICMP/UDP:7/
 * DHCP server).  UEFIDOS_WIRE=1 instead presents a *synthetic* wire: the host
 * claims a firmware NIC with MAC 52:54:46:44:4F:AA, records every frame the
 * card transmits and plays a DHCP server on 192.168.1.1 that offers
 * 192.168.1.50/24.  Addresses deliberately differ from the virtual LAN, so a
 * passing test proves the frame really travelled through plat_net_send() and
 * came back through plat_net_recv() -- the same path a UEFI build uses with
 * EFI_SIMPLE_NETWORK_PROTOCOL -- and not through vnet_send(). */
#define HWIRE_MAC0 0x52
#define HWIRE_QUEUE 8
#define HWIRE_FRAME 1600

static const u8 h_wire_mac[6] = { 0x52, 0x54, 0x46, 0x44, 0x4F, 0xAA };
static u8  h_wire_rx[HWIRE_QUEUE][HWIRE_FRAME];
static int h_wire_rx_len[HWIRE_QUEUE];
static int h_wire_rx_head, h_wire_rx_tail;
static u8  h_wire_last_tx[HWIRE_FRAME];
static int h_wire_last_tx_len;
static u8  h_wire_reply[HWIRE_FRAME];
static unsigned long h_wire_n_tx, h_wire_n_rx, h_wire_n_dhcp, h_wire_n_arp, h_wire_n_icmp;
static unsigned long h_wire_n_dns;

int plat_host_wire_tx(void)      { return (int)(h_wire_n_tx & 0x7FFFFFFFul); }
int plat_host_wire_rx(void)      { return (int)(h_wire_n_rx & 0x7FFFFFFFul); }
int plat_host_wire_dhcp(void)    { return (int)(h_wire_n_dhcp & 0x7FFFFFFFul); }
int plat_host_wire_arp(void)     { return (int)(h_wire_n_arp & 0x7FFFFFFFul); }
int plat_host_wire_icmp(void)    { return (int)(h_wire_n_icmp & 0x7FFFFFFFul); }
int plat_host_wire_dns(void)     { return (int)(h_wire_n_dns & 0x7FFFFFFFul); }
int plat_host_wire_last(const u8 **frame)
{
    if (frame) *frame = h_wire_last_tx;
    return h_wire_last_tx_len;
}

static int h_wire_env(void)
{
    const char *v = getenv("UEFIDOS_WIRE");
    if (!v || !v[0]) return 0;
    if (v[0] == '0' && !v[1]) return 0;      /* UEFIDOS_WIRE=0 means off */
    return 1;
}

static void h_wr16be(u8 *p, u16 v)
{
    p[0] = (u8)(v >> 8);
    p[1] = (u8)(v & 0xFF);
}
static u16 h_rd16be(const u8 *p)
{
    return (u16)((p[0] << 8) | p[1]);
}
static u16 h_cksum(const u8 *p, int len)
{
    u32 sum = 0;
    for (int i = 0; i + 1 < len; i += 2) sum += (u32)((p[i] << 8) | p[i + 1]);
    if (len & 1) sum += (u32)(p[len - 1] << 8);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (u16)(~sum & 0xFFFF);
}
static void h_copy(void *dst, const void *src, int n)
{
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    for (int i = 0; i < n; i++) d[i] = s[i];
}

static void h_wire_queue(const u8 *frame, int len)
{
    int next = (h_wire_rx_tail + 1) % HWIRE_QUEUE;
    if (next == h_wire_rx_head || len <= 0 || len > HWIRE_FRAME) return;  /* full */
    h_copy(h_wire_rx[h_wire_rx_tail], frame, len);
    h_wire_rx_len[h_wire_rx_tail] = len;
    h_wire_rx_tail = next;
}

/* The synthetic wire has one peer: a gateway/server at 192.168.1.1.  It answers
 * ARP for itself, ICMP echo addressed to itself, and DHCP DISCOVER.  That is
 * everything NETBOOT asks for, and each answer travels the same
 * plat_net_send() -> h_wire_queue() -> plat_net_recv() path a UEFI build uses. */
static int h_wire_arp_reply(const u8 *frame, int len)
{
    static const u8 host_ip[4] = { 192, 168, 1, 1 };
    if (len < 42) return 0;
    if (h_rd16be(frame + 12) != 0x0806) return 0;
    const u8 *a = frame + 14;
    if (h_rd16be(a) != 1 || h_rd16be(a + 2) != 0x0800) return 0;   /* Ethernet/IPv4 */
    if (a[4] != 6 || a[5] != 4) return 0;
    if (h_rd16be(a + 6) != 1) return 0;                            /* request */
    if (a[24] != host_ip[0] || a[25] != host_ip[1] ||
        a[26] != host_ip[2] || a[27] != host_ip[3]) return 0;      /* asks for us */
    u8 *r = h_wire_reply;
    for (int i = 0; i < 60; i++) r[i] = 0;
    h_copy(r, frame + 6, 6);                    /* dst = the asker */
    h_copy(r + 6, h_wire_mac, 6);
    h_wr16be(r + 12, 0x0806);
    u8 *b = r + 14;
    h_wr16be(b, 1);
    h_wr16be(b + 2, 0x0800);
    b[4] = 6;
    b[5] = 4;
    h_wr16be(b + 6, 2);                         /* reply */
    h_copy(b + 8, h_wire_mac, 6);               /* sha = us */
    h_copy(b + 14, host_ip, 4);                 /* spa = 192.168.1.1 */
    h_copy(b + 18, a + 8, 6);                   /* tha = the asker */
    h_copy(b + 24, a + 14, 4);                  /* tpa = the asker's address */
    return 60;
}

/* ICMP echo reply: swap addresses, change the type, fix both checksums. */
static int h_wire_icmp_reply(const u8 *frame, int len)
{
    static const u8 host_ip[4] = { 192, 168, 1, 1 };
    if (len < 14 + 20 + 8) return 0;
    if (h_rd16be(frame + 12) != 0x0800) return 0;
    const u8 *ip = frame + 14;
    if ((ip[0] >> 4) != 4 || ip[9] != 1) return 0;
    int ihl = (ip[0] & 0x0F) * 4;
    if (ihl < 20) return 0;
    int tot = (int)h_rd16be(ip + 2);
    if (tot < ihl + 8 || 14 + tot > len) return 0;
    if (ip[16] != host_ip[0] || ip[17] != host_ip[1] ||
        ip[18] != host_ip[2] || ip[19] != host_ip[3]) return 0;    /* for us */
    const u8 *ic = ip + ihl;
    if (ic[0] != 8) return 0;                                      /* echo request */
    u8 *r = h_wire_reply;
    h_copy(r, frame, 14 + tot);
    h_copy(r, frame + 6, 6);                    /* dst = the asker */
    h_copy(r + 6, h_wire_mac, 6);
    u8 *o = r + 14;
    h_copy(o + 12, ip + 16, 4);                 /* src = us */
    h_copy(o + 16, ip + 12, 4);                 /* dst = the asker */
    h_wr16be(o + 10, 0);
    h_wr16be(o + 10, h_cksum(o, ihl));
    u8 *ri = o + ihl;
    ri[0] = 0;                                  /* echo reply */
    h_wr16be(ri + 2, 0);
    h_wr16be(ri + 2, h_cksum(ri, tot - ihl));
    return 14 + tot;
}

/* Answer a DHCP DISCOVER with an OFFER of 192.168.1.50/24 from 192.168.1.1.
 * Same wire layout as the virtual LAN's server (raw BOOTP, 280-byte body). */
static int h_wire_dhcp_reply(const u8 *frame, int len)
{
    if (len < 14 + 20 + 8 + 240) return 0;
    const u8 *ip = frame + 14;
    if ((ip[0] >> 4) != 4 || ip[9] != 17) return 0;
    int ihl = (ip[0] & 0x0F) * 4;
    if (ihl < 20) return 0;
    const u8 *udp = ip + ihl;
    if (h_rd16be(udp + 2) != 67) return 0;
    const u8 *b = udp + 8;
    int blen = (int)h_rd16be(udp + 4) - 8;
    if (blen < 244) return 0;
    if (b[0] != 1) return 0;
    if (b[236] != 0x63 || b[237] != 0x82 || b[238] != 0x53 || b[239] != 0x63) return 0;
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

    u8 *reply = h_wire_reply;
    const int ylen = 280;
    h_copy(reply, frame + 6, 6);                 /* dst = the guest's MAC */
    h_copy(reply + 6, h_wire_mac, 6);
    h_wr16be(reply + 12, 0x0800);
    u8 *o = reply + 14;
    u8 *u = o + 20;
    u8 *d = u + 8;
    for (int i = 0; i < 20 + 8 + ylen; i++) o[i] = 0;
    o[0] = 0x45;
    h_wr16be(o + 2, (u16)(20 + 8 + ylen));
    h_wr16be(o + 6, 0x4000);
    o[8] = 64;
    o[9] = 17;
    o[12] = 192; o[13] = 168; o[14] = 1; o[15] = 1;          /* server 192.168.1.1 */
    o[16] = o[17] = o[18] = o[19] = 0xFF;                    /* broadcast */
    h_wr16be(o + 10, h_cksum(o, 20));
    h_wr16be(u, 67);
    h_wr16be(u + 2, 68);
    h_wr16be(u + 4, (u16)(8 + ylen));
    h_wr16be(u + 6, 0);
    d[0] = 2; d[1] = 1; d[2] = 6;
    h_copy(d + 4, b + 4, 4);                     /* xid */
    h_copy(d + 10, b + 10, 2);                   /* flags */
    d[16] = 192; d[17] = 168; d[18] = 1; d[19] = 50;   /* yiaddr offered */
    d[20] = 192; d[21] = 168; d[22] = 1; d[23] = 1;    /* siaddr */
    h_copy(d + 28, b + 28, 16);                  /* chaddr */
    d[236] = 0x63; d[237] = 0x82; d[238] = 0x53; d[239] = 0x63;
    int k = 240;
    d[k++] = 53; d[k++] = 1; d[k++] = 2;                     /* DHCP OFFER */
    d[k++] = 54; d[k++] = 4; d[k++] = 192; d[k++] = 168; d[k++] = 1; d[k++] = 1;
    d[k++] = 1;  d[k++] = 4; d[k++] = 255; d[k++] = 255; d[k++] = 255; d[k++] = 0;
    d[k++] = 3;  d[k++] = 4; d[k++] = 192; d[k++] = 168; d[k++] = 1; d[k++] = 1;
    d[k++] = 6;  d[k++] = 4; d[k++] = 192; d[k++] = 168; d[k++] = 1; d[k++] = 1;
    d[k++] = 51; d[k++] = 4; d[k++] = 0; d[k++] = 1; d[k++] = 0x51; d[k++] = 0x80;
    d[k++] = 255;
    return 14 + 20 + 8 + ylen;
}

/* Answer one A query with 192.168.1.1, the wire peer's own address.  A DNS
 * client needs a name that exists, and on this wire every name does -- the point
 * of the test is that the query left as UDP and a real answer came back. */
static int h_wire_dns_reply(const u8 *frame, int len)
{
    static const u8 host_ip[4] = { 192, 168, 1, 1 };
    if (len < 14 + 20 + 8 + 12) return 0;
    const u8 *ip = frame + 14;
    if ((ip[0] >> 4) != 4 || ip[9] != 17) return 0;
    int ihl = (ip[0] & 0x0F) * 4;
    if (ihl < 20) return 0;
    const u8 *udp = ip + ihl;
    if (h_rd16be(udp + 2) != 53) return 0;                 /* to the resolver */
    int plen = (int)h_rd16be(udp + 4) - 8;
    if (plen < 12 || plen + 16 > 500) return 0;
    if (len < 14 + ihl + 8 + plen) return 0;
    const u8 *q = udp + 8;
    int p = 12;
    while (p < plen && q[p]) {
        if ((q[p] & 0xC0) == 0xC0) { p += 2; break; }
        p += 1 + q[p];
    }
    if (p < plen && !q[p]) p++;
    p += 4;
    if (p > plen) return 0;

    u8 *r = h_wire_reply;
    h_copy(r, frame + 6, 6);                     /* dst = the asker */
    h_copy(r + 6, h_wire_mac, 6);
    h_wr16be(r + 12, 0x0800);
    u8 *o = r + 14;
    h_copy(o, ip, ihl + 8);                      /* reuse IP + UDP headers */
    h_copy(o + 12, ip + 16, 4);                  /* src = us */
    h_copy(o + 16, ip + 12, 4);                  /* dst = the asker */
    o[8] = 64;
    int newtot = ihl + 8 + plen + 16;
    h_wr16be(o + 2, (u16)newtot);
    h_wr16be(o + 10, 0);
    h_wr16be(o + 10, h_cksum(o, ihl));
    u8 *ou = o + ihl;
    u16 cport = h_rd16be(ou);                    /* the client's own port */
    h_wr16be(ou, 53);
    h_wr16be(ou + 2, cport);
    h_wr16be(ou + 4, (u16)(8 + plen + 16));
    h_wr16be(ou + 6, 0);                         /* UDP checksum off */
    u8 *m = ou + 8;
    h_copy(m, q, plen);
    m[2] = 0x81;                                 /* QR = 1, RD = 1 */
    m[3] = 0x80;                                 /* RA = 1, rcode = 0 */
    h_wr16be(m + 6, 1);                          /* ANCOUNT = 1 */
    h_wr16be(m + 8, 0);
    h_wr16be(m + 10, 0);
    u8 *a = m + plen;
    a[0] = 0xC0; a[1] = 0x0C;                    /* name -> offset 12 */
    h_wr16be(a + 2, 1);                          /* type A */
    h_wr16be(a + 4, 1);                          /* class IN */
    a[6] = 0; a[7] = 0; a[8] = 0; a[9] = 60;     /* TTL 60 s */
    h_wr16be(a + 10, 4);
    h_copy(a + 12, host_ip, 4);
    return 14 + newtot;
}

/* A one-opinion TCP server on the synthetic wire: it answers a GET with a
 * fixed page.  State is one connection, which is all a test needs -- and it
 * makes the harness exercise SYN / SYN-ACK / data / FIN instead of only UDP. */
static struct {
    int active;
    u16 sport;
    u32 our_seq, their_seq;
    int replied, fin_sent;
} h_tcp;

static unsigned long h_wire_n_tcp;

static u32 h_rd32be(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

static void h_wr32be(u8 *p, u32 v)
{
    p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v;
}

static u32 h_sum16(const u8 *p, int len, u32 sum)
{
    for (int i = 0; i + 1 < len; i += 2) sum += (u32)(((u16)p[i] << 8) | p[i + 1]);
    if (len & 1) sum += (u32)((u16)p[len - 1] << 8);
    return sum;
}

static u16 h_tcp_cksum(const u8 *src4, const u8 *dst4, const u8 *tcp, int tlen)
{
    u32 sum = 0;
    sum = h_sum16(src4, 4, sum);
    sum = h_sum16(dst4, 4, sum);
    sum += 6;
    sum += (u32)tlen;
    sum = h_sum16(tcp, tlen, sum);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (u16)(~sum & 0xFFFF);
}

static int h_tcp_build(const u8 *frame, u16 sport, u16 dport, u32 seq, u32 ackn,
                       u8 flags, const u8 *payload, int plen)
{
    const u8 *ip = frame + 14;
    u8 *r = h_wire_reply;
    h_copy(r, frame + 6, 6);
    h_copy(r + 6, h_wire_mac, 6);
    h_wr16be(r + 12, 0x0800);
    u8 *o = r + 14;
    int tot = 20 + 20 + plen;
    o[0] = 0x45; o[1] = 0;
    h_wr16be(o + 2, (u16)tot);
    h_wr16be(o + 4, 0x2000);
    h_wr16be(o + 6, 0);
    o[8] = 64;
    o[9] = 6;
    h_wr16be(o + 10, 0);
    h_copy(o + 12, ip + 16, 4);
    h_copy(o + 16, ip + 12, 4);
    h_wr16be(o + 10, h_cksum(o, 20));
    u8 *t = o + 20;
    h_wr16be(t, sport);
    h_wr16be(t + 2, dport);
    h_wr32be(t + 4, seq);
    h_wr32be(t + 8, ackn);
    t[12] = 0x50;
    t[13] = flags;
    h_wr16be(t + 14, 4096);
    h_wr16be(t + 16, 0);
    h_wr16be(t + 18, 0);
    if (plen > 0) h_copy(t + 20, payload, plen);
    h_wr16be(t + 16, h_tcp_cksum(o + 12, o + 16, t, 20 + plen));
    return 14 + tot;
}

static const char h_tcp_page[] =
    "HTTP/1.0 200 OK\r\n"
    "Content-Type: text/plain\r\n"
    "Content-Length: 29\r\n"
    "\r\n"
    "UEFI-DOS harness wire: hello\n";

/* The synthetic wire runs a small web server too, so the browser can be tested
 * end to end without a cable: HTML, two links, a second page.  The wording says
 * "harness wire" and the addresses are 192.168.1.x, so a log can never be
 * mistaken for a real LAN or for the in-emulator one. */
static const char h_tcp_index[] =
    "HTTP/1.0 200 OK\r\n"
    "Content-Type: text/html\r\n"
    "\r\n"
    "<html><head><title>UEFI-DOS harness wire</title></head><body>\n"
    "<h1>UEFI-DOS harness wire</h1>\n"
    "<p>These bytes went through plat_net_send(): the same call the firmware\n"
    "NIC path makes on a machine with a cable. There is no cable here, which\n"
    "is exactly what makes it a test.</p>\n"
    "<p><a href=\"/hello.html\">the hello page</a> or\n"
    "<a href=\"/about.html\">about this wire</a></p>\n"
    "</body></html>\n";

static const char h_tcp_hello[] =
    "HTTP/1.0 200 OK\r\n"
    "Content-Type: text/html\r\n"
    "\r\n"
    "<html><head><title>Hello from 192.168.1.1</title></head><body>\n"
    "<h1>Hello from 192.168.1.1</h1>\n"
    "<p>A second request over the same wire.</p>\n"
    "</body></html>\n";

static const char h_tcp_about[] =
    "HTTP/1.0 200 OK\r\n"
    "Content-Type: text/html\r\n"
    "\r\n"
    "<html><head><title>About the harness wire</title></head><body>\n"
    "<h1>About the harness wire</h1>\n"
    "<p>UEFIDOS_WIRE=1 makes the host platform behave like a NIC with a link:\n"
    "it answers ARP, ICMP, DHCP, DNS and this page. Free, and no cable.</p>\n"
    "</body></html>\n";

static int h_starts_with(const u8 *p, int len, const char *lit)
{
    int n = 0;
    while (lit[n]) n++;
    if (len < n) return 0;
    for (int i = 0; i < n; i++) if (p[i] != (u8)lit[i]) return 0;
    return 1;
}

static const char *h_wire_pick_page(const u8 *req, int len)
{
    for (int i = 0; i < len; i++) {
        if (req[i] != '/') continue;
        if (h_starts_with(req + i, len - i, "/hello.html")) return h_tcp_hello;
        if (h_starts_with(req + i, len - i, "/about.html")) return h_tcp_about;
        if (i + 1 < len && req[i + 1] == ' ') return h_tcp_index;
        return h_tcp_page;
    }
    return h_tcp_page;
}

static int h_wire_tcp_reply(const u8 *frame, int len)
{
    if (h_rd16be(frame + 12) != 0x0800) return 0;
    const u8 *ip = frame + 14;
    int ihl = (ip[0] & 0x0F) * 4;
    int tot = (int)h_rd16be(ip + 2);
    if (ip[9] != 6 || ihl < 20 || tot < ihl + 20 || 14 + tot > len) return 0;
    const u8 *t = ip + ihl;
    u16 sport = h_rd16be(t), dport = h_rd16be(t + 2);
    if (dport != 80) return 0;
    int hlen = (t[12] >> 4) * 4;
    int dlen = tot - ihl - hlen;
    if (hlen < 20 || dlen < 0) return 0;
    u32 seq = h_rd32be(t + 4);
    u8 flags = t[13];
    if (flags & 0x02) {                                   /* SYN */
        h_tcp.active = 1;
        h_tcp.sport = sport;
        h_tcp.our_seq = 0x3B3B0001u;
        h_tcp.their_seq = seq + 1;
        h_tcp.replied = 0;
        h_tcp.fin_sent = 0;
        int r = h_tcp_build(frame, 80, sport, h_tcp.our_seq, h_tcp.their_seq, 0x12, 0, 0);
        h_tcp.our_seq += 1;
        return r;
    }
    if (!h_tcp.active || sport != h_tcp.sport) return 0;
    if (flags & 0x04) { h_tcp.active = 0; return 0; }      /* RST */
    if (dlen > 0) {
        h_tcp.their_seq = seq + (u32)dlen;
        if (!h_tcp.replied) {
            h_tcp.replied = 1;
            const char *page = h_wire_pick_page(t + hlen, dlen);
            int blen = 0;
            while (page[blen]) blen++;
            int r = h_tcp_build(frame, 80, sport, h_tcp.our_seq, h_tcp.their_seq, 0x18,
                                (const u8 *)page, blen);
            h_tcp.our_seq += (u32)blen;
            return r;
        }
        return h_tcp_build(frame, 80, sport, h_tcp.our_seq, h_tcp.their_seq, 0x10, 0, 0);
    }
    if (flags & 0x01) {                                    /* FIN */
        h_tcp.their_seq = seq + 1;
        int r = h_tcp_build(frame, 80, sport, h_tcp.our_seq, h_tcp.their_seq, 0x11, 0, 0);
        h_tcp.our_seq += 1;
        h_tcp.active = 0;
        return r;
    }
    if (h_tcp.replied && !h_tcp.fin_sent) {                 /* close like HTTP/1.0 */
        h_tcp.fin_sent = 1;
        int r = h_tcp_build(frame, 80, sport, h_tcp.our_seq, h_tcp.their_seq, 0x11, 0, 0);
        h_tcp.our_seq += 1;
        h_tcp.active = 0;
        return r;
    }
    return 0;
}

/* One peer, five protocols: hand the frame to whichever one recognises it. */
static int h_wire_respond(const u8 *frame, int len)
{
    int r = h_wire_arp_reply(frame, len);
    if (r > 0) { h_wire_n_arp++; return r; }
    r = h_wire_icmp_reply(frame, len);
    if (r > 0) { h_wire_n_icmp++; return r; }
    r = h_wire_dhcp_reply(frame, len);
    if (r > 0) { h_wire_n_dhcp++; return r; }
    r = h_wire_dns_reply(frame, len);
    if (r > 0) { h_wire_n_dns++; return r; }
    r = h_wire_tcp_reply(frame, len);
    if (r > 0) { h_wire_n_tcp++; return r; }
    return 0;
}

int plat_host_wire_tcp(void) { return (int)(h_wire_n_tcp & 0x7FFFFFFFul); }

int plat_net_present(void) { return h_wire_env(); }
int plat_net_ifaces(void)
{
    return h_wire_env() ? 1 : 0;       /* the harness presents at most one card */
}

int plat_net_iface(int idx, u8 *mac6, int *media, int *chosen)
{
    if (idx != 0 || !h_wire_env()) return 0;
    for (int i = 0; i < 6; i++) { if (mac6) mac6[i] = h_wire_mac[i]; }
    if (media) *media = plat_net_link();
    if (chosen) *chosen = 1;
    return 1;
}

int plat_net_link(void)
{
    /* UEFIDOS_WIRE=down presents the card but no carrier, which is what a
     * Wi-Fi adapter looks like through SNP -- the case reported from a real
     * laptop, and the one the medium line has to name. */
    const char *v;
    if (!h_wire_env()) return 0;
    v = getenv("UEFIDOS_WIRE");
    if (v && (v[0] == 'd' || v[0] == 'D')) return 0;
    return 1;
}
int plat_net_state(void)   { return h_wire_env() ? 2 : -1; }
u32 plat_net_mode(int which)
{
    if (!h_wire_env()) return 0;
    switch (which) {
    case 0: return 14;      /* MediaHeaderSize */
    case 1: return 1514;    /* MaxPacketSize */
    case 2: return 1;       /* IfType: ethernet */
    case 3: return 3;
    case 4: return 2;       /* initialized */
    case 5: return 6;
    case 6: return 0;       /* ReceiveFilters status: the synthetic wire has none */
    case 7: return 7;       /* ReceiveFilterMask */
    default: return 0;
    }
}
int plat_net_mac(u8 *mac6)
{
    if (!h_wire_env()) return 0;
    if (mac6) h_copy(mac6, h_wire_mac, 6);
    return 1;
}
int plat_net_send(const void *frame, int len)
{
    if (!h_wire_env()) return -1;
    if (!frame || len <= 0 || len > HWIRE_FRAME) return -1;
    const u8 *f = (const u8 *)frame;
    h_copy(h_wire_last_tx, f, len);
    h_wire_last_tx_len = len;
    h_wire_n_tx++;
    int r = h_wire_respond(f, len);
    if (r > 0)
        h_wire_queue(h_wire_reply, r);       /* the "wire" answers on the spot */
    return 0;
}
int plat_net_recv(void *buf, int max)
{
    if (!h_wire_env()) return -1;
    if (h_wire_rx_head == h_wire_rx_tail) return 0;      /* nothing waiting */
    int len = h_wire_rx_len[h_wire_rx_head];
    if (len > max) len = max;
    if (buf && len > 0) h_copy(buf, h_wire_rx[h_wire_rx_head], len);
    h_wire_rx_head = (h_wire_rx_head + 1) % HWIRE_QUEUE;
    h_wire_n_rx++;
    return len;
}

/* The harness has no firmware NIC, so there are only two answers: the synthetic
 * wire opened (5), or nothing at all (1 = "no card in this machine").  A stage
 * of 2/3/4 is a real-machine result: the firmware refused. */
int plat_net_stage(void)   { return h_wire_env() ? 5 : 1; }
u32 plat_net_status(int which) { (void)which; return 0; }
