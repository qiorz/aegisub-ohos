// Aegisub on OHOS -- the platform decoder for audio that Aegisub's own RIFF
// reader cannot handle (MP3, AAC, FLAC, Vorbis, Opus, ...).
//
// Why the platform decoder and not a vendored one
// ----------------------------------------------
// OHOS exposes a complete demux + decode pipeline in the NDK, so nothing is
// vendored: OH_AVSource opens the container, OH_AVDemuxer pulls the audio track's
// samples, and OH_AudioCodec turns them into PCM.  This keeps the port from
// carrying a second copy of every codec the desktop version delegates to FFmpeg.
//
// Why the mode and the call ordering are probed rather than assumed
// ----------------------------------------------------------------
// OH_AudioCodec is normally asynchronous (callbacks) with an opt-in synchronous mode
// (API 20+) that would be much simpler for a one-shot whole-file decode.  Three
// assumptions about this device turned out to be wrong:
//
//   * that the decoder accepts OH_MD_KEY_ENABLE_SYNC_MODE, because the encoder does
//     -- it does not;
//   * that a Configure failure could be retried after a Reset -- the handle is left
//     unusable, so the next call reports AV_ERR_INVALID_VAL and looks like its own,
//     unrelated failure;
//   * that RegisterCallback only has to precede Prepare -- on this device it fails
//     with AV_ERR_INVALID_VAL on a Configured codec as well.
//
// So probe_configuration() enumerates the combinations on freshly created codecs and
// reports which one the device accepts.  Enumerating costs one extra round trip and
// removes the guesswork entirely, which is the better trade for an API whose error
// codes do not distinguish "wrong order" from "invalid argument".
//
// The decode is eager: agi::AudioProvider is a synchronous random-access interface,
// so the whole file is materialised up front and served from memory.
//
// Compiled only where the media stack is linkable; see provider_avcodec.h.

#include "provider_avcodec.h"

#ifndef AGI_HAVE_MEDIA_STACK

// Without the media stack, WAV still works through Aegisub's own reader.  This
// reports honestly that nothing else is available rather than pretending a
// compressed file was empty.
#include <libaegisub/audio/provider.h>
#include <libaegisub/fs.h>

#include <memory>

std::unique_ptr<agi::AudioProvider> CreateAVCodecAudioProvider(agi::fs::path const &path,
                                                              int64_t *out_tracks) {
	(void)path;
	if (out_tracks)
		*out_tracks = 0;
	return nullptr;
}

bool DecodeAVCodecPeaks(int, int, int, float *) { return false; }

#else // AGI_HAVE_MEDIA_STACK

#include "media_spectrum.h"

#include <libaegisub/audio/provider.h>
#include <libaegisub/exception.h>
#include <libaegisub/fs.h>

#include <multimedia/player_framework/native_avbuffer.h>
#include <multimedia/player_framework/native_avcodec_audiocodec.h>
#include <multimedia/player_framework/native_avcodec_base.h>
#include <multimedia/player_framework/native_avdemuxer.h>
#include <multimedia/player_framework/native_averrors.h>
#include <multimedia/player_framework/native_avformat.h>
#include <multimedia/player_framework/native_avsource.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

/// Destroys a codec handle; used as the deleter for every owning pointer below.
void destroy_codec(OH_AVCodec *c) {
	if (c)
		OH_AudioCodec_Destroy(c);
}

using CodecPtr = std::unique_ptr<OH_AVCodec, void (*)(OH_AVCodec *)>;

struct SourceGuard {
	OH_AVSource *p = nullptr;
	~SourceGuard() { if (p) OH_AVSource_Destroy(p); }
};

struct DemuxerGuard {
	OH_AVDemuxer *p = nullptr;
	~DemuxerGuard() { if (p) OH_AVDemuxer_Destroy(p); }
};

struct FormatGuard {
	OH_AVFormat *p = nullptr;
	~FormatGuard() { if (p) OH_AVFormat_Destroy(p); }
};

struct FdGuard {
	int fd = -1;
	~FdGuard() { if (fd >= 0) close(fd); }
};

/// PCM produced by the decoder, in whatever layout the codec reported.
struct DecodedAudio {
	std::vector<uint8_t> bytes;
	int channels = 0;
	int sample_rate = 0;
	/// Bytes per sample *per channel*, matching AudioProvider::bytes_per_sample.
	int bytes_per_sample = 0;
	bool is_float = false;
};

/// Map a sample-format enum onto the provider's vocabulary.
///
/// Planar layouts (the *P members) are refused rather than handled: the provider
/// interface is interleaved, and treating a planar buffer as interleaved produces
/// noise with no hint about why, whereas refusing names the format.
bool describe_sample_format(int32_t format, int *bytes_per_sample, bool *is_float,
                            const char **name) {
	switch (format) {
		case SAMPLE_U8:    *bytes_per_sample = 1; *is_float = false; *name = "U8";    return true;
		case SAMPLE_S16LE: *bytes_per_sample = 2; *is_float = false; *name = "S16LE"; return true;
		case SAMPLE_S24LE: *bytes_per_sample = 3; *is_float = false; *name = "S24LE"; return true;
		case SAMPLE_S32LE: *bytes_per_sample = 4; *is_float = false; *name = "S32LE"; return true;
		case SAMPLE_F32LE: *bytes_per_sample = 4; *is_float = true;  *name = "F32LE"; return true;
		case SAMPLE_U8P:   *name = "U8P (planar)";  return false;
		case SAMPLE_S16P:  *name = "S16P (planar)"; return false;
		case SAMPLE_S24P:  *name = "S24P (planar)"; return false;
		case SAMPLE_S32P:  *name = "S32P (planar)"; return false;
		case SAMPLE_F32P:  *name = "F32P (planar)"; return false;
		default:           *name = "unknown";       return false;
	}
}

/// Serve an in-memory PCM buffer through the agi::AudioProvider interface.
///
/// Deliberately separate from libaegisub/audio/provider_ram.cpp: that one fills
/// itself from a background thread and returns zeroes for anything the thread has not
/// reached yet, relying on a waiting layer above it to hide that.  Here the decode is
/// already finished, so the whole buffer is available immediately.
class DecodedPCMProvider final : public agi::AudioProvider {
	std::shared_ptr<DecodedAudio const> audio;

public:
	explicit DecodedPCMProvider(std::shared_ptr<DecodedAudio const> decoded)
	: audio(std::move(decoded)) {
		channels = audio->channels;
		sample_rate = audio->sample_rate;
		bytes_per_sample = audio->bytes_per_sample;
		float_samples = audio->is_float;

		const int frame_bytes = channels * bytes_per_sample;
		num_samples = frame_bytes > 0
			? static_cast<int64_t>(audio->bytes.size()) / frame_bytes
			: 0;
		decoded_samples = num_samples;
	}

protected:
	void FillBuffer(void *buf, int64_t start, int64_t count) const override {
		const int frame_bytes = channels * bytes_per_sample;
		const int64_t offset = start * frame_bytes;
		const int64_t wanted = count * frame_bytes;

		if (frame_bytes <= 0 || offset < 0 || wanted <= 0) {
			ZeroFill(buf, count);
			return;
		}

		const int64_t available = static_cast<int64_t>(audio->bytes.size());
		if (offset >= available) {
			ZeroFill(buf, count);
			return;
		}

		const int64_t readable = (offset + wanted <= available) ? wanted : available - offset;
		std::memcpy(buf, audio->bytes.data() + offset, static_cast<size_t>(readable));
		if (readable < wanted) {
			// ZeroFill takes a sample count, so the remainder is expressed in whole
			// frames rather than bytes.
			ZeroFill(static_cast<uint8_t *>(buf) + readable, (wanted - readable) / frame_bytes);
		}
	}
};

/// Find the requested audio track (legacy callers default to the first).
///
/// OH_MD_KEY_TRACK_TYPE is an int32 (OH_MediaType), NOT a string, while the codec is
/// named by OH_MD_KEY_CODEC_MIME (char*).  Getting that pair backwards is the most
/// common mistake with this API, and it fails by finding no track at all.
bool find_audio_track(OH_AVSource *source, uint32_t *out_index, std::string *out_mime,
                      int32_t *out_rate, int32_t *out_channels, int requested = -1) {
	FormatGuard source_format;
	source_format.p = OH_AVSource_GetSourceFormat(source);
	if (!source_format.p)
		return false;

	int32_t track_count = 0;
	if (!OH_AVFormat_GetIntValue(source_format.p, OH_MD_KEY_TRACK_COUNT, &track_count))
		return false;

	for (int32_t i = 0; i < track_count; ++i) {
		if (requested >= 0 && i != requested) continue;
		FormatGuard track_format;
		track_format.p = OH_AVSource_GetTrackFormat(source, static_cast<uint32_t>(i));
		if (!track_format.p)
			continue;

		int32_t type = -1;
		if (!OH_AVFormat_GetIntValue(track_format.p, OH_MD_KEY_TRACK_TYPE, &type))
			continue;
		if (type != MEDIA_TYPE_AUD)
			continue;

		const char *mime = nullptr;
		if (!OH_AVFormat_GetStringValue(track_format.p, OH_MD_KEY_CODEC_MIME, &mime) || !mime)
			continue;

		int32_t rate = 0;
		int32_t channels = 0;
		OH_AVFormat_GetIntValue(track_format.p, OH_MD_KEY_AUD_SAMPLE_RATE, &rate);
		OH_AVFormat_GetIntValue(track_format.p, OH_MD_KEY_AUD_CHANNEL_COUNT, &channels);

		*out_index = static_cast<uint32_t>(i);
		*out_mime = mime;
		*out_rate = rate;
		*out_channels = channels;
		return true;
	}

	return false;
}

/// Upper bound on decoded output.
///
/// A codec that never signals EOS would otherwise grow the buffer until the process
/// died, taking the whole application with it and leaving no diagnostic.
///
/// **Lowered from 1 GiB to 256 MiB to test a hypothesis, and kept because it is the better bound anyway.**
/// Both files on the test device hit the old cap exactly -- 29 075 456 samples at 44.1 kHz is about 1 GiB
/// decoded -- so the cap, not the file, decided how much memory the audio path asked for.  The crash that
/// follows a close resisted six rounds of investigation: every step of `closeVideoSample` and `closeAudio`
/// ran to completion, the descriptor close succeeded, and the probe function returned normally -- and then
/// the process died about twenty seconds later.  Meanwhile `--ps norelease`, which only skips the free,
/// survived.  A large free followed by a late fault is the shape of something still reading the buffer.
///
/// 256 MiB is 24 minutes of 44.1 kHz float stereo, which is longer than any subtitle source needs, so this
/// is not purely a diagnostic: it is a bound that does not let one audio track take a quarter of the
/// device's memory.
constexpr size_t kMaxDecodedBytes = 256u << 20;


/// State shared with the decode callbacks.
///
/// The callbacks may not block or call back into the codec, so they only touch this
/// under its mutex and signal the waiting thread.  The caller blocks until the output
/// EOS arrives, an error is reported, or a deadline passes; the deadline matters
/// because a callback that never fires would otherwise hang the caller.
struct AsyncDecode {
	std::mutex mutex;
	std::condition_variable cv;

	OH_AVDemuxer *demuxer = nullptr;
	uint32_t track = 0;

	std::vector<uint8_t> bytes;
	bool output_done = false;
	bool failed = false;
	std::string error;
};

void async_on_error(OH_AVCodec *, int32_t error_code, void *user) {
	auto *state = static_cast<AsyncDecode *>(user);
	std::lock_guard<std::mutex> lock(state->mutex);
	state->failed = true;
	state->error = "the decoder reported error " + std::to_string(error_code);
	state->cv.notify_all();
}

/// Present only because RegisterCallback requires a non-null pointer for every member.
///
/// It fires when the rate, channel count or sample format changes mid-stream.  The
/// samples already collected keep their original framing and there is no way to
/// reframe them without re-decoding, so the only useful action is to read the new
/// description for the record; the alternative -- refusing every file that changes
/// layout mid-stream -- would reject working audio for no benefit.
void async_on_stream_changed(OH_AVCodec *, OH_AVFormat *, void *) { }

void async_on_new_output(OH_AVCodec *codec, uint32_t index, OH_AVBuffer *buffer, void *user) {
	auto *state = static_cast<AsyncDecode *>(user);

	{
		std::lock_guard<std::mutex> lock(state->mutex);

		if (buffer && state->bytes.size() < kMaxDecodedBytes) {
			OH_AVCodecBufferAttr attr = {};
			if (OH_AVBuffer_GetBufferAttr(buffer, &attr) == AV_ERR_OK) {
				const uint8_t *addr = OH_AVBuffer_GetAddr(buffer);
				if (addr && attr.size > 0) {
					const size_t at = state->bytes.size();
					state->bytes.resize(at + static_cast<size_t>(attr.size));
					std::memcpy(state->bytes.data() + at, addr + attr.offset,
					            static_cast<size_t>(attr.size));
				}
				// EOS is a buffer flag, not an error code, and it is tested as a bit
				// because other flags may be OR-ed in.
				if (attr.flags & AVCODEC_BUFFER_FLAGS_EOS)
					state->output_done = true;
			}
		}

		if (state->bytes.size() >= kMaxDecodedBytes && !state->output_done) {
			state->failed = true;
			state->error = "the decoder produced over 1 GiB of PCM without signalling EOS";
		}
	}

	// Release outside the lock: the codec may deliver the next buffer on another
	// thread while this call runs, and holding the mutex across it would serialise the
	// decode against itself.
	OH_AudioCodec_FreeOutputBuffer(codec, index);

	std::lock_guard<std::mutex> lock(state->mutex);
	state->cv.notify_all();
}

void async_on_need_input(OH_AVCodec *codec, uint32_t index, OH_AVBuffer *buffer, void *user) {
	auto *state = static_cast<AsyncDecode *>(user);

	// The demuxer writes straight into the codec's own buffer.  At end of file it
	// reports AV_ERR_UNKNOWN -- there is no EOS error code -- and that is the signal to
	// push an empty buffer flagged as EOS.  Without that push the decoder waits
	// forever, which is the failure this handshake exists to avoid.
	//
	// The demuxer call stays outside the lock because it can block on file I/O, and the
	// error callback must remain free to report a failure meanwhile.
	const OH_AVErrCode read = OH_AVDemuxer_ReadSampleBuffer(state->demuxer, state->track, buffer);

	std::lock_guard<std::mutex> lock(state->mutex);
	if (state->failed)
		return;

	if (read != AV_ERR_OK) {
		OH_AVCodecBufferAttr attr = {};
		attr.size = 0;
		attr.flags = AVCODEC_BUFFER_FLAGS_EOS;
		OH_AVBuffer_SetBufferAttr(buffer, &attr);
	}

	if (OH_AudioCodec_PushInputBuffer(codec, index) != AV_ERR_OK) {
		state->failed = true;
		state->error = "PushInputBuffer failed";
		state->cv.notify_all();
	}
}

/// Install the decode callbacks.
///
/// EVERY function pointer must be non-null.  That is the whole reason this file went
/// through four rounds of on-device probing: RegisterCallback rejects a struct with a
/// null member with AV_ERR_INVALID_VAL (3), which is indistinguishable from a bad
/// argument or a wrong call order, and the documentation says nothing about it.  A
/// measured comparison settled it:
///
///     decoder, all-null callbacks                     -> 3
///     decoder, onError + onStreamChanged + io + out   -> 0
///
/// onStreamChanged therefore cannot simply be left null to mean "not interested"; it
/// needs a body that does nothing.
bool install_callbacks(OH_AVCodec *codec, AsyncDecode *state, std::string *error) {
	OH_AVCodecCallback callbacks = {};
	callbacks.onError = async_on_error;
	callbacks.onStreamChanged = async_on_stream_changed;
	callbacks.onNeedInputBuffer = async_on_need_input;
	callbacks.onNewOutputBuffer = async_on_new_output;

	const OH_AVErrCode rc = OH_AudioCodec_RegisterCallback(codec, callbacks, state);
	if (rc != AV_ERR_OK) {
		*error = "OH_AudioCodec_RegisterCallback failed with "
		       + std::to_string(static_cast<int>(rc));
		return false;
	}
	return true;
}

/// A TaskPool request owns only the envelope. Each codec buffer is consumed
/// before its index is returned. Include every frame intersecting a column,
/// sharing only fractional boundaries. The final column ends at ceil(total).
struct StreamingPeaks {
	int duration_ms;
	int columns;
	float *values;
	int column = 0;
	int64_t frames = 0;
	MediaSpectrum *spectrum = nullptr;
	int64_t delay_us = 0;

	// Request S16LE, but honor other interleaved formats a codec reports.
	static int sample16(DecodedAudio const &pcm, const uint8_t *p) {
		if (pcm.is_float) {
			float value;
			std::memcpy(&value, p, sizeof(value));
			if (value != value) return 0;
			return static_cast<int>(std::clamp(value * 32768.0f, -32768.0f, 32767.0f));
		}
		if (pcm.bytes_per_sample == 1) return (int(*p) - 128) * 256;
		// Keep the high two bytes of signed 16/24/32-bit little-endian PCM.
		p += pcm.bytes_per_sample - 2;
		return static_cast<int16_t>(p[0] | (int(p[1]) << 8));
	}

	bool append(DecodedAudio const &pcm, const uint8_t *data, int32_t size) {
		if (pcm.channels < 1 || pcm.channels > 32 || pcm.sample_rate < 1 || pcm.sample_rate > 768000 ||
		    pcm.bytes_per_sample < 1 || pcm.bytes_per_sample > 4) return false;
		const int frame_bytes = pcm.bytes_per_sample * pcm.channels;
		if (size < 0 || size % frame_bytes || (pcm.is_float && pcm.bytes_per_sample != 4)) return false;
		// Align alternate tracks starting later than the video to the player timeline.
		// Wait for the first real output layout before converting to sample frames.
		if (!frames && delay_us > 0 && delay_us < int64_t(duration_ms) * 1000) {
			frames = delay_us * pcm.sample_rate / 1000000;
			column = static_cast<int>(delay_us * columns / (int64_t(duration_ms) * 1000));
			if (spectrum) spectrum->startAt(frames, pcm.sample_rate);
			delay_us = 0;
		}
		const int64_t end = frames + size / frame_bytes;
		const int64_t numerator = int64_t(duration_ms) * pcm.sample_rate;
		const int64_t denominator = int64_t(columns) * 1000;
		// Fractional column boundaries duplicate samples for peaks; FFT consumes each once.
		int64_t next_sample = frames;
		// Split numerator = q * denominator + r before multiplying by the column.
		// A three-hour film at 768 kHz has column * numerator > 2^63, which would
		// overflow the direct formula; the decomposed form stays well inside int64_t
		// (column * r <= 4.8e15) and is exactly the same rational mapping.
		const int64_t q = numerator / denominator;
		const int64_t r = numerator % denominator;
		while (column < columns) {
			const int64_t col = column;
			const int64_t first = col * q + (col * r) / denominator;
			if (first >= end) break;
			const int64_t next_column = col + 1;
			const int64_t last = next_column * q + (next_column * r + denominator - 1) / denominator;
			float &low = values[column * 2];
			float &high = values[column * 2 + 1];
			for (int64_t i = std::max(first, frames); i < std::min(last, end); ++i) {
				const uint8_t *frame = data + (i - frames) * frame_bytes;
				int sum = 0;
				for (int c = 0; c < pcm.channels; ++c)
					sum += sample16(pcm, frame + pcm.bytes_per_sample * c);
				const float mono = (sum / pcm.channels) / 32768.0f;
				if (spectrum && i >= next_sample) {
					spectrum->push(mono, pcm.sample_rate);
					next_sample = i + 1;
				}
				low = std::min(low, mono);
				high = std::max(high, mono);
			}
			if (last > end) break;
			++column;
		}
		frames = end;
		return true;
	}
};

/// Decode the whole track through the synchronous interface.
///
/// Straight-line and therefore much easier to reason about than the callback path: no
/// second thread, no handshake, and no way to deadlock.  It needs
/// OH_MD_KEY_ENABLE_SYNC_MODE to have been accepted, which probe_configuration reports.
bool decode_sync(OH_AVCodec *codec, OH_AVDemuxer *demuxer, uint32_t track, DecodedAudio *out,
                 std::string *error, StreamingPeaks *peaks = nullptr) {
	// ---------------------------------------------------------------------
	// Every way out of this function stops the codec, including the failures.
	// ---------------------------------------------------------------------
	// The early returns below used to leave a **started** codec behind, and the caller destroys it after
	// the return.  `OH_AudioCodec_Destroy` on a running codec is not defined to work -- the comment at the
	// normal exit says exactly that, and it was applied only to the normal exit.  The symptom fits: the
	// load reports success, and the process dies of a SIGSEGV about twenty seconds later, which is the kind
	// of delay a codec's own worker thread produces when it is torn down underneath it.
	//
	// A scope guard rather than a `Stop` before each return: the returns are five and will become six, and
	// the rule "stop before destroying" is one this function cannot be trusted to remember.
	struct StopOnExit {
		OH_AVCodec *codec = nullptr;
		bool started = false;
		~StopOnExit() {
			if (started && codec)
				OH_AudioCodec_Stop(codec);
		}
	} stopped;
	stopped.codec = codec;

	if (OH_AudioCodec_Prepare(codec) != AV_ERR_OK) {
		*error = "OH_AudioCodec_Prepare failed";
		return false;
	}
	if (OH_AudioCodec_Start(codec) != AV_ERR_OK) {
		*error = "OH_AudioCodec_Start failed";
		return false;
	}
	stopped.started = true;

	// A stream change may supply the actual sample rate after the first push.
	auto read_layout = [&]() -> bool {
		FormatGuard description;
		description.p = OH_AudioCodec_GetOutputDescription(codec);
		if (description.p) {
			int32_t rate = 0, channels = 0, sample_format = SAMPLE_S16LE;
			OH_AVFormat_GetIntValue(description.p, OH_MD_KEY_AUD_SAMPLE_RATE, &rate);
			OH_AVFormat_GetIntValue(description.p, OH_MD_KEY_AUD_CHANNEL_COUNT, &channels);
			OH_AVFormat_GetIntValue(description.p, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, &sample_format);

			if (rate > 0) out->sample_rate = rate;
			if (channels > 0) out->channels = channels;

			const char *name = "unknown";
			if (!describe_sample_format(sample_format, &out->bytes_per_sample, &out->is_float,
			                            &name)) {
				*error = std::string("unsupported decoder output format: ") + name;
				return false;
			}
		}
		if (out->channels <= 0 || out->sample_rate <= 0) {
			*error = "the decoder did not report a usable PCM layout";
			return false;
		}
		return true;
	};
	if (!read_layout()) return false;

	const int64_t timeout_us = 2000;   // 2 ms per poll; the loop is bounded by the file
	bool input_done = false;
	bool output_done = false;
	int stalled_polls = 0;
	using Clock = std::chrono::steady_clock;
	// Leave headroom under TaskPool’s 180 s synchronous task limit for setup and teardown.
	const auto deadline = Clock::now() + std::chrono::seconds(150);
	auto progress = Clock::now();

	while (!output_done) {
		if (peaks) {
			const auto now = Clock::now();
			if (now >= deadline || now - progress >= std::chrono::seconds(10)) {
				*error = "waveform decoder timed out";
				return false;
			}
		}
		// --- input ----------------------------------------------------------
		if (!input_done) {
			uint32_t index = 0;
			const OH_AVErrCode rc = OH_AudioCodec_QueryInputBuffer(codec, &index, timeout_us);

			if (rc == AV_ERR_TRY_AGAIN_LATER || rc == AV_ERR_STREAM_CHANGED) {
				// Nothing to do this instant; the output half below still progresses.
			}
			else if (rc == AV_ERR_OK) {
				OH_AVBuffer *buffer = OH_AudioCodec_GetInputBuffer(codec, index);
				if (!buffer) {
					*error = "GetInputBuffer returned null for index " + std::to_string(index);
					return false;
				}

				// The demuxer writes straight into the codec's own buffer.  At end of
				// file it reports AV_ERR_UNKNOWN -- there is no EOS error code -- and
				// that is the signal to push an empty buffer flagged as EOS.  Without
				// that push the decoder waits forever.
				const OH_AVErrCode read = OH_AVDemuxer_ReadSampleBuffer(demuxer, track, buffer);
				OH_AVCodecBufferAttr attr = {};
				if (read != AV_ERR_OK) {
					if (peaks && read != AV_ERR_UNKNOWN) return false;
					attr.flags = AVCODEC_BUFFER_FLAGS_EOS;
					if (OH_AVBuffer_SetBufferAttr(buffer, &attr) != AV_ERR_OK) {
						*error = "could not mark end of stream";
						return false;
					}
				} else if (peaks && OH_AVBuffer_GetBufferAttr(buffer, &attr) != AV_ERR_OK) {
					*error = "could not read input buffer flags";
					return false;
				}
				input_done = (attr.flags & AVCODEC_BUFFER_FLAGS_EOS) != 0;

				if (OH_AudioCodec_PushInputBuffer(codec, index) != AV_ERR_OK) {
					*error = "PushInputBuffer failed";
					return false;
				}
			}
			else {
				*error = "QueryInputBuffer failed with " + std::to_string(static_cast<int>(rc));
				return false;
			}
		}

		// --- output ---------------------------------------------------------
		uint32_t index = 0;
		const OH_AVErrCode rc = OH_AudioCodec_QueryOutputBuffer(codec, &index, timeout_us);

		if (rc == AV_ERR_TRY_AGAIN_LATER) {
			// Bounded: a codec that stops producing must not spin forever, because that
			// hangs the caller instead of reporting a failure.
			if (++stalled_polls > 20000) {
				*error = "the decoder stopped producing output";
				return false;
			}
			continue;
		}
		if (rc == AV_ERR_STREAM_CHANGED) {
			if (peaks) {
				const int rate = out->sample_rate;
				if (!read_layout() || (peaks->frames && out->sample_rate != rate)) return false;
			}
			continue;
		}
		if (rc != AV_ERR_OK) {
			*error = "QueryOutputBuffer failed with " + std::to_string(static_cast<int>(rc));
			return false;
		}

		stalled_polls = 0;
		OH_AVBuffer *buffer = OH_AudioCodec_GetOutputBuffer(codec, index);
		if (peaks) {
			// No callbacks or allocations: consume here and free exactly once, even
			// for EOS or a malformed description. StopOnExit runs after release.
			OH_AVCodecBufferAttr attr = {};
			bool valid = buffer && OH_AVBuffer_GetBufferAttr(buffer, &attr) == AV_ERR_OK && attr.size >= 0;
			if (valid && attr.size > 0) {
				const uint8_t *addr = OH_AVBuffer_GetAddr(buffer);
				const int32_t capacity = OH_AVBuffer_GetCapacity(buffer);
				valid = addr && attr.offset >= 0 && capacity >= attr.offset &&
				        attr.size <= capacity - attr.offset && peaks->append(*out, addr + attr.offset, attr.size);
				if (valid) progress = Clock::now();
			}
			if (OH_AudioCodec_FreeOutputBuffer(codec, index) != AV_ERR_OK || !valid) return false;
			output_done = (attr.flags & AVCODEC_BUFFER_FLAGS_EOS) || peaks->column == peaks->columns;
			continue;
		}
		if (buffer) {
			OH_AVCodecBufferAttr attr = {};
			if (OH_AVBuffer_GetBufferAttr(buffer, &attr) == AV_ERR_OK) {
				const uint8_t *addr = OH_AVBuffer_GetAddr(buffer);
				if (addr && attr.size > 0 && out->bytes.size() < kMaxDecodedBytes) {
					const size_t at = out->bytes.size();
					out->bytes.resize(at + static_cast<size_t>(attr.size));
					std::memcpy(out->bytes.data() + at, addr + attr.offset,
					            static_cast<size_t>(attr.size));
				}
				// EOS is a buffer flag, not an error code, tested as a bit because other
				// flags may be OR-ed in.
				if (attr.flags & AVCODEC_BUFFER_FLAGS_EOS)
					output_done = true;
			}
		}

		// Always release, including the EOS buffer: failing to free stalls the pipeline
		// on the next query.
		OH_AudioCodec_FreeOutputBuffer(codec, index);
	}

	// Stop explicitly: Destroy on a running codec is not defined to work.  The guard above also stops it,
	// and stopping twice is harmless -- this line is kept because it documents the requirement where the
	// requirement is met.
	OH_AudioCodec_Stop(codec);
	stopped.started = false;
	return true;
}

/// What the probe found.
struct ProbeResult {
	bool ok = false;
	/// True when the accepted configuration was reached with the callbacks already
	/// installed, which is what the asynchronous loop needs.
	bool async_ready = false;
	/// True when the accepted configuration requested synchronous mode.
	bool sync_mode = false;
	/// A transcript of every attempt and its error code, so a failure on another device
	/// is diagnosable without another build.
	std::string note;
};

/// Ask the device which call order and mode it accepts.
///
/// Every attempt runs on its own freshly created codec.  Reusing one is not possible:
/// a failed Configure leaves the handle rejecting subsequent calls with
/// AV_ERR_INVALID_VAL (3), which is indistinguishable from a bad argument and made two
/// earlier attempts look like RegisterCallback was the broken call.
///
/// `*chosen` receives the codec that is Configured and ready for Prepare.
ProbeResult probe_configuration(CodecPtr *chosen, std::string const &mime, int32_t rate,
                               int32_t channels, AsyncDecode *state) {
	ProbeResult result;

	// Build the configure format for one attempt.
	auto make_format = [&](bool with_sync) -> OH_AVFormat * {
		OH_AVFormat *f = OH_AVFormat_Create();
		if (!f)
			return nullptr;
		if (with_sync)
			OH_AVFormat_SetIntValue(f, OH_MD_KEY_ENABLE_SYNC_MODE, 1);
		// OH_MD_KEY_CODEC_MIME is mandatory: without it Configure fails with
		// AV_ERR_INVALID_VAL even though the MIME was already given to CreateByMime.
		OH_AVFormat_SetStringValue(f, OH_MD_KEY_CODEC_MIME, mime.c_str());
		if (rate > 0)
			OH_AVFormat_SetIntValue(f, OH_MD_KEY_AUD_SAMPLE_RATE, rate);
		if (channels > 0)
			OH_AVFormat_SetIntValue(f, OH_MD_KEY_AUD_CHANNEL_COUNT, channels);
		return f;
	};

	// Candidate 1 and 2: register on the fresh codec, then configure, preferring
	// synchronous mode.
	//
	// Synchronous first, deliberately.  An earlier version assumed this device refused
	// it -- the probe did report a refusal, but only because the callback struct it
	// passed had a null member, which RegisterCallback rejects regardless of mode.  With
	// a complete struct the decoder accepts synchronous mode, and the straight-line loop
	// it allows is both shorter and immune to the handshake deadlocks the callback path
	// can have.
	for (const bool with_sync : {true, false}) {
		CodecPtr fresh(OH_AudioCodec_CreateByMime(mime.c_str(), false), destroy_codec);
		if (!fresh) {
			result.note += "; create failed";
			return result;
		}

		// install_callbacks supplies a non-null pointer for every member, which
		// RegisterCallback requires.
		std::string reg_error;
		if (!install_callbacks(fresh.get(), state, &reg_error)) {
			result.note += std::string("; reg") + (with_sync ? "+sync" : "+async")
			             + "=" + reg_error;
			continue;
		}

		FormatGuard format;
		format.p = make_format(with_sync);
		if (!format.p)
			continue;

		const OH_AVErrCode cfg = OH_AudioCodec_Configure(fresh.get(), format.p);
		result.note += std::string("; reg") + (with_sync ? "+sync" : "+async")
		             + "/cfg=" + std::to_string(static_cast<int>(cfg));
		if (cfg != AV_ERR_OK)
			continue;

		result.ok = true;
		result.async_ready = true;
		result.sync_mode = with_sync;
		*chosen = std::move(fresh);
		return result;
	}

	// Candidate 3: configure first, then register.  Kept because the documented rule
	// only requires registration to precede Prepare, so a device may well accept this
	// and it is worth knowing which order actually worked.
	{
		CodecPtr fresh(OH_AudioCodec_CreateByMime(mime.c_str(), false), destroy_codec);
		if (fresh) {
			FormatGuard format;
			format.p = make_format(false);
			if (format.p) {
				const OH_AVErrCode cfg = OH_AudioCodec_Configure(fresh.get(), format.p);
				result.note += std::string("; cfg+reg/cfg=") + std::to_string(static_cast<int>(cfg));
				if (cfg == AV_ERR_OK) {
					std::string reg_error;
					if (install_callbacks(fresh.get(), state, &reg_error)) {
						result.ok = true;
						result.async_ready = true;
						result.sync_mode = false;
						*chosen = std::move(fresh);
						return result;
					}
					result.note += "/reg=" + reg_error;
				}
			}
		}
	}

	return result;
}

/// Decode every sample of `track` into `out`.
///
/// `out_detected` is set as soon as an audio track is found, which keeps "this file
/// has no audio" distinguishable from "the decode failed".  Returns false with `error`
/// filled in when the platform refuses something.
bool decode_track(OH_AVSource *source, OH_AVDemuxer *demuxer, uint32_t track,
                  std::string const &mime, DecodedAudio *out, int64_t *out_detected,
                  std::string *error) {
	*out_detected = 1;

	// The callbacks register a pointer into this, so it must outlive the decode.
	AsyncDecode state;
	state.demuxer = demuxer;
	state.track = track;

	CodecPtr codec(nullptr, destroy_codec);
	const ProbeResult probe =
		probe_configuration(&codec, mime, out->sample_rate, out->channels, &state);

	if (!probe.ok) {
		*error = "could not configure the decoder" + probe.note;
		return false;
	}
	if (!probe.async_ready) {
		*error = "the decoder accepted a configuration but no callbacks" + probe.note;
		return false;
	}
	if (probe.sync_mode) {
		// Synchronous mode is preferred where available: the pull loop is shorter than
		// the callback handshake and cannot deadlock.  Both paths therefore exist, and
		// which one runs is decided by what the device accepted.
		return decode_sync(codec.get(), demuxer, track, out, error);
	}

	if (OH_AudioCodec_Prepare(codec.get()) != AV_ERR_OK) {
		*error = "OH_AudioCodec_Prepare failed";
		return false;
	}

	if (OH_AudioCodec_Start(codec.get()) != AV_ERR_OK) {
		*error = "OH_AudioCodec_Start failed";
		return false;
	}

	// Learn the real PCM layout now that the codec is running: nothing was requested,
	// so the codec decides, and assuming a layout would produce noise whose cause is
	// invisible downstream.
	{
		FormatGuard description;
		description.p = OH_AudioCodec_GetOutputDescription(codec.get());
		if (description.p) {
			int32_t rate = 0, channels = 0, sample_format = SAMPLE_S16LE;
			OH_AVFormat_GetIntValue(description.p, OH_MD_KEY_AUD_SAMPLE_RATE, &rate);
			OH_AVFormat_GetIntValue(description.p, OH_MD_KEY_AUD_CHANNEL_COUNT, &channels);
			OH_AVFormat_GetIntValue(description.p, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, &sample_format);

			if (rate > 0) out->sample_rate = rate;
			if (channels > 0) out->channels = channels;

			const char *name = "unknown";
			if (!describe_sample_format(sample_format, &out->bytes_per_sample, &out->is_float,
			                            &name)) {
				*error = std::string("unsupported decoder output format: ") + name;
				return false;
			}
		}
	}

	if (out->channels <= 0 || out->sample_rate <= 0) {
		*error = "the decoder did not report a usable PCM layout";
		return false;
	}
	(void)source;

	{
		std::unique_lock<std::mutex> lock(state.mutex);
		// Bounded wait: a decoder that never delivers EOS must fail rather than hang the
		// caller.  Two minutes is far longer than any file here needs and is still
		// finite.
		const bool finished = state.cv.wait_for(lock, std::chrono::seconds(120), [&] {
			return state.output_done || state.failed;
		});
		if (!finished) {
			*error = "the decoder did not finish within 120 s";
			return false;
		}
		if (state.failed) {
			*error = state.error;
			return false;
		}
	}

	out->bytes = std::move(state.bytes);

	// Stop explicitly: Destroy on a running codec is not defined to work.
	OH_AudioCodec_Stop(codec.get());
	return true;
}

std::shared_ptr<DecodedAudio> decode_file(const char *filename, int64_t *out_tracks, StreamingPeaks *peaks, int source_fd = -1) {
	if (out_tracks)
		*out_tracks = 0;

	// There is no path-based source constructor: the file is opened here and the
	// descriptor handed over with offset 0 and the real size, since the header warns
	// that anything else risks undiagnosable demux failures.
	FdGuard fd;
	fd.fd = source_fd >= 0 ? dup(source_fd) : open(filename, O_RDONLY);
	if (fd.fd < 0)
		return nullptr;

	struct stat st = {};
	if (fstat(fd.fd, &st) != 0 || st.st_size <= 0)
		return nullptr;

	SourceGuard source;
	source.p = OH_AVSource_CreateWithFD(fd.fd, 0, static_cast<int64_t>(st.st_size));
	if (!source.p)
		return nullptr;

	DemuxerGuard demuxer;
	demuxer.p = OH_AVDemuxer_CreateWithSource(source.p);
	if (!demuxer.p)
		return nullptr;

	uint32_t track = 0;
	std::string mime;
	int32_t track_rate = 0;
	int32_t track_channels = 0;
	if (!find_audio_track(source.p, &track, &mime, &track_rate, &track_channels))
		return nullptr;   // no audio track; *out_tracks stays 0 so the caller can say so

	// Selecting the track is mandatory before any read.
	if (OH_AVDemuxer_SelectTrackByID(demuxer.p, track) != AV_ERR_OK)
		return nullptr;

	auto decoded = std::make_shared<DecodedAudio>();
	decoded->sample_rate = track_rate > 0 ? track_rate : 0;
	decoded->channels = track_channels > 0 ? track_channels : 0;

	if (peaks) {
		// Use the demuxed track format, including AAC codec configuration.
		// Never fall back to the eager callback decoder for a long waveform.
		FormatGuard format;
		format.p = OH_AVSource_GetTrackFormat(source.p, track);
		if (!format.p || !OH_AVFormat_SetIntValue(format.p, OH_MD_KEY_ENABLE_SYNC_MODE, 1) ||
		    !OH_AVFormat_SetIntValue(format.p, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, SAMPLE_S16LE))
			return nullptr;
		CodecPtr codec(OH_AudioCodec_CreateByMime(mime.c_str(), false), destroy_codec);
		if (!codec || OH_AudioCodec_Configure(codec.get(), format.p) != AV_ERR_OK) return nullptr;
		// The requested layout is the fallback until the first stream change.
		decoded->bytes_per_sample = 2;
		std::string error;
		if (!decode_sync(codec.get(), demuxer.p, track, decoded.get(), &error, peaks) || !peaks->frames)
			return nullptr;
		return decoded;
	}

	// A local name for what has been *detected*, distinct from the out-parameter the
	// caller reads: the caller must see 0 when the file has no audio track, whereas
	// decode_track sets this to 1 to mean "a track was found but decoding failed".
	int64_t detected = 0;
	std::string error;
	if (!decode_track(source.p, demuxer.p, track, mime, decoded.get(), &detected, &error))
		throw agi::AudioProviderError(std::string("AVCodec: ") + error);
	if (out_tracks)
		*out_tracks = detected;

	if (decoded->bytes.empty())
		throw agi::AudioDataNotFound("AVCodec produced no audio samples");
	return decoded;
}

/// One incremental waveform job.  See provider_avcodec.h for the contract.
///
/// The job owns a single synchronous decoder and advances it for a bounded slice of
/// time per WaveJobStep.  Peaks are accumulated directly in `values` by the same
/// StreamingPeaks arithmetic the old one-shot path used, so a step boundary never
/// changes a column: it only pauses between output buffers.  No decoded PCM is kept
/// beyond the output buffer being consumed, which is what keeps a three-hour film at
/// tens of megabytes instead of gigabytes.
struct WaveJob {
	int32_t id = 0;
	int duration_ms = 0;
	int columns = 0;
	uint32_t track = 0;
	std::vector<float> values;
	StreamingPeaks peaks;
	std::unique_ptr<MediaSpectrum> spectrum;
	int requested_track = -1;
	FdGuard fd;
	SourceGuard source;
	DemuxerGuard demuxer;
	CodecPtr codec{nullptr, destroy_codec};
	DecodedAudio pcm;
	bool started = false;
	bool input_done = false;
	bool output_done = false;
	bool failed = false;
	std::string error;
	int stalled_polls = 0;
	/// Columns already handed to the caller; WaveJobCopy serves only newer ones.
	int taken = 0;
	/// Time spent inside stepping without producing output.  Wall time between steps
	/// (for example while the app is in the background) is deliberately not counted.
	std::chrono::milliseconds no_progress{0};
	std::chrono::steady_clock::time_point last_tick;
	std::atomic<bool> cancel{false};
	std::atomic<bool> running{false};

	~WaveJob() {
		// Destroying a running codec is not defined to work.
		if (codec && started)
			OH_AudioCodec_Stop(codec.get());
		codec.reset();
	}
};

std::mutex g_wave_lifecycle;
std::shared_ptr<WaveJob> g_wave_job;
int32_t g_wave_next_id = 0;

/// Refresh the layout from the running decoder, tolerating an absent description.
/// Used at start-up and after a STREAM_CHANGED event; refuses a layout the peak
/// accumulator cannot interpret.
bool read_wave_layout(OH_AVCodec *codec, DecodedAudio *out, std::string *error) {
	FormatGuard description;
	description.p = OH_AudioCodec_GetOutputDescription(codec);
	if (description.p) {
		int32_t rate = 0, channels = 0, sample_format = SAMPLE_S16LE;
		OH_AVFormat_GetIntValue(description.p, OH_MD_KEY_AUD_SAMPLE_RATE, &rate);
		OH_AVFormat_GetIntValue(description.p, OH_MD_KEY_AUD_CHANNEL_COUNT, &channels);
		OH_AVFormat_GetIntValue(description.p, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, &sample_format);
		if (rate > 0) out->sample_rate = rate;
		if (channels > 0) out->channels = channels;
		const char *name = "unknown";
		if (!describe_sample_format(sample_format, &out->bytes_per_sample, &out->is_float, &name)) {
			*error = std::string("unsupported decoder output format: ") + name;
			return false;
		}
	}
	if (out->channels <= 0 || out->sample_rate <= 0) {
		*error = "the decoder did not report a usable PCM layout";
		return false;
	}
	return true;
}

/// Open one decoder for a job.  Failure leaves cleanup to the caller's unique_ptr.
bool wave_job_open(WaveJob &job, int source_fd, int duration_ms, int columns, std::string *error) {
	if (source_fd < 0 || !ValidWaveRequest(duration_ms, columns)) {
		*error = "invalid waveform request";
		return false;
	}
	job.duration_ms = duration_ms;
	job.columns = columns;
	job.values.assign(static_cast<size_t>(columns) * 2, 0.0f);
	job.peaks.duration_ms = duration_ms;
	job.peaks.columns = columns;
	job.peaks.values = job.values.data();

	job.fd.fd = dup(source_fd);
	if (job.fd.fd < 0) {
		*error = "could not duplicate the media descriptor";
		return false;
	}
	struct stat st = {};
	if (fstat(job.fd.fd, &st) != 0 || st.st_size <= 0) {
		*error = "could not stat the media file";
		return false;
	}
	job.source.p = OH_AVSource_CreateWithFD(job.fd.fd, 0, static_cast<int64_t>(st.st_size));
	if (!job.source.p) {
		*error = "could not open the media source";
		return false;
	}
	job.demuxer.p = OH_AVDemuxer_CreateWithSource(job.source.p);
	if (!job.demuxer.p) {
		*error = "could not create the demuxer";
		return false;
	}

	std::string mime;
	int32_t rate = 0;
	int32_t channels = 0;
	if (!find_audio_track(job.source.p, &job.track, &mime, &rate, &channels, job.requested_track)) {
		*error = "the media has no audio track";
		return false;
	}
	if (OH_AVDemuxer_SelectTrackByID(job.demuxer.p, job.track) != AV_ERR_OK) {
		*error = "could not select the audio track";
		return false;
	}
	job.pcm.sample_rate = rate > 0 ? rate : 0;
	job.pcm.channels = channels > 0 ? channels : 0;
	job.pcm.bytes_per_sample = 2;

	FormatGuard format;
	format.p = OH_AVSource_GetTrackFormat(job.source.p, job.track);
	FormatGuard container;
	container.p = OH_AVSource_GetSourceFormat(job.source.p);
	int64_t origin = 0, start = 0;
	if (container.p && format.p && OH_AVFormat_GetLongValue(container.p, OH_MD_KEY_START_TIME, &origin) &&
	    OH_AVFormat_GetLongValue(format.p, OH_MD_KEY_TRACK_START_TIME, &start) && start > origin) {
		const uint64_t delay = static_cast<uint64_t>(start) - static_cast<uint64_t>(origin);
		if (delay < uint64_t(duration_ms) * 1000) job.peaks.delay_us = static_cast<int64_t>(delay);
	}
	if (!format.p || !OH_AVFormat_SetIntValue(format.p, OH_MD_KEY_ENABLE_SYNC_MODE, 1) ||
	    !OH_AVFormat_SetIntValue(format.p, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, SAMPLE_S16LE)) {
		*error = "the track did not accept synchronous waveform decoding";
		return false;
	}
	job.codec.reset(OH_AudioCodec_CreateByMime(mime.c_str(), false));
	if (!job.codec) {
		*error = "could not create the audio decoder";
		return false;
	}
	if (OH_AudioCodec_Configure(job.codec.get(), format.p) != AV_ERR_OK) {
		*error = "could not configure the audio decoder";
		return false;
	}
	if (OH_AudioCodec_Prepare(job.codec.get()) != AV_ERR_OK) {
		*error = "could not prepare the audio decoder";
		return false;
	}
	if (OH_AudioCodec_Start(job.codec.get()) != AV_ERR_OK) {
		*error = "could not start the audio decoder";
		return false;
	}
	job.started = true;

	if (!read_wave_layout(job.codec.get(), &job.pcm, error))
		return false;
	job.last_tick = std::chrono::steady_clock::now();
	return true;
}

/// Advance a job for at most `budget_ms`.  The StopOnExit equivalent is WaveJob's
/// destructor: Release (or the next Start) stops a started codec before destroying it.
bool wave_job_advance(WaveJob &job, int budget_ms, WaveJobStepResult *result, std::string *error) {
	using Clock = std::chrono::steady_clock;
	const auto step_deadline = Clock::now() + std::chrono::milliseconds(budget_ms);
	const int64_t timeout_us = 2000;
	job.last_tick = Clock::now();
	while (!job.output_done) {
		if (job.cancel.load()) {
			result->cancelled = true;
			result->done = true;
			break;
		}
		const auto now = Clock::now();
		job.no_progress += std::chrono::duration_cast<std::chrono::milliseconds>(now - job.last_tick);
		job.last_tick = now;
		if (job.no_progress >= std::chrono::seconds(10)) {
			job.failed = true;
			job.error = "waveform decoder made no progress for 10 s";
			break;
		}
		if (now >= step_deadline)
			break;

		// --- input ----------------------------------------------------------
		if (!job.input_done) {
			uint32_t index = 0;
			const OH_AVErrCode rc = OH_AudioCodec_QueryInputBuffer(job.codec.get(), &index, timeout_us);
			if (rc == AV_ERR_TRY_AGAIN_LATER || rc == AV_ERR_STREAM_CHANGED) {
				// Nothing to do this instant; the output half below still progresses.
			} else if (rc == AV_ERR_OK) {
				OH_AVBuffer *buffer = OH_AudioCodec_GetInputBuffer(job.codec.get(), index);
				if (!buffer) {
					job.failed = true;
					job.error = "GetInputBuffer returned null for index " + std::to_string(index);
					break;
				}
				const OH_AVErrCode read = OH_AVDemuxer_ReadSampleBuffer(job.demuxer.p, job.track, buffer);
				OH_AVCodecBufferAttr attr = {};
				if (read != AV_ERR_OK) {
					if (read != AV_ERR_UNKNOWN) {
						job.failed = true;
						job.error = "ReadSampleBuffer failed with " + std::to_string(static_cast<int>(read));
						break;
					}
					// At end of file the demuxer reports AV_ERR_UNKNOWN; a zero-length
					// EOS-flagged buffer is the signal the decoder waits for.
					attr.flags = AVCODEC_BUFFER_FLAGS_EOS;
					if (OH_AVBuffer_SetBufferAttr(buffer, &attr) != AV_ERR_OK) {
						job.failed = true;
						job.error = "could not mark end of stream";
						break;
					}
				} else if (OH_AVBuffer_GetBufferAttr(buffer, &attr) != AV_ERR_OK) {
					job.failed = true;
					job.error = "could not read input buffer flags";
					break;
				}
				job.input_done = (attr.flags & AVCODEC_BUFFER_FLAGS_EOS) != 0;
				if (OH_AudioCodec_PushInputBuffer(job.codec.get(), index) != AV_ERR_OK) {
					job.failed = true;
					job.error = "PushInputBuffer failed";
					break;
				}
			} else {
				job.failed = true;
				job.error = "QueryInputBuffer failed with " + std::to_string(static_cast<int>(rc));
				break;
			}
		}

		// --- output ---------------------------------------------------------
		uint32_t index = 0;
		const OH_AVErrCode rc = OH_AudioCodec_QueryOutputBuffer(job.codec.get(), &index, timeout_us);
		if (rc == AV_ERR_TRY_AGAIN_LATER) {
			if (++job.stalled_polls > 20000) {
				job.failed = true;
				job.error = "the decoder stopped producing output";
				break;
			}
			continue;
		}
		if (rc == AV_ERR_STREAM_CHANGED) {
			// Same rule as the old streaming path: accept a reported layout if no
			// frames were placed yet or the sample rate is unchanged; never reframe
			// columns already placed, because that would shift the whole envelope.
			const int32_t previous_rate = job.pcm.sample_rate;
			if (!read_wave_layout(job.codec.get(), &job.pcm, &job.error) ||
			    (job.peaks.frames && job.pcm.sample_rate != previous_rate)) {
				job.failed = true;
				if (job.error.empty())
					job.error = "the audio layout changed during waveform decoding";
				break;
			}
			continue;
		}
		if (rc != AV_ERR_OK) {
			job.failed = true;
			job.error = "QueryOutputBuffer failed with " + std::to_string(static_cast<int>(rc));
			break;
		}
		job.stalled_polls = 0;
		OH_AVBuffer *buffer = OH_AudioCodec_GetOutputBuffer(job.codec.get(), index);
		OH_AVCodecBufferAttr attr = {};
		bool valid = buffer && OH_AVBuffer_GetBufferAttr(buffer, &attr) == AV_ERR_OK && attr.size >= 0;
		if (valid && attr.size > 0) {
			const uint8_t *addr = OH_AVBuffer_GetAddr(buffer);
			const int32_t capacity = OH_AVBuffer_GetCapacity(buffer);
			valid = addr && attr.offset >= 0 && capacity >= attr.offset &&
			        attr.size <= capacity - attr.offset &&
			        job.peaks.append(job.pcm, addr + attr.offset, attr.size);
			if (valid) {
				job.no_progress = std::chrono::milliseconds(0);
				job.last_tick = Clock::now();
			}
		}
		if (OH_AudioCodec_FreeOutputBuffer(job.codec.get(), index) != AV_ERR_OK || !valid) {
			job.failed = true;
			job.error = "could not consume a decoded waveform buffer";
			break;
		}
		job.output_done = (attr.flags & AVCODEC_BUFFER_FLAGS_EOS) || job.peaks.column == job.peaks.columns;
	}
	if (job.failed) {
		*error = job.error;
		return false;
	}
	result->from_column = job.taken;
	result->to_column = job.peaks.column;
	job.taken = job.peaks.column;
	result->done = job.output_done || result->cancelled;
	if (job.spectrum && !result->cancelled) {
		if (job.output_done) job.spectrum->finish(job.pcm.sample_rate);
		result->spectrum.swap(job.spectrum->bytes);
	}
	return true;
}

} // namespace

int32_t WaveJobStart(int fd, int duration_ms, int columns, std::string *error, int audio_track, bool spectrum) {
	if (error)
		error->clear();
	if (fd < 0 || !ValidWaveRequest(duration_ms, columns)) {
		if (error)
			*error = "invalid waveform request";
		return 0;
	}
	{
		std::lock_guard<std::mutex> lock(g_wave_lifecycle);
		if (g_wave_job && g_wave_job->running.load()) {
			if (error)
				*error = "another waveform job is still running";
			return 0;
		}
	}
	std::unique_ptr<WaveJob> job(new WaveJob());
	job->requested_track = audio_track;
	if (spectrum) {
		job->spectrum = std::make_unique<MediaSpectrum>();
		job->peaks.spectrum = job->spectrum.get();
	}
	std::string open_error;
	if (!wave_job_open(*job, fd, duration_ms, columns, &open_error)) {
		if (error)
			*error = open_error;
		return 0;
	}
	// Stop a superseded codec only after the lifecycle lock has been released.
	std::shared_ptr<WaveJob> previous;
	std::lock_guard<std::mutex> lock(g_wave_lifecycle);
	if (g_wave_job && g_wave_job->running.load()) {
		if (error)
			*error = "another waveform job is still running";
		return 0;
	}
	previous = std::move(g_wave_job);
	g_wave_next_id = g_wave_next_id == INT32_MAX ? 1 : g_wave_next_id + 1;
	job->id = g_wave_next_id;
	g_wave_job = std::move(job);
	return g_wave_job->id;
}

bool WaveJobStep(int32_t job_id, int budget_ms, WaveJobStepResult *result, std::string *error) {
	std::string local_error;
	if (!error)
		error = &local_error;
	if (!result || budget_ms < 50 || budget_ms > 2000) {
		*error = "invalid waveform step request";
		return false;
	}
	*result = {};
	std::shared_ptr<WaveJob> job;
	{
		std::lock_guard<std::mutex> lock(g_wave_lifecycle);
		job = g_wave_job;
		if (!job || job->id != job_id) {
			*error = "the waveform job is not active";
			return false;
		}
		bool expected = false;
		if (!job->running.compare_exchange_strong(expected, true)) {
			*error = "the waveform job is already stepping";
			return false;
		}
	}
	bool ok = false;
	try {
		ok = wave_job_advance(*job, budget_ms, result, error);
	} catch (...) {
		*error = "waveform decoding failed";
		ok = false;
	}
	{
		std::lock_guard<std::mutex> lock(g_wave_lifecycle);
		job->running.store(false);
	}
	return ok;
}

bool WaveJobCopy(int32_t job_id, int from_column, int to_column, float *out) {
	if (!out)
		return false;
	std::shared_ptr<WaveJob> job;
	{
		std::lock_guard<std::mutex> lock(g_wave_lifecycle);
		job = g_wave_job;
		// Only finalized columns are immutable. Check the boundary under the
		// lifecycle lock, never concurrently with a decoder advancing it.
		if (!job || job->id != job_id || job->running.load() || from_column < 0 ||
		    to_column < from_column || to_column > job->columns || to_column > job->peaks.column)
			return false;
	}
	const size_t count = static_cast<size_t>(to_column - from_column) * 2;
	if (count)
		std::memcpy(out, job->values.data() + static_cast<size_t>(from_column) * 2,
		            count * sizeof(float));
	return true;
}

void WaveJobCancel(int32_t job_id) {
	std::lock_guard<std::mutex> lock(g_wave_lifecycle);
	if (g_wave_job && g_wave_job->id == job_id) {
		auto *job = g_wave_job.get();
		job->cancel.store(true);
	}
}

void WaveJobRelease(int32_t job_id) {
	std::shared_ptr<WaveJob> retired;
	std::lock_guard<std::mutex> lock(g_wave_lifecycle);
	if (g_wave_job && g_wave_job->id == job_id && !g_wave_job->running.load())
		retired = std::move(g_wave_job);
}

bool DecodeAVCodecPeaks(int fd, int duration_ms, int columns, float *values) {
	if (fd < 0 || !values || !ValidWaveRequest(duration_ms, columns))
		return false;
	std::fill_n(values, static_cast<size_t>(columns) * 2, 0.0f);
	std::string error;
	const int32_t id = WaveJobStart(fd, duration_ms, columns, &error);
	if (id <= 0)
		return false;
	WaveJobStepResult result;
	bool ok = false;
	for (;;) {
		result = {};
		if (!WaveJobStep(id, 1000, &result, &error))
			break;
		if (result.cancelled)
			break;
		if (result.done) {
			ok = true;
			break;
		}
	}
	if (ok)
		ok = WaveJobCopy(id, 0, result.to_column, values);
	// An audio track that produced no frames is "no waveform", matching the old
	// decode_file(...) != nullptr behaviour.
	if (ok && result.to_column <= 0)
		ok = false;
	WaveJobRelease(id);
	return ok;
}

std::unique_ptr<agi::AudioProvider> CreateAVCodecAudioProvider(agi::fs::path const &path,
                                                              int64_t *out_tracks) {
	auto decoded = decode_file(path.string().c_str(), out_tracks, nullptr);
	if (!decoded) return nullptr;
	return std::make_unique<DecodedPCMProvider>(std::move(decoded));
}

namespace {
// Separate from the audio decoder: even a silent video has sync samples.
// Only worker threads touch this lock; do not block the UI during demux.
struct KeyScanner {
	FdGuard fd;
	SourceGuard source;
	DemuxerGuard demuxer;
	std::unique_ptr<OH_AVBuffer, decltype(&OH_AVBuffer_Destroy)> buffer{nullptr, OH_AVBuffer_Destroy};
	int track = 0;
	int64_t samples = 0;
	std::vector<int32_t> frames;
	std::string codec;
	double fps = 0;
	int32_t width = 0, height = 0;
	bool frame_limit = false;
};
std::mutex key_mutex;
std::unique_ptr<KeyScanner> scanner;
int32_t key_id = 0;
}

int32_t MediaKeyStart(int fd, int track) {
	std::lock_guard<std::mutex> lock(key_mutex);
	if (fd < 0 || track < 0) return 0;
	auto job = std::make_unique<KeyScanner>();
	job->track = track;
	job->fd.fd = dup(fd);
	struct stat st = {};
	if (job->fd.fd < 0 || fstat(job->fd.fd, &st) || st.st_size <= 0) return 0;
	job->source.p = OH_AVSource_CreateWithFD(job->fd.fd, 0, st.st_size);
	if (!job->source.p) return 0;
	FormatGuard format;
	format.p = OH_AVSource_GetTrackFormat(job->source.p, track);
	int32_t type = -1;
	if (!format.p || !OH_AVFormat_GetIntValue(format.p, OH_MD_KEY_TRACK_TYPE, &type) || type != MEDIA_TYPE_VID)
		return 0;
	const char *mime = nullptr;
	if (OH_AVFormat_GetStringValue(format.p, OH_MD_KEY_CODEC_MIME, &mime) && mime) job->codec = mime;
	OH_AVFormat_GetDoubleValue(format.p, OH_MD_KEY_FRAME_RATE, &job->fps);
	OH_AVFormat_GetIntValue(format.p, OH_MD_KEY_WIDTH, &job->width);
	OH_AVFormat_GetIntValue(format.p, OH_MD_KEY_HEIGHT, &job->height);
	job->demuxer.p = OH_AVDemuxer_CreateWithSource(job->source.p);
	if (!job->demuxer.p || OH_AVDemuxer_SelectTrackByID(job->demuxer.p, track) != AV_ERR_OK) return 0;
	job->buffer.reset(OH_AVBuffer_Create(8 * 1024 * 1024));
	if (!job->buffer) return 0;
	scanner = std::move(job);
	key_id = key_id == INT32_MAX ? 1 : key_id + 1;
	return key_id;
}

// Caller holds key_mutex. Keep sync samples separate from the optional PTS batch.
static bool MediaKeyStep(int32_t id, std::vector<int32_t> &times, bool &done,
                         std::vector<int32_t> *batch = nullptr, uint32_t skip_flags = 0, bool *eos = nullptr,
                         int32_t *scanned_ms = nullptr) {
	if (!scanner || key_id != id) return false;
	auto &job = *scanner;
	using Clock = std::chrono::steady_clock;
	const auto until = Clock::now() + std::chrono::milliseconds(90);
	do {
		if (++job.samples > 8000000) return false;
		auto rc = OH_AVDemuxer_ReadSampleBuffer(job.demuxer.p, job.track, job.buffer.get());
		// Some demuxers report AV_ERR_UNKNOWN instead of a final EOS buffer.
		// Keep the verified prefix rather than discarding it at end of file.
		if (rc == AV_ERR_UNKNOWN && job.samples > 1) { done = true; break; }
		OH_AVCodecBufferAttr attr{};
		if (rc != AV_ERR_OK || OH_AVBuffer_GetBufferAttr(job.buffer.get(), &attr) != AV_ERR_OK) return false;
		if (attr.flags & AVCODEC_BUFFER_FLAGS_EOS) {
			done = true;
			if (eos) *eos = true;
			break;
		}
		// MP4 demuxers may return parameter sets and the IDR in ONE sample.
		// Reject config-only packets, but keep complete sync samples carrying SPS/PPS.
		const auto reject = (attr.flags & AVCODEC_BUFFER_FLAGS_SYNC_FRAME)
			? (skip_flags & ~uint32_t(AVCODEC_BUFFER_FLAGS_CODEC_DATA)) : skip_flags;
		if (attr.size <= 0 || (attr.flags & reject) || attr.pts < 0 || attr.pts >= int64_t(INT32_MAX) * 1000)
			continue;
		const auto ms = static_cast<int32_t>((attr.pts + 500) / 1000);
		if (batch) batch->push_back(ms);
		if (scanned_ms) *scanned_ms = std::max(*scanned_ms, ms);
		if (attr.flags & AVCODEC_BUFFER_FLAGS_SYNC_FRAME) times.push_back(ms);
	} while (times.size() < 8192 && (!batch || batch->size() < 8192) && Clock::now() < until);
	return true;
}

void MediaKeyRelease(int32_t id) {
	std::lock_guard<std::mutex> lock(key_mutex);
	if (key_id == id) scanner.reset();
}

bool MediaKeyStep(int32_t id, MediaKeyResult &result) {
	std::lock_guard<std::mutex> lock(key_mutex);
	if (!scanner || key_id != id) return false;
	auto &job = *scanner;
	constexpr uint32_t skip = AVCODEC_BUFFER_FLAGS_CODEC_DATA | AVCODEC_BUFFER_FLAGS_DISCARD |
	                          AVCODEC_BUFFER_FLAGS_INCOMPLETE_FRAME;
	std::vector<int32_t> batch;
	bool eos = false;
	if (!MediaKeyStep(id, result.times, result.done, job.frame_limit ? nullptr : &batch, skip, &eos, &result.scanned_ms)) return false;

	// At most 4 MiB of timestamps. Continue the sync index even after overflow.
	auto &pts = job.frames;
	if (pts.size() + batch.size() > 1048576) {
		job.frame_limit = true;
		std::vector<int32_t>().swap(pts);
	} else if (!batch.empty()) {
		pts.insert(pts.end(), batch.begin(), batch.end());
	}
	// Packets arrive in decode order. Sort across all steps, and never publish
	// a prefix as a complete frame index on an ambiguous demuxer error.
	if (eos && !job.frame_limit) {
		std::sort(pts.begin(), pts.end());
		pts.erase(std::unique(pts.begin(), pts.end()), pts.end());
		if (pts.size() > 1) result.frames = std::move(pts);
	}
	result.codec = job.codec;
	result.fps = std::isfinite(job.fps) && job.fps > 0 ? job.fps : 0;
	result.width = std::max(0, job.width);
	result.height = std::max(0, job.height);
	return true;
}

#endif // AGI_HAVE_MEDIA_STACK
