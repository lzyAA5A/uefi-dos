/*
 * UEFI-DOS -- freestanding C++11 support runtime (no exceptions, no RTTI).
 *
 * A native app is a PE image executed by the loader with no CRT at all, so every
 * compiler-generated dependency has to exist here:
 *
 *   - operator new / new[] / delete / delete[] (the standard forms, so a class
 *     can be heap allocated with no libstdc++),
 *   - atexit / __cxa_atexit / __cxa_finalize (a static object's destructor is
 *     registered by its constructor),
 *   - __cxa_pure_virtual (a pure virtual call is a bug; report and stop),
 *   - memcpy / memmove / memset / memcmp / strlen (gcc emits calls to them even
 *     in freestanding mode -- a struct assignment becomes memcpy),
 *   - __cxa_guard_acquire / release (function-local statics).
 *
 * The heap is a first-fit allocator over a static arena, because a native app
 * has no service in the DOS API for "give me memory" -- and a static arena is
 * also the one allocation strategy whose failure mode is a clean, explainable
 * halt instead of a corrupted heap.  Size comes from UEFIDOS_CXX_HEAP at
 * compile time (default 4 MB).
 */
#include <stddef.h>

#include "new"

/* ---- freestanding memory primitives ------------------------------------ */
extern "C" {

#ifndef UEFIDOS_CXX_HEAP
#define UEFIDOS_CXX_HEAP (4u << 20)
#endif

void *memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d == s || !n) return dst;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--) *--d = *--s;
    }
    return dst;
}

void *memset(void *dst, int v, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    while (n--) *d++ = (unsigned char)v;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    while (n--) {
        if (*x != *y) return (int)*x - (int)*y;
        x++;
        y++;
    }
    return 0;
}

size_t strlen(const char *s)
{
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
}

}   /* extern "C" */

/* ---- heap -------------------------------------------------------------- */
/* The header is 32 bytes on purpose: on x86-64 a C++ program is entitled to
 * assume that `new` returns memory aligned for any scalar type, and gcc
 * *does* exploit that -- `-O2` compiles a struct/array copy into movaps /
 * movdqa, which faults on a 16-byte-misaligned pointer.  A 24-byte header
 * (the natural size of three machine words) put every payload at 8 mod 16 and
 * turned `std::string s("abc")` into an access violation.  32 bytes, plus
 * 16-byte rounded sizes, keeps the invariant malloc guarantees. */
typedef struct CxxBlock {
    size_t size;                /* payload bytes, 16-byte rounded */
    size_t free;
    struct CxxBlock *next;
    size_t pad;                 /* alignment: payload stays 16-byte aligned */
} CxxBlock;

static unsigned char g_arena[UEFIDOS_CXX_HEAP] __attribute__((aligned(16)));
static CxxBlock *g_head;
static size_t g_used, g_peak, g_fails;
static void (*g_oom)(void);

static void heap_init(void)
{
    if (g_head) return;
    g_head = (CxxBlock *)g_arena;
    g_head->size = sizeof(g_arena) - sizeof(CxxBlock);
    g_head->free = 1;
    g_head->next = 0;
}

static size_t align16(size_t n) { return (n + 15u) & ~(size_t)15u; }

extern "C" void *cxx_alloc(size_t n)
{
    heap_init();
    if (!n) n = 1;
    n = align16(n);
    for (CxxBlock *b = g_head; b; b = b->next) {
        if (!b->free || b->size < n) continue;
        if (b->size >= n + sizeof(CxxBlock) + 16u) {
            CxxBlock *r = (CxxBlock *)((unsigned char *)b + sizeof(CxxBlock) + n);
            r->size = b->size - n - sizeof(CxxBlock);
            r->free = 1;
            r->next = b->next;
            b->next = r;
            b->size = n;
        }
        b->free = 0;
        g_used += b->size + sizeof(CxxBlock);
        if (g_used > g_peak) g_peak = g_used;
        return (unsigned char *)b + sizeof(CxxBlock);
    }
    g_fails++;
    return 0;
}

extern "C" void cxx_free(void *p)
{
    if (!p) return;
    CxxBlock *b = (CxxBlock *)((unsigned char *)p - sizeof(CxxBlock));
    if ((unsigned char *)b < g_arena || (unsigned char *)b >= g_arena + sizeof(g_arena)) return;
    b->free = 1;
    g_used -= b->size + sizeof(CxxBlock);
    for (;;) {
        CxxBlock *n = b->next;
        if (!n || !n->free) break;
        b->size += sizeof(CxxBlock) + n->size;
        b->next = n->next;
    }
}

extern "C" {

size_t cxx_heap_used(void) { return g_used; }
size_t cxx_heap_peak(void) { return g_peak; }
size_t cxx_heap_size(void) { return sizeof(g_arena); }
size_t cxx_heap_failures(void) { return g_fails; }

void cxx_set_oom_handler(void (*fn)(void)) { g_oom = fn; }

/* Out of memory with no exceptions: hand control to the handler the SDK
 * installs (it prints through the console and returns to DOS), and if none is
 * installed just stop here rather than returning a null pointer into user
 * code. */
void cxx_oom(void)
{
    if (g_oom) {
        g_oom();
        return;
    }
    for (;;) { }
}

/* ---- atexit / static destructors --------------------------------------- */
#define CXX_ATEXIT_MAX 128
static void (*g_exit_fn[CXX_ATEXIT_MAX])(void);
static void (*g_exit_fn2[CXX_ATEXIT_MAX])(void *);
static void *g_exit_arg[CXX_ATEXIT_MAX];
static int g_exit_n;

int atexit(void (*fn)(void))
{
    if (!fn || g_exit_n >= CXX_ATEXIT_MAX) return -1;
    g_exit_fn2[g_exit_n] = 0;
    g_exit_arg[g_exit_n] = 0;
    g_exit_fn[g_exit_n++] = fn;
    return 0;
}

int __cxa_atexit(void (*fn)(void *), void *arg, void *dso)
{
    (void)dso;
    if (!fn || g_exit_n >= CXX_ATEXIT_MAX) return -1;
    g_exit_fn[g_exit_n] = 0;
    g_exit_arg[g_exit_n] = arg;
    g_exit_fn2[g_exit_n++] = fn;
    return 0;
}

void __cxa_finalize(void *dso)
{
    (void)dso;
    while (g_exit_n > 0) {
        int i = --g_exit_n;
        void (*f1)(void) = g_exit_fn[i];
        void (*f2)(void *) = g_exit_fn2[i];
        void *arg = g_exit_arg[i];
        g_exit_fn[i] = 0;
        g_exit_fn2[i] = 0;
        g_exit_arg[i] = 0;
        if (f1) f1();
        else if (f2) f2(arg);
    }
}

/* ---- guards for function-local statics -------------------------------- */
int __cxa_guard_acquire(long long *g) { return *g == 0; }
void __cxa_guard_release(long long *g) { *g = 1; }
void __cxa_guard_abort(long long *g) { (void)g; }

/* ---- fatal helpers ----------------------------------------------------- */
void __cxa_pure_virtual(void) { for (;;) { } }
void __cxa_deleted_virtual(void) { for (;;) { } }

}   /* extern "C" */

/* ---- C++ operators ----------------------------------------------------- */
void *operator new(size_t n)
{
    void *p = cxx_alloc(n);
    if (!p) cxx_oom();
    return p;
}

void *operator new[](size_t n)
{
    void *p = cxx_alloc(n);
    if (!p) cxx_oom();
    return p;
}

void *operator new(size_t n, const std::nothrow_t &) noexcept { return cxx_alloc(n); }
void *operator new[](size_t n, const std::nothrow_t &) noexcept { return cxx_alloc(n); }

void *operator new(size_t, void *p) noexcept { return p; }
void *operator new[](size_t, void *p) noexcept { return p; }

void operator delete(void *p) noexcept { cxx_free(p); }
void operator delete[](void *p) noexcept { cxx_free(p); }
void operator delete(void *p, size_t) noexcept { cxx_free(p); }
void operator delete[](void *p, size_t) noexcept { cxx_free(p); }

namespace std {
const nothrow_t nothrow = nothrow_t();
}
