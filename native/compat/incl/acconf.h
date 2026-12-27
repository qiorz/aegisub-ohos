// Aegisub on OHOS -- generated feature configuration.
//
// Upstream Meson generates this header with `configure_file()` from the
// detected feature set (meson.build).  The OHOS port deliberately does not run
// Meson (no Python on the host, and the wrap-based dependency graph does not
// exist on OHOS), so the equivalent set of defines is pinned here by hand.
//
// Every define below documents whether the matching upstream feature is:
//   [ON ]  available through the OHOS NDK / ported dependency
//   [OFF]  not ported yet -- the code path is compiled out
//
// See docs/PORTING.md for the rationale of each decision.

#ifndef AGI_ACCONF_H
#define AGI_ACCONF_H

// ---------------------------------------------------------------------------
// Platform / libc features
// ---------------------------------------------------------------------------
// OHOS uses musl.  alloca() is declared in <stdlib.h>.
#define HAVE_ALLOCA_H 0

// ---------------------------------------------------------------------------
// Optional third-party integrations
// ---------------------------------------------------------------------------
// fontconfig: not available on OHOS (font enumeration goes through the
// OHOS font manager / native drawing API instead).
// WITH_FONTCONFIG is intentionally left undefined.

// The OHOS sysroot ships <GL/gl.h> (stub) and <GLES3/gl3.h>.
#define HAVE_GL_GLEXT_H 0
#define HAVE_OPENGL_GL_H 0

// Windows-only.
// BOOST_USE_WINDOWS_H / WITH_CSRI / WITH_AVISYNTH / WITH_DIRECTSOUND
// are all intentionally left undefined.

// Audio / video back ends: none of the desktop back ends exist on OHOS.
// Audio is planned through libohaudio (OHAudio), video through
// libnative_media_* (AVCodec/AVSource).  Both are future phases, so all of
// the upstream feature flags stay off for now.
//
//   WITH_LIBPULSE  WITH_ALSA  WITH_PORTAUDIO  WITH_OPENAL
//   WITH_FFMS2     WITH_FFTW3 WITH_HUNSPELL    WITH_UCHARDET
//
// are intentionally left undefined.

// The update checker needs libcurl; OHOS provides libnet_http instead and the
// OHOS application model has its own update path.
// WITH_UPDATE_CHECKER is intentionally left undefined.

#endif // AGI_ACCONF_H
