// Aegisub on OHOS -- on-device self-test for the platform audio decoder.
//
// Separate from the CLI checks on purpose: the OHOS media libraries need the ArkTS
// runtime, so a shell program cannot link them.  The compressed-audio path can
// therefore only be tested inside the application, and this is the entry point the
// ArkTS side calls to do it.
//
// Not part of the public contract; agi_core_c_api.h remains the source of truth for
// the ABI.  The signature deliberately mirrors the "return a string the caller
// frees" shape the rest of this API already uses for agi_doc_serialize.

#pragma once

/// Run the platform audio self-test, writing its temporary files into
/// `output_dir` (normally the application's cache directory).
///
/// Returns a newly allocated, NUL-terminated UTF-8 report that the caller owns
/// (release with agi_string_free), or nullptr only if allocation failed.  The
/// report ends with either "AUDIO PLATFORM SELFTEST PASSED" or a FAILED line
/// carrying the number of failures, so a caller can decide without parsing.
///
/// The report is returned rather than printed because the caller decides where it
/// goes: hilog inside the app, stdout in a harness.
///
/// extern "C" to match the other entry points and the definition; without it the
/// two declarations differ in language linkage and the build fails with
/// "declaration of 'agi_audio_selftest' has a different language linkage".
extern "C" char *agi_audio_selftest(const char *output_dir);
