// Aegisub on OHOS -- internal interface to the platform audio decoder.
//
// This exists so that agi_audio_c_api.cpp can reach the platform decoder without
// itself including any OHOS media header.  The dependency stays confined to
// provider_avcodec_ohos.cpp, which keeps the subtitle core (and the WAV path)
// buildable even when the media stack is not.
//
// Not part of the public contract: agi_core_c_api.h remains the only source of
// truth for the ABI.
//
// Why the media stack is optional (AGI_HAVE_MEDIA_STACK)
// -----------------------------------------------------
// The OHOS media libraries pull in libace_napi.z.so, which needs
// libark_jsruntime.so -- symbols that exist only inside an ArkTS application
// process.  So a plain shell program that links the media stack fails at load time
// with a wall of "Error relocating ... symbol not found" and cannot run at all,
// which would take the whole on-device test harness with it.
//
// The product is the HAP, where the NAPI runtime is present by definition, so the
// fix is not to complicate the product but to keep the *test harness* free of the
// media stack: this header and the provider behind it are compiled only when
// AGI_HAVE_MEDIA_STACK is defined.  With it off, agi_audio_open() still serves WAV
// through Aegisub's own reader and reports compressed formats as undecodable.
//
// Contract
// --------
// Implementations must return a provider in whatever layout the container holds;
// agi_audio_c_api.cpp puts the normalising (convert) stack on top, so no bit-depth
// or channel handling belongs here.
//
// Return nullptr when the file cannot be decoded or holds no audio track.  Set
// `*out_tracks` to the number of audio tracks found, which lets the caller tell
// "this file has no audio" apart from "this file could not be opened" -- a
// distinction that matters for a video with no soundtrack.

#pragma once

#include <libaegisub/audio/provider.h>
#include <libaegisub/fs.h>

#include <cstdint>
#include <memory>

/// Decode `path` using the platform media stack (OH_AVSource + OH_AVDemuxer +
/// OH_AudioCodec).
///
/// Only available when AGI_HAVE_MEDIA_STACK is defined; see the file comment.
///
/// @param out_tracks  Receives the number of audio tracks discovered, or 0.
std::unique_ptr<agi::AudioProvider> CreateAVCodecAudioProvider(agi::fs::path const &path,
                                                              int64_t *out_tracks);

// One minute of container padding beyond 30:00; at most 2,976,000 bytes per envelope.
constexpr int kWaveMaxDurationMs = 31 * 60 * 1000;
constexpr int kWaveMaxColumns = kWaveMaxDurationMs / 5;
constexpr bool ValidWaveRequest(int duration_ms, int columns) {
	return duration_ms >= 1 && duration_ms <= kWaveMaxDurationMs &&
	       columns >= 1 && columns <= kWaveMaxColumns;
}

/// Sync-only waveform from a borrowed read-only descriptor. Caller supplies 2 * columns floats.
bool DecodeAVCodecPeaks(int fd, int duration_ms, int columns, float *values);
