/* bench.c -- BENCH32.EXE / BENCH64.EXE: the same performance probe as
 * AUTOBANC.COM (16-bit real mode under the emulator), but as a native UEFI-DOS
 * application, so the same machine can be measured three ways:
 *
 *   AUTOBANC.COM  16-bit x86 through the emulator (the Windows 1.x path)
 *   BENCH32.EXE   32-bit native (i386 code the firmware loader runs directly)
 *   BENCH64.EXE   64-bit native (x86-64)
 *
 * All three append their results to the same B<yymmdd>.TXT file, which is what
 * makes the three lines comparable on one machine.
 *
 * Clock: RDTSC, calibrated against the 18.2 Hz BIOS tick through the SDK
 * (get_ticks).  One second of TSC is therefore one second of wall-clock time,
 * and each window runs until it has spent exactly that much.
 *
 * Freestanding: no libc, no libm (the SDK links -nostdlib).  Everything used
 * here -- number printing, sqrt (Newton) -- is written below.
 *
 * Build: sdk/build_sdk.ps1 (targets BENCH32/BENCH64).
 */

#include "uefidos/dosapi.h"

#if __SIZEOF_POINTER__ == 8
#define BW "64"
#define BITS 64
typedef unsigned long long word_t;
#else
#define BW "32"
#define BITS 32
typedef unsigned int word_t;
#endif

static const dosapi_services *S;

/* ------------------------------------------------------------------ */
/* output: console (handle 1) and one shared result file               */
/* ------------------------------------------------------------------ */
static char conbuf[256];
static u32 conn;
static char fbuf[4096];
static u32 fn_;
static u16 fhandle = 0xFFFF;
static char fname[13];

static void con_flush(void)
{
    u32 put = 0;
    if (conn && S) S->write(1, conbuf, conn, &put);
    conn = 0;
}

static void file_flush(void)
{
    u32 put = 0;
    if (fn_ && fhandle != 0xFFFF) S->write(fhandle, fbuf, fn_, &put);
    fn_ = 0;
}

static void outc(char c)
{
    if (conn >= sizeof(conbuf)) con_flush();
    conbuf[conn++] = c;
    if (fn_ >= sizeof(fbuf)) file_flush();
    fbuf[fn_++] = c;
}

static void outs(const char *s)
{
    while (*s) outc(*s++);
}

/* 64-bit division by a small divisor with 32-bit arithmetic only: the SDK links
 * -nostdlib and this mingw toolchain ships no 32-bit libgcc, so __udivdi3 does
 * not exist for the i386 target.  Divisor must be below 2^31. */
static u64 udiv_small(u64 v, u32 d, u32 *rem)
{
    u32 hi = (u32)(v >> 32), lo = (u32)v;
    u32 qhi = hi / d;
    u32 r = hi % d;
    u32 qlo = 0;
    int i;
    for (i = 31; i >= 0; i--) {
        r = (r << 1) | ((lo >> i) & 1u);
        if (r >= d) { r -= d; qlo |= (1u << i); }
    }
    if (rem) *rem = r;
    return ((u64)qhi << 32) | (u64)qlo;
}

static void outu(u64 v)
{
    char b[24];
    int n = 0;
    if (!v) { outc('0'); return; }
    while (v && n < 20) {
        u32 r = 0;
        v = udiv_small(v, 10u, &r);
        b[n++] = (char)('0' + (int)r);
    }
    while (n) outc(b[--n]);
}

/* label, dotted out to 22 columns, one space -- the report's row format */
static void label_pad(const char *label)
{
    int n = 0;
    while (label[n]) n++;
    outs(label);
    while (n++ < 22) outc('.');
    outc(' ');
}

static void field(const char *label, u64 v, const char *unit)
{
    label_pad(label);
    outu(v);
    outs(unit);
    outs("\n");
}

/* same row, but the figure carries one decimal place (tenths of a unit) */
static void field_fx(const char *label, int tenths, const char *unit)
{
    if (tenths < 0) tenths = 0;
    label_pad(label);
    outu((u64)(tenths / 10));
    outc('.');
    outu((u64)(tenths % 10));
    outs(unit);
    outs("\n");
}

/* same row again, three decimal places (the value arrives in thousandths) --
 * IPC is a small number and needs the resolution */
static void field_fx3(const char *label, int milli, const char *unit)
{
    int f;
    if (milli < 0) milli = 0;
    label_pad(label);
    outu((u64)(milli / 1000));
    outc('.');
    f = milli % 1000;
    outc((char)('0' + (f / 100) % 10));
    outc((char)('0' + (f / 10) % 10));
    outc((char)('0' + f % 10));
    outs(unit);
    outs("\n");
}

/* ------------------------------------------------------------------ */
/* timebase                                                            */
/* ------------------------------------------------------------------ */
static u64 rdtsc(void)
{
#if BITS == 64
    unsigned lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((u64)hi << 32) | lo;
#else
    unsigned lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((u64)hi << 32) | lo;
#endif
}

static u64 tsc_per_sec;

/* ------------------------------------------------------------------ */
/* buffers                                                             */
/* ------------------------------------------------------------------ */
static unsigned char src[4096];
static unsigned char dst[4096];
static unsigned char sieve[65536];
static unsigned short sortbuf[1024];
static unsigned short sortwork[1024];
static unsigned int mat_a[32 * 32], mat_b[32 * 32], mat_c[32 * 32];
static volatile u64 sink;

/* MEMORY section: exactly 2 MB of static blocks (no malloc anywhere).
 * mem_a is the fill/copy/read/scan target, mem_b the copy source and the
 * shuffle table the pointer-chase ring is built from. */
#define MEMB (1024u * 1024u)            /* one megabyte, in bytes */
#define MEMQ (MEMB / 8u)                /* qwords in one megabyte */

static u64 mem_a[MEMQ];
static u64 mem_b[MEMQ];
static u64 chase_hops;                  /* hops completed in the latency window */
static u64 chase_ticks;                 /* TSC ticks that window lasted */

/* ------------------------------------------------------------------ */
/* tests: each fills cnt with the work done in one second              */
/* ------------------------------------------------------------------ */
static u64 bench_alu(void)
{
    word_t x = 1, y = 3, z = 5;
    u64 cnt = 0, t0 = rdtsc();
    for (;;) {
        int i;
        for (i = 0; i < 256; i++) {
            x += y; y ^= z; x ^= (y << 1); y += x;
            z += y; x ^= z; y = x + 1; z ^= y;
        }
        cnt += 256 * 8;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    sink = x + y + z;
    return cnt;
}

static u64 bench_mul(void)
{
    word_t a = 3, b = 5;
    u64 cnt = 0, t0 = rdtsc();
    for (;;) {
        int i;
        for (i = 0; i < 256; i++) {
            a = a * 25173u + 13849u;
            b = b * 1103515245u + 12345u;
        }
        cnt += 256 * 2;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    sink = a + b;
    return cnt;
}

static u64 bench_div(void)
{
    word_t a = 1000000;
    u64 cnt = 0, t0 = rdtsc();
    for (;;) {
        int i;
        for (i = 0; i < 256; i++) {
            a = a / 7u + 13u;
            if (a > 1000000u) a = 1000000u;
        }
        cnt += 256;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    sink = a;
    return cnt;
}

/* 4 KB per unit, word at a time (the loop the 16-bit version also uses) */
static u64 bench_copy(void)
{
    u64 cnt = 0, t0 = rdtsc();
    for (;;) {
        int i;
        for (i = 0; i < 32; i++) {
            word_t *d = (word_t *)dst, *s = (word_t *)src;
            int n = 4096 / (int)sizeof(word_t);
            while (n--) *d++ = *s++;
        }
        cnt += 32 * 4;                 /* 32 x 4 KB */
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    return cnt;
}

static u64 bench_fill(void)
{
    u64 cnt = 0, t0 = rdtsc();
    for (;;) {
        int i;
        for (i = 0; i < 32; i++) {
            word_t *d = (word_t *)dst;
            int n = 4096 / (int)sizeof(word_t);
            word_t v = 0x1234u;
            while (n--) *d++ = v;
        }
        cnt += 32 * 4;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    return cnt;
}

static u64 bench_fpu(void)
{
    double x = 1.5, y = 2.25, z = 0.75, w = 3.5;
    u64 cnt = 0, t0 = rdtsc();
    for (;;) {
        int i;
        for (i = 0; i < 256; i++) {
            x = x + y;
            x = x * z;
            x = x - w;
            x = x / y;
            if (x > 1e6 || x < -1e6) x = 1.5;
        }
        cnt += 256 * 4;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    sink = (u64)(x < 0 ? -x : x);
    return cnt;
}

/* square root by Newton iteration -- the SDK has no libm */
static double dsqrt(double v)
{
    double g = v * 0.5 + 0.5;
    int i;
    for (i = 0; i < 20; i++) g = 0.5 * (g + v / g);
    return g;
}

static u64 bench_sqrt(void)
{
    double v = 2.0;
    u64 cnt = 0, t0 = rdtsc();
    for (;;) {
        int i;
        for (i = 0; i < 64; i++) {
            v = dsqrt(v + 1.0);
            if (v > 1000000.0) v = 2.0;
        }
        cnt += 64;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    sink = (u64)v;
    return cnt;
}

static u64 bench_sieve(void)
{
    u64 cnt = 0, t0 = rdtsc();
    for (;;) {
        int i, j, primes = 0;
        for (i = 0; i < 65536; i++) sieve[i] = 0;
        for (i = 2; i < 256; i++) {
            if (!sieve[i]) {
                for (j = i * i; j < 65536; j += i) sieve[j] = 1;
            }
        }
        for (i = 2; i < 65536; i++) if (!sieve[i]) primes++;
        sink = (u64)primes;
        cnt++;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    return cnt;
}

static u64 bench_sort(void)
{
    unsigned s = 12345u;
    int i;
    for (i = 0; i < 1024; i++) { s = s * 25173u + 13849u; sortbuf[i] = (unsigned short)(s >> 3); }
    u64 cnt = 0, t0 = rdtsc();
    for (;;) {
        unsigned short *a = sortwork;
        int k;
        for (k = 0; k < 1024; k++) a[k] = sortbuf[k];
        for (k = 1; k < 1024; k++) {
            unsigned short key = a[k];
            int m = k - 1;
            while (m >= 0 && a[m] > key) { a[m + 1] = a[m]; m--; }
            a[m + 1] = key;
        }
        sink = a[0] + a[1023];
        cnt++;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    return cnt;
}

static u64 bench_crc(void)
{
    u32 crc = 0xFFFFFFFFu;
    u64 cnt = 0, t0 = rdtsc();
    for (;;) {
        int i, b;
        for (i = 0; i < 4096; i++) {
            crc ^= src[i];
            for (b = 0; b < 8; b++)
                crc = (crc >> 1) ^ (0xEDB88320u & (u32)(-(int)(crc & 1u)));
        }
        sink = crc;
        cnt += 4;                      /* 4 KB per pass */
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    return cnt;
}

static u64 bench_mat(void)
{
    int i, j, k;
    for (i = 0; i < 1024; i++) { mat_a[i] = (unsigned)(i * 7u + 1u) & 0xFFu; mat_b[i] = (unsigned)(i * 3u + 2u) & 0xFFu; }
    u64 cnt = 0, t0 = rdtsc();
    for (;;) {
        for (i = 0; i < 32; i++) {
            for (j = 0; j < 32; j++) {
                unsigned acc = 0;
                for (k = 0; k < 32; k++) acc += mat_a[i * 32 + k] * mat_b[k * 32 + j];
                mat_c[i * 32 + j] = acc;
            }
        }
        sink = mat_c[0] + mat_c[1023];
        cnt += 32 * 32 * 32;           /* multiply-accumulates */
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    return cnt;
}

/* ------------------------------------------------------------------ */
/* sin/cos without libm: Taylor series, hand range reduction           */
/* ------------------------------------------------------------------ */
#define PI_D 3.14159265358979323846

/* fold an angle into [-pi, pi] by subtracting whole turns */
static double wrap_pi(double x)
{
    while (x > PI_D) x -= 2.0 * PI_D;
    while (x < -PI_D) x += 2.0 * PI_D;
    return x;
}

static double dsin(double x)
{
    double x2 = x * x, term = x, sum = x;
    int i;
    for (i = 1; i <= 9; i++) {
        term = -term * x2 / (double)((2 * i) * (2 * i + 1));
        sum += term;
    }
    return sum;
}

static double dcos(double x)
{
    double x2 = x * x, term = 1.0, sum = 1.0;
    int i;
    for (i = 1; i <= 9; i++) {
        term = -term * x2 / (double)((2 * i - 1) * (2 * i));
        sum += term;
    }
    return sum;
}

/* one unit = one (sin + cos) pair on an angle that always needs reducing */
static u64 bench_sincos(void)
{
    double x = 0.5, acc = 0.0;
    u64 cnt = 0, t0 = rdtsc();
    for (;;) {
        int i;
        for (i = 0; i < 64; i++) {
            x = wrap_pi(x + 12.566370614359172);   /* +4*pi: not in range */
            acc += dsin(x) * dcos(x);
            cnt++;
        }
        if (acc > 1e9 || acc < -1e9) acc = 0.0;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    sink = (u64)(acc < 0 ? -acc : acc);
    return cnt;
}

/* memchr-style scan of 1 MB for 0xFE: never present, so no early exit */
static u64 bench_scan(void)
{
    unsigned char *pb = (unsigned char *)mem_a;
    u64 total = 0, t0;
    u32 i;
    for (i = 0; i < MEMB; i++) pb[i] = 0;
    t0 = rdtsc();
    for (;;) {
        volatile unsigned char *p = (volatile unsigned char *)mem_a;
        u32 k;
        for (k = 0; k < MEMB; k++) {
            if (p[k] == 0xFE) { sink = (u64)k; break; }
        }
        total += (u64)MEMB;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    return total >> 20;                    /* MB/s */
}

/* ------------------------------------------------------------------ */
/* memory bandwidth: one TSC-timed second per block size               */
/* ------------------------------------------------------------------ */
static u64 bench_mfill(u32 bytes)
{
    u32 q = bytes >> 3;
    u64 total = 0, t0 = rdtsc();
    for (;;) {
        volatile u64 *d = mem_a;
        u32 i;
        for (i = 0; i < q; i++) d[i] = 0x0123456789ABCDEFull;
        total += (u64)bytes;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    return total >> 20;
}

static u64 bench_mcopy(u32 bytes)
{
    u32 q = bytes >> 3;
    u64 total = 0, t0 = rdtsc();
    for (;;) {
        volatile u64 *d = mem_b;
        const volatile u64 *s = mem_a;
        u32 i;
        for (i = 0; i < q; i++) d[i] = s[i];
        total += (u64)bytes;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    return total >> 20;
}

static u64 bench_mread(u32 bytes)
{
    u32 q = bytes >> 3;
    u64 total = 0, acc = 0, t0 = rdtsc();
    for (;;) {
        volatile u64 *s = mem_a;
        u32 i;
        for (i = 0; i < q; i++) acc += s[i];
        total += (u64)bytes;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    sink = acc;                            /* keeps the loads real */
    return total >> 20;
}

/* every 64th qword across 1 MB; the rate counts the region traversed */
static u64 bench_strided(void)
{
    u64 total = 0, acc = 0, t0 = rdtsc();
    for (;;) {
        volatile u64 *s = mem_a;
        u32 i;
        for (i = 0; i < MEMQ; i += 64u) acc += s[i];
        total += (u64)MEMB;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    sink = acc;
    return total >> 20;
}

/* u64 -> double with 32-bit chunks: i386 has no __floatundidf under -nostdlib */
static double u64tod(u64 v)
{
    u32 hi = (u32)(v >> 32), lo = (u32)v;
    double d = 0.0;
    int i;
    for (i = 31; i >= 0; i--) d = d * 2.0 + (double)((int)((hi >> i) & 1u));
    for (i = 31; i >= 0; i--) d = d * 2.0 + (double)((int)((lo >> i) & 1u));
    return d;
}

/* Pointer chase: shuffle 0..MEMQ-1 with a deterministic LCG (Fisher-Yates),
 * link that permutation into a single ring over the 1 MB in mem_a, then walk
 * it until one TSC second has gone.  Each hop is a dependent load. */
static void bench_chase(void)
{
    u32 n = MEMQ, i;
    u64 x = 1, hops = 0, idx = 0, t0, t1;

    for (i = 0; i < n; i++) mem_b[i] = (u64)i;
    for (i = n - 1; i > 0; i--) {
        u64 t;
        u32 j;
        x = x * 6364136223846793005ull + 1442695040888963407ull;
        j = (u32)(x >> 33) % (i + 1u);     /* 32-bit modulo: no __umoddi3 */
        t = mem_b[i]; mem_b[i] = mem_b[j]; mem_b[j] = t;
    }
    for (i = 0; i + 1u < n; i++)
        mem_a[(u32)mem_b[i]] = mem_b[i + 1u];
    mem_a[(u32)mem_b[n - 1u]] = mem_b[0];

    t0 = rdtsc();
    for (;;) {
        volatile u64 *ring = mem_a;
        int k;
        for (k = 0; k < 64; k++) idx = ring[idx];
        hops += 64;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    t1 = rdtsc();
    chase_ticks = t1 - t0;
    chase_hops = hops;
    sink = idx;
}

static u64 mem_row_fill(const char *label, u32 bytes)
{
    u64 v = bench_mfill(bytes);
    field(label, v, " MB/s");
    return v;
}

static u64 mem_row_copy(const char *label, u32 bytes)
{
    u64 v = bench_mcopy(bytes);
    field(label, v, " MB/s");
    return v;
}

static u64 mem_row_read(const char *label, u32 bytes)
{
    u64 v = bench_mread(bytes);
    field(label, v, " MB/s");
    return v;
}

/* ------------------------------------------------------------------ */
/* IPC: one fixed-instruction kernel, measured in two clock states     */
/* ------------------------------------------------------------------ */

/* The kernel in ipc_run() is EXACTLY 64 integer instructions, written as
 * inline asm so the count is a property of this source text and not of what
 * -O2 happens to emit for a C expression.  Eight groups of eight, each group
 *   addl $imm,%a   xorl %b,%a   roll $imm,%a   addl %a,%b
 *   subl $imm,%b   xorl %b,%a   rorl $imm,%a   xorl %a,%b
 * and every one of them reads what the previous one wrote, so the 64 form a
 * single dependency chain: the core cannot overlap one block with the next and
 * instructions/s gets a stable numerator.  No memory operands, no branches, no
 * multiplies, no calls -- 64 retired ALU ops per iteration, so the instruction
 * count the row reports is iterations of this block x IPC_INSNS.
 *
 *   instruction budget: 8 groups x 8 instructions = 64
 *
 * Checked against the emitted code (objdump of build\sdk\BENCH64.EXE and
 * BENCH32.EXE): the 64 appear exactly as written -- 64 is what the row counts.
 * Outside them the loop costs 2 instructions on i386 (sub/jne) and 6 on x86-64
 * (gcc keeps the loop-carried values in a separate register pair, so two movs
 * in and two movs out join sub/jne).  The reported rate is therefore ~3% (32-bit)
 * to ~9% (64-bit) below what the core really retired: it under-reports the IPC
 * rather than flattering it. */
#define IPC_INSNS  64
#define IPC_BLOCKS 256                  /* 256 blocks = 16384 insns per TSC read */

/* One TSC-timed second of the kernel; returns the instruction count that ran. */
static u64 ipc_run(void)
{
    u32 a = 0x12345678u, b = 0x9ABCDEF0u;
    u64 iters = 0, t0 = rdtsc();
    for (;;) {
        u32 n = IPC_BLOCKS;
        while (n--) {
            __asm__ __volatile__(
                /* 1..8 */
                "addl $0x1111, %0\n\t"
                "xorl %1, %0\n\t"
                "roll $7, %0\n\t"
                "addl %0, %1\n\t"
                "subl $0x2a2a, %1\n\t"
                "xorl %1, %0\n\t"
                "rorl $13, %0\n\t"
                "xorl %0, %1\n\t"
                /* 9..16 */
                "addl $0x1235, %0\n\t"
                "xorl %1, %0\n\t"
                "roll $5, %0\n\t"
                "addl %0, %1\n\t"
                "subl $0x3b3b, %1\n\t"
                "xorl %1, %0\n\t"
                "rorl $11, %0\n\t"
                "xorl %0, %1\n\t"
                /* 17..24 */
                "addl $0x2468, %0\n\t"
                "xorl %1, %0\n\t"
                "roll $9, %0\n\t"
                "addl %0, %1\n\t"
                "subl $0x4c4c, %1\n\t"
                "xorl %1, %0\n\t"
                "rorl $17, %0\n\t"
                "xorl %0, %1\n\t"
                /* 25..32 */
                "addl $0x3579, %0\n\t"
                "xorl %1, %0\n\t"
                "roll $3, %0\n\t"
                "addl %0, %1\n\t"
                "subl $0x5d5d, %1\n\t"
                "xorl %1, %0\n\t"
                "rorl $19, %0\n\t"
                "xorl %0, %1\n\t"
                /* 33..40 */
                "addl $0x48ac, %0\n\t"
                "xorl %1, %0\n\t"
                "roll $11, %0\n\t"
                "addl %0, %1\n\t"
                "subl $0x6e6e, %1\n\t"
                "xorl %1, %0\n\t"
                "rorl $23, %0\n\t"
                "xorl %0, %1\n\t"
                /* 41..48 */
                "addl $0x5bdf, %0\n\t"
                "xorl %1, %0\n\t"
                "roll $15, %0\n\t"
                "addl %0, %1\n\t"
                "subl $0x7f7f, %1\n\t"
                "xorl %1, %0\n\t"
                "rorl $21, %0\n\t"
                "xorl %0, %1\n\t"
                /* 49..56 */
                "addl $0x6f1e, %0\n\t"
                "xorl %1, %0\n\t"
                "roll $21, %0\n\t"
                "addl %0, %1\n\t"
                "subl $0x8a8a, %1\n\t"
                "xorl %1, %0\n\t"
                "rorl $7, %0\n\t"
                "xorl %0, %1\n\t"
                /* 57..64 */
                "addl $0x7e2d, %0\n\t"
                "xorl %1, %0\n\t"
                "roll $17, %0\n\t"
                "addl %0, %1\n\t"
                "subl $0x9b9b, %1\n\t"
                "xorl %1, %0\n\t"
                "rorl $5, %0\n\t"
                "xorl %0, %1\n\t"
                : "+r"(a), "+r"(b));
        }
        iters += (u64)IPC_BLOCKS;
        if (rdtsc() - t0 >= tsc_per_sec) break;
    }
    sink = ((u64)a << 32) ^ (u64)b;    /* keeps the whole chain real */
    return iters * (u64)IPC_INSNS;
}

/* ~200 ms of near-idle before the light window: a PAUSE-polled TSC spin.  No
 * memory traffic, so the core is free to climb to its highest turbo ratio. */
static void ipc_idle_200ms(void)
{
    u64 span = udiv_small(tsc_per_sec, 5u, (u32 *)0);   /* a fifth of a second */
    u64 t0 = rdtsc();
    if (!span) span = 1;
    while (rdtsc() - t0 < span) __asm__ __volatile__("pause");
}

/* ~3 s of sustained load ahead of the loaded window: the file's own copy, FPU
 * and streaming-read loops, each one TSC second long.  Their numbers go to the
 * sink so nothing is optimised away; what matters here is the heat left behind,
 * which is what pulls the core off its turbo ratio. */
static void ipc_burn_loaded(void)
{
    sink += bench_mcopy(MEMB);      /* 1 s: 1 MB qword copies  */
    sink += bench_fpu();            /* 1 s: FPU add/mul/sub/div */
    sink += bench_mread(MEMB);      /* 1 s: 1 MB streaming read */
}

/* IPC in thousandths = instructions/s / (MHz * 1e6); -1 when the clock is
 * unknown, so the caller prints n/a instead of dividing by zero. */
static int ipc_milli(u64 insns, u32 mhz)
{
    if (!mhz || !insns) return -1;
    return (int)((u64tod(insns) / (u64tod(mhz) * 1000000.0)) * 1000.0 + 0.5);
}

/* one IPC row: three decimals, or n/a when there was no clock to divide by */
static void ipc_row(const char *label, int milli)
{
    if (milli < 0) {
        label_pad(label);
        outs("n/a\n");
        return;
    }
    field_fx3(label, milli, "");
}

/* ------------------------------------------------------------------ */

int uefidos_main(const uefidos_exports *api, const char *args)
{
    u8 yd = 0, mo = 1, dy = 1, hh = 0, mi = 0, ss = 0, cs = 0;
    u64 t0, t1;
    u32 ticks;
    (void)args;

    if (!api || !api->svc) return 1;
    S = api->svc;

    /* Result file name: B<yymmdd>.TXT, the same name AUTOBANC.COM builds. */
    S->get_date(&yd, &mo, &dy);
    S->get_time(&hh, &mi, &ss, &cs);
    {
        int yy = (1980 + (int)yd) % 100;
        fname[0] = 'B';
        fname[1] = (char)('0' + yy / 10);
        fname[2] = (char)('0' + yy % 10);
        fname[3] = (char)('0' + ((int)mo / 10) % 10);
        fname[4] = (char)('0' + (int)mo % 10);
        fname[5] = (char)('0' + ((int)dy / 10) % 10);
        fname[6] = (char)('0' + (int)dy % 10);
        fname[7] = '.';
        fname[8] = 'T';
        fname[9] = 'X';
        fname[10] = 'T';
        fname[11] = 0;
    }
    {
        u16 rc = S->open(fname, DOS_OPEN_RDWR, &fhandle);
        if (rc) rc = S->create(fname, 0, &fhandle);
        if (!rc) {
            u32 pos = 0;
            S->seek(fhandle, 0, DOS_SEEK_END, &pos);
        } else {
            fhandle = 0xFFFF;
        }
    }

    outs("\n");
    outs("========================================================\n");
    outs("BENCH");
    outs(BW);
    outs(".EXE -- native ");
    outs(BW);
    outs("-bit UEFI-DOS application\n");
    field("UEFI-DOS API version", (u64)api->version, "");
    outs("DOS version ..........  ");   /* (minor<<8)|major */
    outu(S->get_version() & 0xFF);
    outc('.');
    outu((S->get_version() >> 8) & 0xFF);
    outs("\n");
    outs("Time ...............  ");
    outu(1980 + (int)yd); outc('-');
    if (mo < 10) outc('0');
    outu(mo); outc('-');
    if (dy < 10) outc('0');
    outu(dy); outc(' ');
    if (hh < 10) outc('0');
    outu(hh); outc(':');
    if (mi < 10) outc('0');
    outu(mi); outc(':');
    if (ss < 10) outc('0');
    outu(ss);
    outs("\n");
    con_flush();
    file_flush();

    /* calibrate TSC against the 55 ms BIOS tick: 30 ticks is 1.65 s, which
     * puts the calibration error under 2% */
    outs("Calibrating the clock .... ");
    con_flush();
    t0 = rdtsc();
    ticks = S->get_ticks();
    while ((u32)(S->get_ticks() - ticks) < 30) { }
    t1 = rdtsc();
    {
        u32 dt = (u32)(S->get_ticks() - ticks);
        u64 per_tick = udiv_small(t1 - t0, dt, (u32 *)0);
        tsc_per_sec = udiv_small(per_tick * 182u, 10u, (u32 *)0);
    }
    outs("done\n");
    field("TSC per second", tsc_per_sec, "");
    outs("--------------------------------------------------------\n");
    outs("One second per test, TSC-timed.\n");

    field("ALU chain (8 ops)", bench_alu(), " /s");
    field("MUL (2 muls/unit)", bench_mul(), " /s");
    field("DIV", bench_div(), " /s");
    field("copy 4 KB (word)", bench_copy(), " KB/s");
    field("fill 4 KB (word)", bench_fill(), " KB/s");
    field("FPU double chain", bench_fpu(), " /s");
    field("DSQRT (Newton)", bench_sqrt(), " /s");
    field("Sieve to 65536", bench_sieve(), " /s");
    field("Insertion sort 1024", bench_sort(), " /s");
    field("CRC32 over 4 KB", bench_crc(), " KB/s");
    field("Matmul 32x32 (MACs)", bench_mat(), " /s");
    field("FPU sin/cos chain", bench_sincos(), " /s");
    field("memchr-style scan", bench_scan(), " MB/s");

    /* ---------------- MEMORY ---------------- */
    outs("--------------------------------------------------------\n");
    outs("MEMORY\n");
    outs("--------------------------------------------------------\n");
    {
        u64 tot = 0;
        tot += mem_row_fill("64 KB fill (qword)", 64u * 1024u);
        tot += mem_row_copy("64 KB copy (qword)", 64u * 1024u);
        tot += mem_row_read("64 KB read (qword)", 64u * 1024u);
        tot += mem_row_fill("256 KB fill (qword)", 256u * 1024u);
        tot += mem_row_copy("256 KB copy (qword)", 256u * 1024u);
        tot += mem_row_read("256 KB read (qword)", 256u * 1024u);
        tot += mem_row_fill("1 MB fill (qword)", MEMB);
        tot += mem_row_copy("1 MB copy (qword)", MEMB);
        tot += mem_row_read("1 MB read (qword)", MEMB);

        bench_chase();
        {
            double ns = 0.0;
            if (tsc_per_sec && chase_hops)
                ns = u64tod(chase_ticks) * 1e9 /
                     (u64tod(tsc_per_sec) * u64tod(chase_hops));
            field_fx("latency 1 MB (ns/hop)", (int)(ns * 10.0 + 0.5), "");
        }
        field("hops/s", chase_hops, "");
        field("strided read (64 qwords)", bench_strided(), " MB/s");
        field("MEMORY TOTAL", tot, " MB/s");
    }

    /* ---------------- IPC ---------------- */
    outs("--------------------------------------------------------\n");
    outs("IPC\n");
    outs("--------------------------------------------------------\n");
    {
        /* IPC = instructions/s / (clock_mhz * 1e6) -- honest only if the clock
         * is read rather than assumed, which is what cpu_info() is for.  The
         * same 64-instruction kernel is timed in two power states: right after
         * the core has been left near-idle (turbo) and right after three
         * seconds of sustained load (power/thermally limited).  The clock is
         * taken at the END of each window, i.e. the clock the core was really
         * running at while the instructions retired. */
        u16 cfam = 0, cmod = 0, cstp = 0;
        u32 base_mhz = 0, cur_mhz = 0;
        i32 ok;

        /* a 1.01 kernel's table ends before cpu_info: do not call past it */
        if (api->version >= DOSAPI_VERSION)
            ok = S->cpu_info(&cfam, &cmod, &cstp, &base_mhz, &cur_mhz);
        else
            ok = -1;

        if (ok != 0 || (!base_mhz && !cur_mhz)) {
            label_pad("IPC");
            outs("unavailable (no MSR access)\n");
        } else {
            u64 ins_l, ins_h;
            u32 mhz_l, mhz_h;
            int ipc_l, ipc_h;

            field("kernel insns/iter", (u64)IPC_INSNS, "");
            field("rated clock", (u64)base_mhz, " MHz");

            /* light: ~200 ms near-idle, then one TSC-timed second */
            outs("IPC light (turbo)\n");
            ipc_idle_200ms();
            ins_l = ipc_run();
            cur_mhz = 0;
            (void)S->cpu_info(&cfam, &cmod, &cstp, &base_mhz, &cur_mhz);
            mhz_l = cur_mhz;
            ipc_l = ipc_milli(ins_l, mhz_l);
            field("instructions/s", ins_l, "");
            field("clock at that moment", (u64)mhz_l, " MHz");
            ipc_row("IPC", ipc_l);

            /* loaded: three seconds of sustained load, then the same window */
            outs("IPC loaded (sustained)\n");
            ipc_burn_loaded();
            ins_h = ipc_run();
            cur_mhz = 0;
            (void)S->cpu_info(&cfam, &cmod, &cstp, &base_mhz, &cur_mhz);
            mhz_h = cur_mhz;
            ipc_h = ipc_milli(ins_h, mhz_h);
            field("instructions/s", ins_h, "");
            field("clock at that moment", (u64)mhz_h, " MHz");
            ipc_row("IPC", ipc_h);

            /* the whole point in one number: 1.000 means the work per cycle
             * did not move when the clock did */
            if (ipc_l > 0 && ipc_h > 0)
                field_fx3("IPC drift (loaded/light)",
                          (int)((u64tod((u64)ipc_h) / u64tod((u64)ipc_l)) * 1000.0 + 0.5), "");
            else
                ipc_row("IPC drift (loaded/light)", -1);
        }
    }

    if (fhandle != 0xFFFF) {
        u16 rc;
        file_flush();
        rc = S->close(fhandle);
        (void)rc;
        fhandle = 0xFFFF;
        outs("--------------------------------------------------------\n");
        outs("Appended to ");
        outs(fname);
        outs("\n");
    } else {
        outs("(no result file: the volume is read-only)\n");
    }
    con_flush();

    return 0;
}
