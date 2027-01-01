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
#include <string>
#include <vector>

/// Decode `path` using the platform media stack (OH_AVSource + OH_AVDemuxer +
/// OH_AudioCodec).
///
/// Only available when AGI_HAVE_MEDIA_STACK is defined; see the file comment.
///
/// @param out_tracks  Receives the number of audio tracks discovered, or 0.
std::unique_ptr<agi::AudioProvider> CreateAVCodecAudioProvider(agi::fs::path const &path,
                                                              int64_t *out_tracks);

// Three hours of media plus one minute of container padding.  The peak envelope is
// bounded at 2,172,000 columns * 2 floats = 17.4 MB; the middle of a three-hour film
// is decoded without ever materialising its PCM (which would be gigabytes).
constexpr int kWaveMaxDurationMs = 3 * 60 * 60 * 1000 + 60 * 1000;
constexpr int kWaveMaxColumns = kWaveMaxDurationMs / 5;
constexpr bool ValidWaveRequest(int duration_ms, int columns) {
	return duration_ms >= 1 && duration_ms <= kWaveMaxDurationMs &&
	       columns >= 1 && columns <= kWaveMaxColumns;
}

/// Sync-only one-shot waveform from a borrowed read-only descriptor.  Kept for callers
/// that only need a small clip; MediaDeck uses the incremental job below.
bool DecodeAVCodecPeaks(int fd, int duration_ms, int columns, float *values);

// ---------------------------------------------------------------------------
// Incremental waveform jobs
// ---------------------------------------------------------------------------
// A long video cannot be decoded inside one TaskPool task: the synchronous codec
// call runs for minutes, cannot be preempted by ArkTS, and switching videos would
// wait for it.  A job therefore owns one decoder and advances for a bounded time per
// call.  It is still a single pass over the track, so peaks stay aligned with the file
// start without relying on demuxer seek accuracy, and no decoded PCM is retained.
//
// Only one job is live per process.  The descriptor passed to WaveJobStart is
// duplicated immediately, so the caller may close its own descriptor as soon as the
// call returns.  The heavy codec state lives in the module's shared library state,
// not in a JS object, and is addressed by the integer id returned here.  ArkTS must
// never pass such a native handle between runtimes.

/// Completion of one bounded step.
struct WaveJobStepResult {
	bool done = false;
	bool cancelled = false;
	/// Newly finalised column range, [from_column, to_column).
	int from_column = 0;
	int to_column = 0;
	std::vector<uint8_t> spectrum;
};

/// Start a job.  Returns a positive id, or 0 on failure with `error` filled in.
int32_t WaveJobStart(int fd, int duration_ms, int columns, std::string *error,
                     int audio_track = -1, bool spectrum = false);

// Worker only. Release after the last step or when cancelled.
struct MediaKeyResult {
	int32_t scanned_ms = 0; // Highest valid video PTS in this slice, not a seek target.
	std::vector<int32_t> times;  // Incremental sync samples.
	std::vector<int32_t> frames; // Full, sorted PTS only on confirmed EOS.
	std::string codec;
	double fps = 0;
	int32_t width = 0, height = 0;
	bool done = false;
};

int32_t MediaKeyStart(int fd, int track);
bool MediaKeyStep(int32_t id, MediaKeyResult &result);
void MediaKeyRelease(int32_t id);

/// Advance for at most `budget_ms`.  Returns false on a decoder failure.  `done` is
/// set both when all columns are filled and when the stream ends early; `cancelled`
/// when WaveJobCancel was seen.  Columns finalised by this step are available through
/// WaveJobCopy until the job is released.
bool WaveJobStep(int32_t job_id, int budget_ms, WaveJobStepResult *result, std::string *error);

/// Copy [from_column, to_column) of the job's peaks into `out` (2 floats per column).
bool WaveJobCopy(int32_t job_id, int from_column, int to_column, float *out);

/// Request cancellation.  Never blocks and never destroys a job a worker is using:
/// WaveJobStep observes the flag at its next poll and returns `cancelled`.  Safe to
/// call from the UI thread while a TaskPool worker is inside WaveJobStep.
void WaveJobCancel(int32_t job_id);

/// Release a job once its step has returned.  No-op while a step is running or when
/// the id does not match; the next WaveJobStart also replaces an idle stale job.
void WaveJobRelease(int32_t job_id);
