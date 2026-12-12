/*
 * UEFI-DOS -- C++ glue for the freestanding SDK.
 *
 * Include this first in a C++ native app: it pulls in the DOS service table
 * helpers, wires the C++ runtime's out-of-memory handler to the console, and
 * gives the app a matching begin/end pair.
 *
 *     extern "C" int uefidos_main(const uefidos_exports *api, const char *args)
 *     {
 *         uefidos::cxx11::begin(api, args);
 *         ...
 *         return uefidos::cxx11::end(0);
 *     }
 *
 * Everything here is header-only so an app pays only for what it uses.
 */
#ifndef UEFIDOS_CXX_GLUE_H
#define UEFIDOS_CXX_GLUE_H

#include "runtime.h"
#include "new"

extern "C" {
/* sdk/cxx/runtime.cpp */
void cxx_set_oom_handler(void (*fn)(void));
void __cxa_finalize(void *dso);
size_t cxx_heap_used(void);
size_t cxx_heap_peak(void);
size_t cxx_heap_size(void);
size_t cxx_heap_failures(void);
}

namespace uefidos {
namespace cxx11 {

namespace detail {

inline void oom_message(void)
{
    rt_puts("\nC++ runtime: out of memory (heap ");
    rt_putu((u32)cxx_heap_size());
    rt_puts(" bytes, peak ");
    rt_putu((u32)cxx_heap_peak());
    rt_puts(")\n");
}

}   // namespace detail

/* Call once at the top of uefidos_main. */
inline void begin(const uefidos_exports *api, const char *args)
{
    uefidos_init(api, args);
    cxx_set_oom_handler(&detail::oom_message);
}

/* Call once before returning from uefidos_main: runs the destructors of static
 * objects (the loader cannot do it -- it has no symbol for this image's
 * __cxa_finalize).  Returns `code` so `return uefidos::cxx11::end(0);` reads
 * naturally. */
inline int end(int code)
{
    __cxa_finalize(0);
    return code;
}

/* ---- console helpers that understand std::string ----------------------- */
inline void puts(const char *s) { rt_puts(s ? s : ""); }
/* anything with c_str() -- std::string and friends.  The return type makes the
 * template disappear for a plain char array: without it, `puts(buf)` deduces
 * S = char[N], wins over the pointer overload and then asks the array for a
 * c_str() it does not have (cost one failed build). */
template <typename S>
inline auto puts(const S &s) -> decltype(s.c_str(), void()) { rt_puts(s.c_str()); }
inline void putc(char c) { rt_putc(c); }
inline void newline(void) { rt_puts("\n"); }
inline void puti(long v)
{
    if (v < 0) {
        rt_putc('-');
        rt_putu((u32)(-v));
        return;
    }
    rt_putu((u32)v);
}
inline void putu(unsigned long v) { rt_putu((u32)v); }
inline void putx(unsigned long v, int digits) { rt_putx((u32)v, digits); }

/* ---- heap statistics --------------------------------------------------- */
inline unsigned long heap_used(void) { return (unsigned long)cxx_heap_used(); }
inline unsigned long heap_peak(void) { return (unsigned long)cxx_heap_peak(); }
inline unsigned long heap_size(void) { return (unsigned long)cxx_heap_size(); }

}   // namespace cxx11
}   // namespace uefidos

#endif
