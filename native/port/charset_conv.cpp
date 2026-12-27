// Aegisub on OHOS -- iconv-backed charset conversion for musl.
//
// Upstream `libaegisub/common/charset_conv.cpp` contains two implementations:
//
//   * an `iconv_fallbacks`-based one (GNU libiconv extensions: iconvctl,
//     ICONV_SET_TRANSLITERATE, ICONV_SET_FALLBACKS), used when ICONV_POSIX is
//     NOT defined;
//   * a POSIX-only one, used when ICONV_POSIX is defined.
//
// The OHOS sysroot's iconv is musl's: plain POSIX, no iconvctl(), and
// `iconv(iconv_t, char **restrict, ...)` -- plain `char **`.
//
// So upstream's POSIX branch is exactly what is needed, and this translation unit
// is only responsible for selecting it and for resolving the two header
// inclusion problems.  The conversion logic itself is upstream's, taken verbatim
// from the generated files `charset_conv_fork.cpp` / `charset_6937_fork.cpp`.
//
// Inclusion map (why the files are arranged this way):
//
//   this file
//     |-- "charset_conv_fork.cpp"      upstream charset_conv.cpp
//     |     `-- "charset_6937.h"       -> native/port/charset_6937.h (guarded,
//     |                                    because native/port is written by
//     |                                    gen-forks.ps1 and sits next to this
//     |                                    file, so the unqualified include
//     |                                    resolves to it)
//     `-- "charset_6937_fork.cpp"      upstream charset_6937.cpp, with its own
//           `-- "charset_6937.h"       skipped by the guard (already included)
//
// Without the guard, `Converter6937` is defined twice in this single translation
// unit and the build fails with "redefinition of 'Converter6937'".

// LIBICONV_PLUG makes upstream's own feature guard define ICONV_POSIX, which
// selects the POSIX converter implementation and leaves out the iconvctl() paths.
// AGI_ICONV_CONST is deliberately NOT defined: upstream's Iconv::operator()
// takes `const char **` and relies on `const_cast<char **>` to satisfy musl's
// prototype.  Defining it makes the cast a no-op and the call fails to compile.
#ifndef LIBICONV_PLUG
#define LIBICONV_PLUG 1
#endif

#include "charset_conv_fork.cpp"

// ISO-6937-2 is a broadcast teletext charset that musl's iconv does not support,
// so upstream's hand-written decoder is required even in POSIX mode (upstream
// only builds it in the non-POSIX branch).
#include "charset_6937_fork.cpp"
