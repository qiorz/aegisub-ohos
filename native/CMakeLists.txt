# =============================================================================
#  Aegisub on HarmonyOS / OpenHarmony -- native build
# =============================================================================
#  This builds the *subtitle core* of Aegisub for OHOS (arm64-v8a by default):
#
#     aegisub_core     static library  -- libaegisub + the non-GUI src/ files
#                                         (AssFile model, ASS/SSA/SRT/MicroDVD/
#                                          Encore/TranStation/TTXT/TXT parsers,
#                                          override tags, karaoke, VFR, JSON)
#     libaegisub_ohos  shared library  -- the ArkTS-facing NAPI module that
#                                         wraps aegisub_core
#
#  The wxWidgets-based GUI in upstream src/ is NOT built here; see
#  docs/PORTING.md for the ArkUI replacement plan.
#
#  Configure:
#     cmake -S native -B native/build/arm64-v8a -G Ninja \
#           -DCMAKE_TOOLCHAIN_FILE=<sdk>/native/build/cmake/ohos.toolchain.cmake \
#           -DOHOS_ARCH=arm64-v8a
#  (scripts/build-native.ps1 does this for you.)
# =============================================================================

cmake_minimum_required(VERSION 3.20)

project(aegisub_ohos LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# ---------------------------------------------------------------------------
# FreeType, built from source per architecture (scripts/build-freetype.ps1)
# ---------------------------------------------------------------------------
# The archive is looked up by ABI, so the two builds cannot pick up each other's library.  A
# missing archive is a configuration error rather than something to carry on without: the
# alternative is a link failure hundreds of lines later that does not mention FreeType.
if(OHOS_ARCH)
    set(AGI_FREETYPE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
    set(AGI_FREETYPE_LIB
        "${AGI_FREETYPE_ROOT}/build/freetype/${OHOS_ARCH}/libfreetype.a")
    if(NOT EXISTS "${AGI_FREETYPE_LIB}")
        message(FATAL_ERROR
            "FreeType is not built for ${OHOS_ARCH}.\n"
            "Run: powershell -File scripts/build-freetype.ps1 -Arch ${OHOS_ARCH}")
    endif()

    set(AGI_HARFBUZZ_LIB
        "${AGI_FREETYPE_ROOT}/build/harfbuzz/${OHOS_ARCH}/libharfbuzz.a")
    if(NOT EXISTS "${AGI_HARFBUZZ_LIB}")
        message(FATAL_ERROR
            "HarfBuzz is not built for ${OHOS_ARCH}.\n"
            "Run: powershell -File scripts/build-harfbuzz.ps1 -Arch ${OHOS_ARCH}")
    endif()

    set(AGI_FRIBIDI_LIB
        "${AGI_FREETYPE_ROOT}/build/fribidi/${OHOS_ARCH}/libfribidi.a")
    if(NOT EXISTS "${AGI_FRIBIDI_LIB}")
        message(FATAL_ERROR
            "FriBidi is not built for ${OHOS_ARCH}.\n"
            "Its lookup tables must be generated first, because upstream builds them with host\n"
            "programs and this machine has no host C compiler:\n"
            "  1. python scripts/gen-fribidi-bidi-table.py <src> <src>/lib/bidi-type.tab.i <src>/gen.tab/unidata\n"
            "  2. python scripts/gen-fribidi-aux-tables.py <src> <src>/lib\n"
            "  3. powershell -File scripts/build-fribidi.ps1 -Arch ${OHOS_ARCH}")
    endif()

    set(AGI_LIBASS_LIB
        "${AGI_FREETYPE_ROOT}/build/libass/${OHOS_ARCH}/libass.a")
    if(NOT EXISTS "${AGI_LIBASS_LIB}")
        message(FATAL_ERROR
            "libass is not built for ${OHOS_ARCH}.\n"
            "Run: powershell -File scripts/build-libass.ps1 -Arch ${OHOS_ARCH}\n"
            "(it needs FreeType, HarfBuzz and FriBidi built for the same architecture first)")
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

# -----------------------------------------------------------------------------
# Third-party inputs
# -----------------------------------------------------------------------------
# Boost headers (header-only usage: intrusive, interprocess streams, flyweight,
# spirit/phoenix for the option-file parser, regex, range, io, fusion, asio).
set(BOOST_ROOT "" CACHE PATH "Root of a Boost source tree (must contain boost/version.hpp)")

if(NOT BOOST_ROOT)
    # Default to the copy fetched by scripts/fetch-deps.ps1.
    set(_candidate "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/boost")
    if(EXISTS "${_candidate}/boost/version.hpp")
        set(BOOST_ROOT "${_candidate}")
    endif()
endif()

if(NOT BOOST_ROOT OR NOT EXISTS "${BOOST_ROOT}/boost/version.hpp")
    message(FATAL_ERROR
        "Boost headers not found.\n"
        "  Run:  scripts/fetch-deps.ps1\n"
        "  or pass -DBOOST_ROOT=<path containing boost/version.hpp>")
endif()
message(STATUS "Boost: ${BOOST_ROOT}")

# -----------------------------------------------------------------------------
# Include paths
# -----------------------------------------------------------------------------
set(AGI_UPSTREAM_LIBAEGISUB "${CMAKE_CURRENT_SOURCE_DIR}/libaegisub")
set(AGI_CORE               "${CMAKE_CURRENT_SOURCE_DIR}/core")
set(AGI_COMPAT             "${CMAKE_CURRENT_SOURCE_DIR}/compat/incl")
set(AGI_PORT               "${CMAKE_CURRENT_SOURCE_DIR}/port")

# -----------------------------------------------------------------------------
# Global compile definition / flags
# -----------------------------------------------------------------------------
# AGI_OHOS makes every OHOS-specific branch in the port greppable:
#   grep -rn "AGI_OHOS" native/
add_compile_definitions(
    AGI_OHOS=1
    TARGET_OS_OHOS=1
    UNICODE
    _UNICODE
    BOOST_ALL_NO_LIB
    BOOST_INTERPROCESS_ENABLE_TIMEOUT_WHILE_WAITING_FOR_LOCK=0
)

# Auto-parallelism for Boost.Spirit, which the option parser leans on heavily.
# NOTE: upstream never defines this macro either; the option system is
# single-threaded on OHOS just as it is on the desktop (see
# native/port/options_ohos.cpp).

# Data / locale directories.  Upstream's Meson build bakes these into acconf.h
# via conf.set_quoted(); the OHOS port defines them here instead so that the
# values are visible in the build log and can be overridden.  They point at the
# application sandbox: libaegisub only uses P_DATA for the bundled default
# configuration and translation catalogues, neither of which exists on OHOS yet
# (see docs/PORTING.md, phase 5), and P_LOCALE for gettext catalogues.
set(AGI_DATA_DIR "/data/storage/el2/base/haps/entry/files/aegisub" CACHE STRING "P_DATA")
set(AGI_LOCALE_DIR "/data/storage/el2/base/haps/entry/files/locale" CACHE STRING "P_LOCALE")

add_compile_definitions(
    P_DATA="${AGI_DATA_DIR}"
    P_LOCALE="${AGI_LOCALE_DIR}"
)

# warning_level=3 upstream; keep the same spirit but never let a warning stop
# the port build (the OHOS NDK toolchain adds -Werror=format-security by
# default, which that flag deliberately does not touch).
add_compile_options(
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-missing-field-initializers
    -Wno-deprecated-declarations
    -Wno-unknown-warning-option
    -fno-strict-aliasing
    -include "${AGI_COMPAT}/agi_ohos_port.h"
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options(-Wno-unused-but-set-variable)
endif()

# -----------------------------------------------------------------------------
# Source lists
# -----------------------------------------------------------------------------
# libaegisub: the platform-neutral core library.
file(GLOB_RECURSE AGI_LIBAEGISUB_SRC CONFIGURE_DEPENDS
    "${AGI_UPSTREAM_LIBAEGISUB}/*.cpp"
    "${AGI_UPSTREAM_LIBAEGISUB}/*.c"
)

# Files excluded from the OHOS core.  Rationale for each one is in
# docs/PORTING.md -- "excluded sources" table.
set(AGI_LIBAEGISUB_EXCLUDE
    # Desktop font discovery is replaced by native/port/fs_ohos.cpp +
    # font_paths_ohos.cpp: upstream's fs.cpp implements GetFontPaths() through
    # fontconfig on Linux, and the rest of the file is std::filesystem wrappers
    # that the port needs with OHOS semantics.
    "common/fs.cpp"
    # These three use the ICU *C++* API, whose headers the OHOS sysroot does not
    # export (the sysroot has ICU's C API and a subset of C headers).  The port
    # reimplements them against the C API in native/port/:
    #   unicode.cpp      -> port/unicode_ohos.cpp   (agi::BreakIterator)
    #   util.cpp         -> port/util_ohos.cpp      (case folding via u_strFoldCase)
    #   karaoke_matcher  -> port/karaoke_matcher_ohos.cpp (ucol_* instead of icu::Collator)
    "common/unicode.cpp"
    "common/util.cpp"
    "common/karaoke_matcher.cpp"
    # unix/util.cpp also defines SetThreadName() and sleep_for() -- those are the
    # POSIX (pthread_setname_np / nanosleep) implementations, and the port
    # provides both in native/port/util_ohos.cpp.  Leaving this file in produced
    # "duplicate symbol: agi::util::sleep_for" at link time, which only showed up
    # once the shell HAP build linked from a clean object directory.
    "unix/util.cpp"
    # Uses ICU's converter API (<unicode/ucnv.h>) plus libiconv's iconvctl
    # fallbacks; replaced by native/port/charset_conv.cpp, which keeps the
    # upstream implementation and selects its ICONV_POSIX path for musl.
    "common/charset_conv.cpp"
    # Upstream's logging layer is an asynchronous ring buffer fed through
    # boost::asio (dispatch::Queue) plus a JSON emitter, for the desktop log
    # window.  OHOS logs to hilog, so native/port/log_ohos.cpp provides a
    # synchronous sink of the same shape and these two files are not built.
    # `unix/log.cpp` is the stdout emitter for that same sink.
    "common/log.cpp"
    "unix/log.cpp"
    # Upstream's ass/time.cpp is correct but pulls in <libaegisub/format.h>
    # (Boost.Interprocess stream buffers) for two printf-style calls.  agi::Time
    # is needed by the very first thing the core does, so the port keeps it
    # Boost-free in native/port/time_ohos.cpp.
    "ass/time.cpp"
    # LuaJIT/automation: phase 3.
    "lua/*"
    # The format converter is replaced by native/port/provider_convert_ohos.cpp,
    # a generated fork whose only change is replacing `std::views::reverse` (which
    # the NDK's libc++ does not provide) with an index-based byte fold.  Both files
    # define CreateConvertAudioProvider, so exactly one may be built.
    "audio/provider_convert.cpp"
)

set(AGI_LIBAEGISUB_FINAL "")
foreach(f ${AGI_LIBAEGISUB_SRC})
    file(RELATIVE_PATH rel "${AGI_UPSTREAM_LIBAEGISUB}" "${f}")
    set(skip FALSE)
    foreach(pat ${AGI_LIBAEGISUB_EXCLUDE})
        if(rel MATCHES "^${pat}$")
            set(skip TRUE)
        endif()
    endforeach()
    if(NOT skip)
        list(APPEND AGI_LIBAEGISUB_FINAL "${f}")
    endif()
endforeach()
list(LENGTH AGI_LIBAEGISUB_FINAL _n)
message(STATUS "libaegisub sources: ${_n} (excluded ${AGI_LIBAEGISUB_EXCLUDE})")

# src/: the non-GUI subtitle core.
file(GLOB AGI_CORE_SRC CONFIGURE_DEPENDS "${AGI_CORE}/*.cpp")

# Files replaced by an OHOS fork in native/port/ (see scripts/gen-forks.ps1).
# Keeping the replacements out of the glob is what makes the fork explicit:
# every symbol below has exactly one definition in the build.
set(AGI_CORE_REPLACED
    "${AGI_CORE}/ass_file.cpp"          # -> port/ass_file_ohos.cpp
    "${AGI_CORE}/ass_style.cpp"         # -> port/ass_style_ohos.cpp
    "${AGI_CORE}/subtitle_format.cpp"   # -> port/subtitle_format_ohos.cpp
)
list(REMOVE_ITEM AGI_CORE_SRC ${AGI_CORE_REPLACED})

# libaegisub files replaced by a generated OHOS fork.
list(REMOVE_ITEM AGI_LIBAEGISUB_FINAL "${AGI_UPSTREAM_LIBAEGISUB}/ass/dialogue_parser.cpp")

# src/ files that need a dependency the OHOS core does not have.  Each entry is
# a documented capability gap, not an accident -- see docs/PORTING.md.
set(AGI_CORE_EXCLUDE
    # The EBU STL (".stl") exporter is a write-only format built entirely
    # around a wxWidgets configuration dialog (dialog_export_ebu3264.h) and
    # wxWindow.  Exporting STL is a niche broadcast workflow; it is deferred
    # rather than shimmed.  Everything else in subtitle_format.cpp stays.
    "${AGI_CORE}/subtitle_format_ebu3264.cpp"
    # Matroska demuxing needs the bundled MatroskaParser (zlib + a C parser),
    # and the TTXT (MP4 timed text) handler is written against wxXmlDocument.
    # Both are GUI/vendor-payload features, not subtitle-core parsing.
    "${AGI_CORE}/subtitle_format_ttxt.cpp"
)
list(REMOVE_ITEM AGI_CORE_SRC ${AGI_CORE_EXCLUDE})

# OHOS replacements / additions (see native/port/).
file(GLOB AGI_PORT_SRC CONFIGURE_DEPENDS "${AGI_PORT}/*.cpp")

# The `*_fork.cpp` files in native/port/ are *included* by hand-written wrappers
# (charset_conv.cpp), not compiled on their own: charset_conv_fork.cpp defines the
# conversion logic and charset_6937_fork.cpp the ISO-6937-2 decoder, and both must
# live in the same translation unit so that the generated guarded charset_6937.h
# is seen exactly once.  Compiling them separately would also produce duplicate
# symbols.
list(FILTER AGI_PORT_SRC EXCLUDE REGEX "_fork\\.cpp$")

# -----------------------------------------------------------------------------
# aegisub_core
# -----------------------------------------------------------------------------
add_library(aegisub_core STATIC
    ${AGI_LIBAEGISUB_FINAL}
    ${AGI_CORE_SRC}
    ${AGI_PORT_SRC}
)

target_include_directories(aegisub_core PUBLIC
    "${AGI_COMPAT}"                    # acconf.h + wx compatibility shim
    "${AGI_PORT}/libaegisub"           # port replacements for libaegisub headers
    "${AGI_PORT}"                      # port replacements for src/ headers
    "${AGI_UPSTREAM_LIBAEGISUB}/include"
    "${AGI_CORE}"
    "${BOOST_ROOT}"
)

# The port must be able to force the options bootstrap to be linked in even when
# nothing references it directly (static library member selection).
target_compile_definitions(aegisub_core PUBLIC AGI_OHOS_OPTIONS_BOOTSTRAP=1)

target_compile_definitions(aegisub_core PUBLIC
    AGI_SPIRIT_THREADS=${AGI_SPIRIT_THREADS}
)

# musl + OHOS NDK system libraries.
target_link_libraries(aegisub_core PUBLIC
    z                       # libz.so is in the OHOS sysroot
    icu                     # libicu.so is in the OHOS sysroot
    m
    dl
)

# -----------------------------------------------------------------------------
# libaegisub_ohos -- the ArkTS/NAPI module
# -----------------------------------------------------------------------------
add_library(aegisub_ohos SHARED
    "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_napi_module.cpp"
    # Rendering a subtitle line needs libass; the file is listed here so the application
    # has it, and the CLI compiles it too (see below) without linking libass.
    "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_subtitle_render.cpp"
    # A standalone GL texture test: it shares no code with the renderer, so it can say whether a
    # failing texture lookup is the driver or the application state.
    "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_gl_probe.cpp"
    # The spectrum derivation, shared by both targets: the CLI checks the arithmetic and the app
    # draws the result, so it belongs to neither.
    "${CMAKE_CURRENT_SOURCE_DIR}/spectrum/spectrum.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/spectrum/fft.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_core_c_api.cpp"
    # Audio is a separate translation unit because it pulls in the platform media
    # stack, and keeping that dependency out of the core keeps the subtitle path
    # free of it.  The WAV half of it uses only Aegisub's own code.
    "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_audio_c_api.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/api/provider_avcodec_ohos.cpp"
    # The platform-audio self-test lives with the shared library because the media
    # stack needs the ArkTS runtime, so it can only run inside the application.
    # See the file header for why it encodes its own fixture.
    "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_audio_selftest.cpp"
    # The timing controller has no platform dependency beyond the core, so it is in
    # both the shared library and the CLI -- which is what makes it verifiable from a
    # shell program (see native/probe/timing_checks.cpp).
    "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_timing_c_api.cpp"
    # The waveform display.  Split in two on purpose: agi_wave_view.cpp owns the viewport
    # arithmetic and gestures and needs no GL (so the CLI checks can exercise it), while
    # agi_wave_render_ohos.cpp owns EGL, the shaders and the XComponent.
    "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_wave_view.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_wave_render_ohos.cpp"
    # The video round trip, and the entry point the app calls to run it.  Both live in the
    # shared library rather than the CLI because the media stack pulls in the ArkTS runtime
    # transitively, and a shell program that links it cannot start at all -- measured, see the
    # note on aegisub_cli's link line.
    "${CMAKE_CURRENT_SOURCE_DIR}/probe/video_checks.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/probe/video_container.cpp"
    # Font access, and the probe that chooses how fonts reach the text stack.
    "${CMAKE_CURRENT_SOURCE_DIR}/probe/font_access_checks.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_font_selftest.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/probe/video_provider_checks.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_video_selftest.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_video_c_api.cpp"
)

target_include_directories(aegisub_ohos PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/api"
)

target_link_libraries(aegisub_ohos PRIVATE
    aegisub_core
)

# OHOS system libraries.
#
# These cannot be written as `-lace_napi.z`: CMake turns `ace_napi.z` into
# `-lace_napi.z`, but the sysroot files are literally named `libace_napi.z.so`
# and `libhilog_ndk.z.so` (the `.z` is part of the name).  Naming the full file is
# both correct and self-documenting, and the toolchain's CMAKE_SYSROOT already
# makes it findable.
# Marks the translation units that may use the OHOS media stack.  Only the shared
# library defines it: the media libraries need the ArkTS runtime, so a shell program
# that links them cannot start at all.  See provider_avcodec.h.
target_compile_definitions(aegisub_ohos PRIVATE AGI_HAVE_MEDIA_STACK=1)

target_link_libraries(aegisub_ohos PRIVATE
    ace_napi.z
    hilog_ndk.z
    # OHOS native media stack, used only by provider_avcodec_ohos.cpp.
    #
    # These are linkable only inside an ArkTS application process: they depend on
    # libace_napi.z.so, which needs libark_jsruntime.so.  The CLI therefore does NOT
    # link them (see AGI_HAVE_MEDIA_STACK in provider_avcodec.h), which is why the
    # definition below lives here beside the shared library rather than globally.
    #
    # libnative_media_codecbase is NOT optional: OH_MD_KEY_* and
    # OH_AVCODEC_MIMETYPE_* are exported *data symbols* rather than macros, and they
    # live there.  Omitting it links the functions successfully and then fails on a
    # missing variable, which reads as a much stranger error.
    libnative_media_avsource.so
    libnative_media_avdemuxer.so
    libnative_media_acodec.so
    libnative_media_venc.so
    libnative_media_vdec.so
    libnative_media_codecbase.so
    libnative_media_core.so
    # OHAudio, for playback.  Unlike the media stack above this does NOT depend on the
    # ArkTS runtime, so it is linked into the CLI as well and the playback path can be
    # verified from a shell program (see the audio self-test in native/probe).
    libohaudio.so
    # The waveform display.  libace_ndk.z.so carries the XComponent callbacks and
    # EGLS/GLESv3 the drawing; none of them may be linked into the CLI, because the ArkUI
    # one pulls in libark_jsruntime.so (a shell program that links it cannot start).
    libace_ndk.z.so
    libEGL.so
    libGLESv3.so
    # OHNativeWindow_NativeWindowHandleOpt, for reading the surface geometry.
    libnative_window.so
    # The text stack: rendering a subtitle line needs all four, and the application is where the
    # render happens because the layer it produces goes straight to the GL surface.
    #
    # The CLI links the same four (see above) but for a different reason -- its checks assert on the
    # pixels.  Both are static archives, so only the objects actually referenced are pulled in.
    "${AGI_FREETYPE_LIB}"
    "${AGI_HARFBUZZ_LIB}"
    "${AGI_FRIBIDI_LIB}"
    "${AGI_LIBASS_LIB}"
)

# The headers for those four, for the same reason.
target_include_directories(aegisub_ohos PRIVATE
    # AGI_FREETYPE_ROOT is third_party/, so the FreeType tree is one level further in.  Written
    # without that level first, which broke the include of ft2build.h.
    "${AGI_FREETYPE_ROOT}/freetype-VER-2-14-3/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/harfbuzz-14.5.1/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/fribidi-1.0.17/lib"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libass-0.17.5/libass"
)

set_target_properties(aegisub_ohos PROPERTIES
    OUTPUT_NAME "aegisub_ohos"
    PREFIX "lib"
)

# -----------------------------------------------------------------------------
# Optional on-device test executables
# -----------------------------------------------------------------------------
# A NAPI module cannot be run from a shell, so the core is also exposed as a
# command-line program built from the same objects.  This is what makes it
# possible to verify the *real* Aegisub pipeline on a device:
#
#   hdc file send aegisub_cli /data/local/tmp/
#   hdc shell /data/local/tmp/aegisub_cli /data/local/tmp/sample.ass
#
# OHOS_ALLOW_UNDEFINED_SYMBOLS is set because the core references hilog for
# logging; the device resolves it at load time, exactly as it does for the NAPI
# module.
option(AGI_BUILD_TESTS "Build the on-device test executables" ON)

if(AGI_BUILD_TESTS)
    # aegisub_core is a static library, and the C API translation unit lives in
    # the *shared* library's own source list, so the CLI must compile it too.
    # Linking against the .so instead is not an option: its symbols are not
    # exported for a host-side consumer.
    add_executable(aegisub_cli
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/core_cli.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/phase1_checks.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/highlight_checks.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/audio_checks.cpp"
        # The spectrum is compiled here as well as into `aegisub_core`.  That is deliberate and not
        # a duplication: this target links the core static library, but nothing in the CLI's own
        # objects references the spectrum, so the linker never pulls the archive member in and the
        # symbols end up undefined.  `spectrum_checks.cpp` is what references them, so the two
        # travel together.
        "${CMAKE_CURRENT_SOURCE_DIR}/spectrum/spectrum.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/spectrum/fft.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_core_c_api.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_audio_c_api.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/api/provider_avcodec_ohos.cpp"
        # The self-test compiles into the CLI as well as the shared library.  Its AAC
        # encode/decode half is inert here (no media stack), but its playback half needs
        # only OHAudio, which the CLI does link -- so the player is verifiable from a
        # shell program even though the decoder is not.
        "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_audio_selftest.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/playback_checks.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_timing_c_api.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/timing_checks.cpp"
        # The viewport arithmetic, which needs no GL.  The renderer is replaced by a stub
        # here because the real one links libace_ndk.z.so -> libace_napi.z.so ->
        # libark_jsruntime.so, and a shell program that links those cannot start at all.
        "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_wave_view.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/api/agi_wave_render_stub.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/wave_checks.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/probe/change_checks.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/audio_file_checks.cpp"
        # FreeType: the bottom of the subtitle-preview stack.  Checked before the rest of the stack
        # is attempted, because if glyph rasterisation does not work here then libass, HarfBuzz and
        # FriBidi would all be wasted effort.
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/freetype_checks.cpp"
        # HarfBuzz: shaping, checked through properties only correct shaping has (kerning, glyph
        # identity, Arabic reordering) because a wrong answer looks like a right one.
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/harfbuzz_checks.cpp"
        # FriBidi: the bidirectional algorithm, checked through answers a wrong table would get
        # wrong (bidi classes of known characters, a range-expressed codepoint, mirroring).
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/fribidi_checks.cpp"
        # libass: the whole chain at once, asked the only question a user cares about -- does a
        # line of dialogue come out as a picture of that dialogue.
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/libass_checks.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/spectrum_checks.cpp"
    )
    # FriBidi reports its Unicode version from a macro that only `config.h` defines, and that
    # header is only included when `HAVE_CONFIG_H` is set.  The library build sets it; without it
    # here the probe would compile against the fallback and print "unknown" -- which is exactly
    # what happened, and it looked like a missing header rather than a missing define.
    target_compile_definitions(aegisub_cli PRIVATE HAVE_CONFIG_H=1)

    target_include_directories(aegisub_cli PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/api"
    # FreeType's own headers, from the same source tree the archive was built from.
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/freetype-VER-2-14-3/include"
    # HarfBuzz's headers, same idea: from the tree the archive was built from.
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/harfbuzz-14.5.1/src"
    # FriBidi's public headers.
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/fribidi-1.0.17/lib"
    # libass's public headers, which is what the render check includes.
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libass-0.17.5/libass")
    target_link_libraries(aegisub_cli PRIVATE
        aegisub_core
        hilog_ndk.z
        # OHAudio, so the CLI can exercise playback on the device.  It has no ArkTS
        # dependency, which is exactly why the player is testable here while the decoders
        # are not.
        #
        # The media stack is deliberately NOT linked here.  Adding the video codecs to this
        # list pulled in libace_napi.z.so and the ArkTS runtime transitively, and the binary
        # then failed to start with a wall of
        #   "Error relocating /system/lib64/platformsdk/libace_napi.z.so: ... symbol not found"
        # -- the same wall the audio decoder hit originally.  So the video round trip is
        # verified inside the application instead, which is where the media stack works.
        libohaudio.so
        # FreeType, built from source for OHOS by scripts/build-freetype.ps1.  A static archive, so
        # only the objects actually referenced are pulled in.
        #
        # The path is per-ABI because the library is: one hard-coded path would silently link the
        # wrong architecture into one of the two builds, and that surfaces as a link error naming
        # the library rather than the architecture.
        "${AGI_FREETYPE_LIB}"
        # HarfBuzz, built from source for OHOS by scripts/build-harfbuzz.ps1, with FreeType
        # interop on -- that is the path libass uses.
        "${AGI_HARFBUZZ_LIB}"
        # FriBidi, built by scripts/build-fribidi.ps1.  Its lookup tables are generated by
        # Python because upstream builds them with host programs and this machine has no host
        # compiler (docs/STATUS.md §3.3).
        "${AGI_FRIBIDI_LIB}"
        # libass itself.  Listed after its three dependencies, which the linker needs in that
        # order for a static archive.
        "${AGI_LIBASS_LIB}"
    )

    # The probe checks platform primitives rather than the subtitle pipeline, so
    # it deliberately links only the port's segmentation implementation instead of
    # the whole core.  That file needs libaegisub's headers, which are not PUBLIC
    # on aegisub_core for this target, so they are added explicitly.
    add_executable(aegisub_probe
        "${CMAKE_CURRENT_SOURCE_DIR}/probe/probe_main.cpp"
        "${AGI_PORT}/unicode_ohos.cpp"
    )
    target_include_directories(aegisub_probe PRIVATE
        "${AGI_COMPAT}"
        # NOT "${AGI_PORT}/libaegisub": the port stores the replacement as
        # native/port/libaegisub/unicode.h, so `#include <libaegisub/unicode.h>`
        # resolves from native/port -- the same include order the core uses.
        "${AGI_PORT}"
        "${AGI_UPSTREAM_LIBAEGISUB}/include"
    )
    target_link_libraries(aegisub_probe PRIVATE
        icu
        z
        m
        dl
    )
endif()
