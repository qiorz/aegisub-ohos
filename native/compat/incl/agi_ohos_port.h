// Aegisub on OHOS -- force-included portability shim.
//
// This header is injected into every translation unit of the OHOS core with
// `-include` (see native/CMakeLists.txt).  It exists so that the upstream
// sources can be consumed *byte for byte* wherever possible: instead of
// editing Aegisub, the port corrects the small number of places where the
// upstream build relies on an autoconf/Meson define or on a desktop-only
// assumption.
//
// Anything patched here is a deliberate, documented deviation from upstream.

#ifndef AGI_OHOS_PORT_H
#define AGI_OHOS_PORT_H

// ---------------------------------------------------------------------------
// 1. Toolchain hygiene
// ---------------------------------------------------------------------------
// The OHOS NDK toolchain file adds `-Werror=format-security`.  Aegisub passes
// non-literal format strings to its own `agi::format` family, but that family
// is variadic-template based rather than printf based, so it is unaffected.
// The one printf-like helper (libaegisub/lua/utils.h) is Lua-only and not
// part of the OHOS core build.

// Clang 15 has `double` -> `int` conversions that Aegisub performs on purpose
// in override parsing (`\\pos(1.5,2)` round-trips through int()); silence the
// noise rather than diverge from upstream maths.
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wimplicit-int-float-conversion"
#pragma clang diagnostic ignored "-Wimplicit-const-int-float-conversion"
#endif

// ---------------------------------------------------------------------------
// 2. Desktop platform macros that must not leak in
// ---------------------------------------------------------------------------
// Aegisub's `src/` code selects its platform layer on __WINDOWS__/__APPLE__.
// The OHOS clang target is `aarch64-linux-ohos` and defines __OHOS__; make sure
// no desktop macro is present so that the Unix ('else') branches are taken,
// which is what the port wants (OHOS is musl/ELF/POSIX-like).
#if defined(__WINDOWS__)
#undef __WINDOWS__
#endif

// ---------------------------------------------------------------------------
// 3. musl has no thread cancellation
// ---------------------------------------------------------------------------
// Boost.Core's sp_thread_sleep.hpp guards its `pthread_setcancelstate()` call
// with `#if defined(BOOST_HAS_PTHREADS) && !defined(__ANDROID__)`.  OHOS is not
// __ANDROID__, so the guard is false only on Android, and the call is compiled
// in -- but musl's <pthread.h> deliberately provides PTHREAD_CANCEL_* *constants*
// without the pthread_setcancelstate()/pthread_setcanceltype() functions, because
// musl does not implement pthread cancellation at all.
//
// That request matters only as an optimisation (avoid a cancel point around
// nanosleep).  Since musl has no cancellation points to be affected by, a no-op
// with the same signature is exactly equivalent.  This is done with macros rather
// than a function so that the Boost header needs no change:
//
//   * `__ANDROID__` would also switch off the whole block, but defining it is a
//     lie with wide-ranging effects elsewhere;
//   * `BOOST_HAS_PTHREADS` cannot be undefined (Boost.Thread and Asio need it).
#if defined(__OHOS__) || defined(__MUSL__)
#include <pthread.h>
#ifndef AGI_OHOS_NO_PTHREAD_CANCEL
#define AGI_OHOS_NO_PTHREAD_CANCEL 1

// Only define if the real functions are genuinely absent, so that a future SDK
// providing them keeps winning.
#if !defined(PTHREAD_CANCEL_DISABLE)
#define PTHREAD_CANCEL_ENABLE 0
#define PTHREAD_CANCEL_DISABLE 1
#endif

inline int agi_ohos_pthread_setcancelstate(int, int *oldstate) {
	if (oldstate) *oldstate = PTHREAD_CANCEL_ENABLE;
	return 0;
}
inline int agi_ohos_pthread_setcanceltype(int, int *) { return 0; }

#define pthread_setcancelstate agi_ohos_pthread_setcancelstate
#define pthread_setcanceltype agi_ohos_pthread_setcanceltype
#endif // AGI_OHOS_NO_PTHREAD_CANCEL
#endif

#endif // AGI_OHOS_PORT_H
