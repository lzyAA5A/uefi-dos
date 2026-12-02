/* winbench.c -- WINBENCH 1.0: native Windows performance probe.
 *
 * The native counterpart of tools/autobanch.asm (AUTOBANCH, the 16-bit DOS
 * benchmark that UEFI-DOS runs).  It uses the SAME test definitions, the SAME
 * counting rule (count += <unit> once per batch, exactly like the DOS
 * BENCH/BENCHDONE pair) and the SAME table layout, so a WINBENCH report and an
 * AUTOBANCH report from the same machine can be read side by side.
 *
 * Clock: QueryPerformanceCounter.  Every test first runs a discarded 0.25 s
 * warm-up (so turbo/thermal state settles after the previous test changed the
 * instruction mix), then a measured window of 1.000 s.  The figure printed is
 * therefore a per-second rate, not a per-window count.
 *
 * Build (MinGW-w64, no third-party code, kernel32 only):
 *   C:\msys64\mingw64\bin\gcc.exe -m64 -O2 -std=gnu11 -Wall -Wextra \
 *       tools\winbench.c -o build\WINBENCH.exe
 */

#define _WIN32_WINNT 0x0601
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <intrin.h>

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* ---- tuning ---------------------------------------------------------------
 * BATCH = inner iterations between two QueryPerformanceCounter reads;
 * COUNT = the value added to the counter per batch.  BATCH/COUNT is the same
 * ratio the DOS version uses (it adds BENCHDONE's unit after every "inner"
 * bodies), so both programs print the same physical quantity.  BATCH is only
 * grown so that one batch lasts several microseconds and the clock read costs
 * well under 1 % of the run. */
#define ALU_BATCH   2048u   /* 8-op chain passes   */
#define ALU_COUNT   16384u  /* 2048 passes x 8 ops */
#define MUL_BATCH   4096u   /* units (2 muls each) */
#define MUL_COUNT   8192u   /* 4096 units x 2 muls */
#define DIV_BATCH   512u
#define DIV_COUNT   512u    /* 1 division per unit */
#define COPY_BATCH  64u
#define COPY_COUNT  256u    /* 64 units x 4 KB     */
#define FILL_BATCH  64u
#define FILL_COUNT  256u    /* 64 units x 4 KB     */
#define READ_BATCH  16u
#define READ_COUNT  64u     /* 16 units x 4 KB     */
#define SYS_BATCH   128u
#define SYS_COUNT   128u    /* 1 system call/unit  */
#define FPU_BATCH   256u
#define FPU_COUNT   256u    /* 1 six-op chain/unit */
#define SQRT_BATCH  256u
#define SQRT_COUNT  256u    /* 1 sqrt per unit     */
#define SIEVE_BATCH  1u
#define SIEVE_COUNT  1u     /* 1 full pass         */
#define SORT_BATCH   1u
#define SORT_COUNT   1u     /* 1 full sort         */
#define CRC_BATCH    1u
#define CRC_COUNT    1u     /* 1 KB per pass       */
#define MAT_BATCH    8u
#define MAT_COUNT    8u     /* 1 matmul per unit   */

#define WARMUP_SEC  0.25
#define MEASURE_SEC 1.00

#define RULE_LEN    66
#define FILE_RULE_LEN 60

#define SIEVE_N     4096u
#define SIEVE_ROOT  64u
#define SORT_N      256u
#define MAT_N       8u

static const char k_banner[] = "WINBENCH 1.0 -- native Windows performance probe (same standard as AUTOBANCH)";
static const char k_header[] = "== WINBENCH (native Windows, same standard as AUTOBANCH) ==";

/* ---- output plumbing ------------------------------------------------------
 * Everything that goes to the console is also collected in g_report, which is
 * what ends up between the "=" rules of B<yymmdd>.TXT.  The two stay identical
 * because there is exactly one place that emits a line. */

#define REPORT_CAP 8192u

static char   g_report[REPORT_CAP];
static size_t g_report_len;

static void out_line(const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n >= sizeof tmp)
        n = (int)sizeof tmp - 1;

    fputs(tmp, stdout);
    fputc('\n', stdout);

    if (g_report_len + (size_t)n + 1u <= REPORT_CAP) {
        memcpy(g_report + g_report_len, tmp, (size_t)n);
        g_report_len += (size_t)n;
        g_report[g_report_len] = '\n';
        g_report_len++;
    }
}

/* fmt_u64: decimal with thousands separators ("1,234,567") into out[cap]. */
static void fmt_u64(uint64_t v, char *out, size_t cap)
{
    char d[32];
    size_t n = 0;
    size_t o = 0;

    if (cap == 0u)
        return;
    do {
        d[n] = (char)('0' + (int)(v % 10u));
        n++;
        v /= 10u;
    } while (v != 0u && n < sizeof d);

    while (n > 0u) {
        n--;
        if (o + 1u >= cap)
            break;
        out[o] = d[n];
        o++;
        if (n > 0u && (n % 3u) == 0u) {
            if (o + 1u >= cap)
                break;
            out[o] = ',';
            o++;
        }
    }
    out[o] = '\0';
}

static void out_row(const char *label, uint64_t value, const char *suffix)
{
    char num[32];

    fmt_u64(value, num, sizeof num);
    out_line("%-35s: %14s%s", label, num, suffix);
}

/* ---- clock ---------------------------------------------------------------- */

static double g_qpf = 1.0;      /* QPC ticks per second */

static double qpc_sec(void)
{
    LARGE_INTEGER c;

    if (!QueryPerformanceCounter(&c))
        return 0.0;
    return (double)c.QuadPart / g_qpf;
}

/* ---- environment probes --------------------------------------------------- */

typedef struct wb_osversioninfo {
    ULONG dwOSVersionInfoSize;
    ULONG dwMajorVersion;
    ULONG dwMinorVersion;
    ULONG dwBuildNumber;
    ULONG dwPlatformId;
    WCHAR szCSDVersion[128];
} WB_OSVI;

typedef LONG (WINAPI *PFN_RtlGetVersion)(WB_OSVI *);

static int cpu_brand(char *out, size_t cap)
{
    int regs[4];
    char raw[48];
    unsigned leaf;
    size_t start = 0;
    size_t end = 48u;
    size_t n;

    if (cap == 0u)
        return 0;
    out[0] = '\0';

    __cpuid(regs, (int)0x80000000);
    if ((unsigned)regs[0] < 0x80000004u)
        return 0;

    for (leaf = 0x80000002u; leaf <= 0x80000004u; leaf++) {
        unsigned char *p = (unsigned char *)(void *)raw + (leaf - 0x80000002u) * 16u;

        __cpuid(regs, (int)leaf);
        memcpy(p + 0, &regs[0], 4u);
        memcpy(p + 4, &regs[1], 4u);
        memcpy(p + 8, &regs[2], 4u);
        memcpy(p + 12, &regs[3], 4u);
    }

    while (start < end && (raw[start] == ' ' || raw[start] == '\0'))
        start++;
    while (end > start && (raw[end - 1u] == ' ' || raw[end - 1u] == '\0'))
        end--;
    n = end - start;
    if (n >= cap)
        n = cap - 1u;
    memcpy(out, raw + start, n);
    out[n] = '\0';
    return out[0] != '\0';
}

static void cpu_family_model(char *out, size_t cap)
{
    int regs[4];
    unsigned eax;
    unsigned base_family, base_model, stepping, ext_family, ext_model;
    unsigned family, model;

    if (cap == 0u)
        return;
    out[0] = '\0';

    __cpuid(regs, 1);
    eax = (unsigned)regs[0];
    stepping    =  eax        & 0x0Fu;
    base_model  = (eax >> 4)  & 0x0Fu;
    base_family = (eax >> 8)  & 0x0Fu;
    ext_model   = (eax >> 16) & 0x0Fu;
    ext_family  = (eax >> 20) & 0xFFu;

    family = base_family;
    model  = base_model;
    if (base_family == 0x0Fu)
        family = base_family + ext_family;
    if (base_family == 0x06u || base_family == 0x0Fu)
        model = base_model + (ext_model << 4);

    snprintf(out, cap, "f%u m%u s%u", family, model, stepping);
}

/* measure_tsc_mhz: __rdtsc against QueryPerformanceCounter over ~200 ms. */
static double measure_tsc_mhz(void)
{
    uint64_t c0, c1;
    double t0, t1;

    t0 = qpc_sec();
    c0 = __rdtsc();
    do {
        t1 = qpc_sec();
    } while (t1 - t0 < 0.2);
    c1 = __rdtsc();

    if (t1 <= t0)
        return 0.0;
    return (double)(c1 - c0) / (t1 - t0) / 1e6;
}

static unsigned long long total_ram_mb(void)
{
    MEMORYSTATUSEX ms;

    ZeroMemory(&ms, sizeof ms);
    ms.dwLength = (DWORD)sizeof ms;
    if (!GlobalMemoryStatusEx(&ms))
        return 0u;
    return (unsigned long long)(ms.ullTotalPhys >> 20);
}

/* os_build: real build number through ntdll!RtlGetVersion (GetVersionExW is
 * shimmed and GetVersion() lies on Windows 8.1+).  0 = could not ask. */
static int os_build(DWORD *out)
{
    union {
        FARPROC raw;
        PFN_RtlGetVersion typed;
    } u;
    HMODULE nt;
    WB_OSVI vi;

    nt = GetModuleHandleW(L"ntdll.dll");
    if (nt == NULL)
        return 0;
    u.raw = GetProcAddress(nt, "RtlGetVersion");
    if (u.raw == NULL)
        return 0;

    ZeroMemory(&vi, sizeof vi);
    vi.dwOSVersionInfoSize = (ULONG)sizeof vi;
    if (u.typed(&vi) != 0)
        return 0;

    *out = vi.dwBuildNumber;
    return 1;
}

/* temp_probe: package temperature in tenths of a degree C from the ACPI
 * thermal zone, without admin rights and without a driver.  A hidden child
 * prints tenths of a Kelvin on stdout, which is captured through an anonymous
 * pipe and converted.  Bounded to 5 s; 0 = not obtainable. */
static int temp_probe(long *out_c10)
{
    static const wchar_t k_cmd[] =
        L"powershell -NoProfile -Command \"try{(Get-CimInstance -Namespace root/wmi "
        L"-ClassName MSAcpi_ThermalZoneTemperature -ErrorAction Stop | "
        L"Select-Object -First 1).CurrentTemperature}catch{'n/a'}\"";

    SECURITY_ATTRIBUTES sa;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE rd = INVALID_HANDLE_VALUE;
    HANDLE wr = INVALID_HANDLE_VALUE;
    HANDLE nul_in = INVALID_HANDLE_VALUE;
    HANDLE nul_err = INVALID_HANDLE_VALUE;
    wchar_t cmd[512];
    char buf[128];
    size_t len = 0;
    size_t cmd_chars;
    int ok = 0;

    *out_c10 = 0;

    cmd_chars = wcslen(k_cmd) + 1u;
    if (cmd_chars > (sizeof cmd / sizeof cmd[0]))
        return 0;
    memcpy(cmd, k_cmd, cmd_chars * sizeof(wchar_t));

    ZeroMemory(&sa, sizeof sa);
    sa.nLength = (DWORD)sizeof sa;
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&rd, &wr, &sa, 0))
        goto cleanup;
    if (!SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0))
        goto cleanup;

    /* stdin and stderr go to NUL so the pipe carries stdout only -- no
     * interleaved warning text can corrupt the number. */
    nul_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         &sa, OPEN_EXISTING, 0, NULL);
    if (nul_in == INVALID_HANDLE_VALUE)
        goto cleanup;
    nul_err = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          &sa, OPEN_EXISTING, 0, NULL);
    if (nul_err == INVALID_HANDLE_VALUE)
        goto cleanup;

    ZeroMemory(&si, sizeof si);
    si.cb = (DWORD)sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nul_in;
    si.hStdOutput = wr;
    si.hStdError = nul_err;

    ZeroMemory(&pi, sizeof pi);
    if (!CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL,
                        &si, &pi))
        goto cleanup;

    CloseHandle(wr);
    wr = INVALID_HANDLE_VALUE;

    if (WaitForSingleObject(pi.hProcess, 5000u) != WAIT_OBJECT_0) {
        (void)TerminateProcess(pi.hProcess, 1u);
        (void)WaitForSingleObject(pi.hProcess, 1000u);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        goto cleanup;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    /* The child has exited, so every byte it wrote is already buffered; peek
     * first so this can never block on a pipe someone else still holds. */
    for (;;) {
        DWORD avail = 0;
        DWORD want;
        DWORD got = 0;

        if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL))
            break;
        if (avail == 0)
            break;
        want = (DWORD)(sizeof buf - 1u - len);
        if (want == 0)
            break;
        if (avail < want)
            want = avail;
        if (!ReadFile(rd, buf + len, want, &got, NULL))
            break;
        if (got == 0)
            break;
        len += (size_t)got;
    }
    buf[len] = '\0';

    {
        char *endp = NULL;
        long kelvin10;
        long c10;
        long a;
        long b;

        kelvin10 = strtol(buf, &endp, 10);
        if (endp == buf)
            goto cleanup;               /* "n/a" or an error message */

        /* The ACPI property is degrees Kelvin in tenths (3182 = 318.2 K), so
         * tenths-of-Celsius is k10 - 2731.  The 27315 spelling applies when the
         * value arrives scaled by ten more; accept whichever lands inside the
         * sane range, and reject anything else outright. */
        a = kelvin10 - 27315L;
        b = kelvin10 - 2731L;
        if (a >= -400L && a <= 1500L)
            c10 = a;
        else if (b >= -400L && b <= 1500L)
            c10 = b;
        else
            goto cleanup;
        *out_c10 = c10;
        ok = 1;
    }

cleanup:
    if (wr != INVALID_HANDLE_VALUE)
        CloseHandle(wr);
    if (rd != INVALID_HANDLE_VALUE)
        CloseHandle(rd);
    if (nul_in != INVALID_HANDLE_VALUE)
        CloseHandle(nul_in);
    if (nul_err != INVALID_HANDLE_VALUE)
        CloseHandle(nul_err);
    return ok;
}

/* ---- test state ----------------------------------------------------------- */

/* g_sink: nothing may be optimised away.  Every test folds its result here and
 * the value is never read, which is the whole point. */
static volatile uint64_t g_sink;

static uint32_t g_block[1024];          /* one 4 KB block: read + CRC source */
static unsigned char g_buf_a[4096];     /* copy source                      */
static unsigned char g_buf_b[4096];     /* copy/fill destination            */

/* Volatile pointer objects: the compiler may not prove what they point at, so
 * a copy, a fill or a memcpy through them has to happen for real. */
static unsigned char *volatile g_p_src = g_buf_a;
static unsigned char *volatile g_p_dst = g_buf_b;

static volatile double g_fp_shared = 1.5;   /* x87 chain carrier */
static volatile double g_fp_sqrt   = 4.0;   /* sqrt carrier      */

static unsigned char  g_sieve[SIEVE_N];
static int16_t        g_sort_tmpl[SORT_N];
static int16_t        g_sort_arr[SORT_N];
static int16_t       *volatile g_sort_src = g_sort_tmpl;

static int16_t g_mat_a[MAT_N * MAT_N];
static int16_t g_mat_b[MAT_N * MAT_N];
static int16_t g_mat_c[MAT_N * MAT_N];
static int16_t *volatile g_mp_a = g_mat_a;
static int16_t *volatile g_mp_b = g_mat_b;
static int16_t *volatile g_mp_c = g_mat_c;

static HANDLE g_disk = INVALID_HANDLE_VALUE;
static unsigned char g_disk_buf[64u * 1024u];

static void data_init(void)
{
    uint32_t s = 0x12345678u;
    uint16_t x = 0x1234u;
    unsigned i;

    for (i = 0; i < 1024u; i++) {
        s = s * 1664525u + 1013904223u;
        g_block[i] = s;
    }
    for (i = 0; i < 4096u; i++)
        g_buf_a[i] = (unsigned char)(i & 0xFFu);

    /* 16-bit LCG, exactly the DOS generator: x = x*25173 + 13849, seed 0x1234 */
    for (i = 0; i < SORT_N; i++) {
        x = (uint16_t)((uint32_t)x * 25173u + 13849u);
        g_sort_tmpl[i] = (int16_t)x;
    }
    for (i = 0; i < MAT_N * MAT_N; i++) {
        g_mat_a[i] = (int16_t)((i % 7u) + 1u);
        g_mat_b[i] = (int16_t)((i % 5u) + 1u);
        g_mat_c[i] = 0;
    }
}

/* ---- tests ----------------------------------------------------------------
 * Each returns the number of units completed in `seconds`, with the same unit
 * weights AUTOBANCH uses, so the printed per-second figure is the same
 * physical quantity on both. */

typedef uint64_t (*test_fn)(double seconds);

/* 1: 8-instruction integer chain on one variable -> ALU ops. */
static uint64_t test_alu(double seconds)
{
    uint32_t v = 0x12345678u;
    uint64_t units = 0;
    double deadline = qpc_sec() + seconds;

    do {
        unsigned i;

        for (i = 0; i < ALU_BATCH; i++) {
            v += 1u;                       /* add */
            v ^= 0x9E3779B9u;              /* xor */
            v = (v << 5) | (v >> 27);      /* rol */
            v -= 3u;                       /* sub */
            v += 7u;                       /* add */
            v ^= 0x01010101u;              /* xor */
            v = (v >> 13) | (v << 19);     /* rol */
            v -= 11u;                      /* sub */
        }
        units += ALU_COUNT;
    } while (qpc_sec() < deadline);

    g_sink += v;
    return units;
}

/* 2: two independent 32-bit multiplies per unit. */
static uint64_t test_mul(double seconds)
{
    uint32_t a = 3u;
    uint32_t b = 5u;
    uint64_t units = 0;
    double deadline = qpc_sec() + seconds;

    do {
        unsigned i;

        for (i = 0; i < MUL_BATCH; i++) {
            a = a * 2654435761u;
            b = b * 40503u;
            a ^= b;
        }
        units += MUL_COUNT;
    } while (qpc_sec() < deadline);

    g_sink += a;
    g_sink += b;
    return units;
}

/* 3: one 32-bit division per unit, divisor guarded non-zero. */
static uint64_t test_div(double seconds)
{
    uint32_t v = 1u;
    uint32_t acc = 0;
    uint64_t units = 0;
    double deadline = qpc_sec() + seconds;

    do {
        unsigned i;

        for (i = 0; i < DIV_BATCH; i++) {
            uint32_t num;
            uint32_t den;

            v += 1u;
            num = 1000000u + (v & 0xFFu);
            den = (v & 0xFFFFu) | 1u;      /* never zero */
            acc += num / den;
        }
        units += DIV_COUNT;
    } while (qpc_sec() < deadline);

    g_sink += acc;
    return units;
}

/* 4: 4 KB copy per unit -> KB/s. */
static uint64_t test_copy(double seconds)
{
    uint64_t units = 0;
    double deadline = qpc_sec() + seconds;

    do {
        unsigned i;

        for (i = 0; i < COPY_BATCH; i++)
            memcpy(g_p_dst, g_p_src, 4096u);
        units += COPY_COUNT;
    } while (qpc_sec() < deadline);

    return units;
}

/* 5: 4 KB fill per unit -> KB/s. */
static uint64_t test_fill(double seconds)
{
    uint64_t units = 0;
    unsigned char pat = 0;
    double deadline = qpc_sec() + seconds;

    do {
        unsigned i;

        for (i = 0; i < FILL_BATCH; i++) {
            pat = (unsigned char)(pat + 1u);
            memset(g_p_dst, (int)pat, 4096u);
        }
        units += FILL_COUNT;
    } while (qpc_sec() < deadline);

    return units;
}

/* 6: read 4 KB (sum the 1024 u32 words) per unit -> KB/s. */
static uint64_t test_read(double seconds)
{
    volatile uint32_t *p = g_block;
    uint32_t sum = 0;
    uint64_t units = 0;
    double deadline = qpc_sec() + seconds;

    do {
        unsigned i;

        for (i = 0; i < READ_BATCH; i++) {
            uint32_t s = 0;
            unsigned k;

            for (k = 0; k < 1024u; k++)
                s += p[k];
            sum += s;
        }
        units += READ_COUNT;
    } while (qpc_sec() < deadline);

    g_sink += sum;
    return units;
}

/* 7: one GetTickCount64() per unit -- the native counterpart of INT 21h. */
static uint64_t test_syscall(double seconds)
{
    uint64_t units = 0;
    uint64_t acc = 0;
    double deadline = qpc_sec() + seconds;

    do {
        unsigned i;

        for (i = 0; i < SYS_BATCH; i++)
            acc += GetTickCount64();
        units += SYS_COUNT;
    } while (qpc_sec() < deadline);

    g_sink += acc;
    return units;
}

/* 8: one 64 KB read per unit -> KB/s. */
static uint64_t test_disk(double seconds)
{
    uint64_t units = 0;
    double deadline = qpc_sec() + seconds;
    DWORD got = 0;

    do {
        got = 0;
        (void)SetFilePointer(g_disk, 0, NULL, FILE_BEGIN);
        if (!ReadFile(g_disk, g_disk_buf, (DWORD)sizeof g_disk_buf, &got, NULL))
            break;
        units += 64u;                      /* 64 KB per unit */
    } while (qpc_sec() < deadline);

    g_sink += got;
    return units;
}

/* 9: six chained double ops (add/mul/sub/div/add/mul) per unit. */
static uint64_t test_fpu(double seconds)
{
    double x = g_fp_shared;
    uint64_t units = 0;
    double deadline = qpc_sec() + seconds;

    do {
        unsigned i;

        for (i = 0; i < FPU_BATCH; i++) {
            x = x + 2.25;                  /* add */
            x = x * 0.75;                  /* mul */
            x = x - 2.25;                  /* sub */
            x = x / 3.5;                   /* div */
            x = x + 0.75;                  /* add */
            x = x * 2.25;                  /* mul */
        }
        units += FPU_COUNT;
    } while (qpc_sec() < deadline);

    g_fp_shared = x;
    return units;
}

/* 10: one sqrt() per unit. */
static uint64_t test_sqrt(double seconds)
{
    double x = g_fp_sqrt;
    uint64_t units = 0;
    double deadline = qpc_sec() + seconds;

    do {
        unsigned i;

        for (i = 0; i < SQRT_BATCH; i++)
            x = sqrt(x + 1.0);
        units += SQRT_COUNT;
    } while (qpc_sec() < deadline);

    g_fp_sqrt = x;
    return units;
}

/* 11: full sieve of Eratosthenes over 4096, one pass per unit. */
static uint64_t test_sieve(double seconds)
{
    volatile unsigned char *buf = g_sieve;
    uint64_t units = 0;
    double deadline = qpc_sec() + seconds;

    do {
        unsigned i;

        for (i = 0; i < SIEVE_BATCH; i++) {
            unsigned p;
            unsigned count = 0;
            unsigned k;

            memset(g_sieve, 0, sizeof g_sieve);
            for (p = 2u; p <= SIEVE_ROOT; p++) {
                unsigned m;

                if (buf[p] != 0u)
                    continue;
                for (m = p * p; m < SIEVE_N; m += p)
                    buf[m] = 1u;
            }
            for (k = 2u; k < SIEVE_N; k++) {
                if (buf[k] == 0u)
                    count++;
            }
            g_sink += count;
        }
        units += SIEVE_COUNT;
    } while (qpc_sec() < deadline);

    return units;
}

/* 12: insertion sort of 256 int16 values, one sort per unit. */
static uint64_t test_sort(double seconds)
{
    uint64_t units = 0;
    double deadline = qpc_sec() + seconds;

    do {
        unsigned i;

        for (i = 0; i < SORT_BATCH; i++) {
            unsigned k;

            memcpy(g_sort_arr, g_sort_src, sizeof g_sort_arr);
            for (k = 1u; k < SORT_N; k++) {
                int16_t key = g_sort_arr[k];
                unsigned j = k;

                while (j > 0u && g_sort_arr[j - 1u] > key) {
                    g_sort_arr[j] = g_sort_arr[j - 1u];
                    j--;
                }
                g_sort_arr[j] = key;
            }
            g_sink += (uint16_t)g_sort_arr[0];
        }
        units += SORT_COUNT;
    } while (qpc_sec() < deadline);

    return units;
}

/* 13: CRC16-CCITT (poly 0x1021, init 0xFFFF) over 1 KB, one pass per unit. */
static uint64_t test_crc(double seconds)
{
    const volatile unsigned char *p = (const volatile unsigned char *)(const void *)g_block;
    uint64_t units = 0;
    uint32_t acc = 0;
    double deadline = qpc_sec() + seconds;

    do {
        unsigned i;

        for (i = 0; i < CRC_BATCH; i++) {
            uint16_t crc = 0xFFFFu;
            unsigned k;

            for (k = 0u; k < 1024u; k++) {
                unsigned b;

                crc ^= (uint16_t)((uint16_t)p[k] << 8);
                for (b = 0u; b < 8u; b++) {
                    if ((crc & 0x8000u) != 0u)
                        crc = (uint16_t)((crc << 1) ^ 0x1021u);
                    else
                        crc = (uint16_t)(crc << 1);
                }
            }
            acc += crc;
        }
        units += CRC_COUNT;
    } while (qpc_sec() < deadline);

    g_sink += acc;
    return units;
}

/* 14: 8x8 int16 matrix multiply, one matmul per unit. */
static uint64_t test_matmul(double seconds)
{
    uint64_t units = 0;
    double deadline = qpc_sec() + seconds;

    do {
        unsigned i;

        for (i = 0; i < MAT_BATCH; i++) {
            const int16_t *pa = g_mp_a;
            const int16_t *pb = g_mp_b;
            int16_t *pc = g_mp_c;
            unsigned r, c, k;

            for (r = 0; r < MAT_N; r++) {
                for (c = 0; c < MAT_N; c++) {
                    int32_t acc = 0;

                    for (k = 0; k < MAT_N; k++)
                        acc += (int32_t)pa[r * MAT_N + k] * (int32_t)pb[k * MAT_N + c];
                    pc[r * MAT_N + c] = (int16_t)acc;
                }
            }
            g_sink += (uint16_t)pc[0];
        }
        units += MAT_COUNT;
    } while (qpc_sec() < deadline);

    return units;
}

/* ---- disk helper ---------------------------------------------------------- */

static int disk_begin(void)
{
    static const char k_name[] = "WBENCH.TMP";
    unsigned char chunk[1024];
    HANDLE h;
    DWORD wrote = 0;
    unsigned i;

    memset(chunk, 0xA5, sizeof chunk);
    h = CreateFileA(k_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;

    for (i = 0; i < 64u; i++) {
        if (!WriteFile(h, chunk, (DWORD)sizeof chunk, &wrote, NULL) ||
            wrote != (DWORD)sizeof chunk) {
            CloseHandle(h);
            (void)DeleteFileA(k_name);
            return 0;
        }
    }
    CloseHandle(h);

    g_disk = CreateFileA(k_name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_disk == INVALID_HANDLE_VALUE) {
        (void)DeleteFileA(k_name);
        return 0;
    }
    return 1;
}

static void disk_end(void)
{
    if (g_disk != INVALID_HANDLE_VALUE) {
        CloseHandle(g_disk);
        g_disk = INVALID_HANDLE_VALUE;
    }
    (void)DeleteFileA("WBENCH.TMP");
}

/* ---- report file ---------------------------------------------------------- */

static int write_all(HANDLE h, const void *p, size_t n)
{
    const char *q = (const char *)p;

    while (n > 0u) {
        DWORD want = (n > 65536u) ? 65536u : (DWORD)n;
        DWORD got = 0;

        if (!WriteFile(h, q, want, &got, NULL) || got == 0)
            return 0;
        q += got;
        n -= got;
    }
    return 1;
}

/* write_report: append the whole section to B<yymmdd>.TXT in the current
 * directory.  CRLF and ASCII only, one "=" rule above and below. */
static int write_report(char *name_out, size_t name_cap)
{
    SYSTEMTIME st;
    char path[64];
    char rule[FILE_RULE_LEN + 1u];
    HANDLE h;
    int ok = 1;
    size_t i;
    size_t start;

    if (name_cap == 0u)
        return 0;
    name_out[0] = '\0';

    GetLocalTime(&st);
    snprintf(path, sizeof path, "B%02u%02u%02u.TXT",
             (unsigned)(st.wYear % 100u), (unsigned)st.wMonth, (unsigned)st.wDay);

    h = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;

    memset(rule, '=', FILE_RULE_LEN);
    rule[FILE_RULE_LEN] = '\0';

    ok = write_all(h, rule, FILE_RULE_LEN) &&
         write_all(h, "\r\n", 2u) &&
         write_all(h, k_header, strlen(k_header)) &&
         write_all(h, "\r\n", 2u);

    start = 0;
    for (i = 0; ok && i < g_report_len; i++) {
        if (g_report[i] == '\n') {
            ok = write_all(h, g_report + start, i - start) &&
                 write_all(h, "\r\n", 2u);
            start = i + 1u;
        }
    }
    if (ok && start < g_report_len) {
        ok = write_all(h, g_report + start, g_report_len - start) &&
             write_all(h, "\r\n", 2u);
    }

    if (ok)
        ok = write_all(h, rule, FILE_RULE_LEN) && write_all(h, "\r\n", 2u);

    CloseHandle(h);

    if (ok) {
        size_t n = strlen(path);

        if (n >= name_cap)
            n = name_cap - 1u;
        memcpy(name_out, path, n);
        name_out[n] = '\0';
    }
    return ok;
}

/* ---- driver --------------------------------------------------------------- */

static uint64_t do_test(test_fn fn)
{
    (void)fn(WARMUP_SEC);      /* warm-up: discarded */
    return fn(MEASURE_SEC);
}

int main(void)
{
    LARGE_INTEGER freq;
    char brand[64];
    char fam[48];
    char osline[64];
    char report_name[64];
    double mhz;
    unsigned long long ram_mb;
    DWORD build = 0;
    long temp_c10 = 0;
    int have_temp;
    uint64_t total = 0;
    uint64_t t_start;
    uint64_t v;

    t_start = GetTickCount64();

    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) {
        printf("WINBENCH: QueryPerformanceCounter is unavailable; cannot measure.\n");
        return 1;
    }
    g_qpf = (double)freq.QuadPart;

    data_init();

    out_line("%s", k_banner);

    if (!cpu_brand(brand, sizeof brand))
        memcpy(brand, "unknown", sizeof "unknown");
    out_line("%-6s : %s", "CPU", brand);

    cpu_family_model(fam, sizeof fam);
    out_line("%-6s : %s", "FAMILY", fam);

    mhz = measure_tsc_mhz();
    out_line("%-6s : %.1f", "MHz", mhz);

    ram_mb = total_ram_mb();
    out_line("%-6s : %llu", "RAM", ram_mb);

    if (os_build(&build))
        snprintf(osline, sizeof osline, "Windows (build %lu)", (unsigned long)build);
    else
        memcpy(osline, "unknown", sizeof "unknown");
    out_line("%-6s : %s", "OS", osline);

    have_temp = temp_probe(&temp_c10);
    if (have_temp)
        out_line("%-6s : %ld", "TEMP", temp_c10);
    else
        out_line("%-6s : %s", "TEMP", "n/a");

    {
        char rule[RULE_LEN + 1u];

        memset(rule, '-', RULE_LEN);
        rule[RULE_LEN] = '\0';
        out_line("%s", rule);
    }

    v = do_test(test_alu);
    out_row("ALU chain (8 ops)", v, " /s");
    total += v;

    v = do_test(test_mul);
    out_row("MUL x2", v, " /s");
    total += v;

    v = do_test(test_div);
    out_row("DIV", v, " /s");
    total += v;

    v = do_test(test_copy);
    out_row("4 KB copy (movs)", v, " KB/s");
    total += v;

    v = do_test(test_fill);
    out_row("4 KB fill (stos)", v, " KB/s");
    total += v;

    v = do_test(test_read);
    out_row("4 KB read (lods)", v, " KB/s");
    total += v;

    v = do_test(test_syscall);
    out_row("syscall dispatch (GetTickCount64)", v, " /s");
    total += v;

    if (disk_begin()) {
        v = do_test(test_disk);
        out_row("disk read 64 KB", v, " KB/s");
        total += v;
        disk_end();
    } else {
        out_line("%-35s: skipped (cannot create temp file)", "disk read 64 KB");
    }

    v = do_test(test_fpu);
    out_row("x87 chain (6 ops)", v, " /s");
    total += v;

    v = do_test(test_sqrt);
    out_row("SQRT (double)", v, " /s");
    total += v;

    v = do_test(test_sieve);
    out_row("sieve to 4096", v, " /s");
    total += v;

    v = do_test(test_sort);
    out_row("sort 256 (insertion)", v, " /s");
    total += v;

    v = do_test(test_crc);
    out_row("CRC16-CCITT 1 KB", v, " /s");
    total += v;

    v = do_test(test_matmul);
    out_row("8x8 matmul (int16)", v, " /s");
    total += v;

    out_row("TOTAL SUMMED RATE", total, "");

    if (have_temp) {
        long t2 = 0;

        if (temp_probe(&t2))
            out_line("%-6s : %ld", "TEMP", t2);
        else
            out_line("%-6s : %s", "TEMP", "n/a");
    } else {
        out_line("%-6s : %s", "TEMP", "n/a");
    }

    out_line("elapsed: %llu ms", (unsigned long long)(GetTickCount64() - t_start));

    if (write_report(report_name, sizeof report_name))
        out_line("Results saved to %s", report_name);
    else
        out_line("Results file ....... cannot write; console only");

    fflush(stdout);
    return 0;
}
