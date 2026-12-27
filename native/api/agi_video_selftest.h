// Aegisub on OHOS -- on-device self-test for the platform video codecs.
//
// Separate from the CLI checks for the same reason as the audio self-test: the OHOS media
// libraries need the ArkTS runtime, so a shell program cannot link them.  The video round
// trip can therefore only be tested inside the application, and this is the entry point the
// ArkTS side calls to do it.
//
// Not part of the public contract; agi_core_c_api.h remains the source of truth for the ABI.

#pragma once

/// Run the platform video self-test, writing its temporary file into `output_dir`
/// (normally the application's cache directory).
///
/// Returns a newly allocated, NUL-terminated UTF-8 report that the caller owns (release with
/// agi_string_free), or nullptr only if allocation failed.  The report ends with either
/// "VIDEO SELFTEST PASSED" or a FAILED line, so a caller can decide without parsing.
///
/// The report is returned rather than printed because the caller decides where it goes:
/// hilog inside the app, stdout in a harness.
///
/// extern "C" to match the other entry points and the definition; without it the two
/// declarations differ in language linkage and the build fails with "declaration of
/// 'agi_video_selftest' has a different language linkage".
extern "C" char *agi_video_selftest(const char *output_dir);

/// Interrogate a video from a file descriptor and return the report.
///
/// A descriptor rather than a path, because a bundled resource has no readable path: the app
/// gets one from `getRawFd`, along with the offset and length that delimit the file inside the
/// HAP archive, and those three values are exactly what `OH_AVSource_CreateWithFD` needs.
///
/// The report is captured from the checks' own stdout, so there is one implementation whether
/// it runs in the app or by hand.
extern "C" char *agi_video_probe_report(int32_t fd, int64_t offset, int64_t size,
                                        const char *scratch_dir);

/// Open the video, decode frames through the provider, and return the report.
///
/// Separate from the container probe because they answer different questions: that one asks
/// what the container says, and this asks whether frames actually come out of it and whether
/// their pixels are right.
extern "C" char *agi_video_provider_report(int32_t fd, int64_t offset, int64_t size,
                                           const char *scratch_dir);
