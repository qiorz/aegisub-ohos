/* Generated for the OHOS port.  See CMakeLists.ohos.txt for why this is written out, and for
 * what each of the switches means. */
#ifndef LIBASS_CONFIG_H
#define LIBASS_CONFIG_H

#define PACKAGE "libass"
#define PACKAGE_NAME "libass"
#define PACKAGE_VERSION "0.17.5"
#define PACKAGE_STRING "libass 0.17.5"
#define PACKAGE_TARNAME "libass"
#define PACKAGE_BUGREPORT "https://github.com/libass/libass/issues"
#define PACKAGE_URL "https://github.com/libass/libass"
#define VERSION "0.17.5"

/* musl, and the same for both OHOS architectures. */
#define STDC_HEADERS 1
#define HAVE_DLFCN_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_STRINGS_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_UNISTD_H 1
#define HAVE_STRDUP 1
#define HAVE_STRNDUP 1
#define HAVE_ICONV_H 1

/* The custom font provider is the port's own, so the platform discovery back ends are all off.
 * CONFIG_FONTCONFIG in particular must stay undefined: it is what selects ass_fontconfig.c. */
/* #undef CONFIG_FONTCONFIG */
/* #undef CONFIG_DIRECTWRITE */
/* #undef CONFIG_CORETEXT */
/* #undef CONFIG_UNIBREAK */
/* #undef CONFIG_LIBPNG */
/* #undef CONFIG_ICONV */

/* No assembly: see the note above. */
/* #undef CONFIG_ASM */

/* 32x32 tiles rather than 64x64, which is the mobile-friendly choice. */
/* #undef CONFIG_LARGE_TILES */

#define CONFIG_SOURCEVERSION "OHOS port"

#endif /* LIBASS_CONFIG_H */
