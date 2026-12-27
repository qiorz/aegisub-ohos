// Aegisub on OHOS -- a video provider: random access to RGB frames, by frame number.
//
// Where this sits
// ---------------
// Upstream's `VideoProvider` (src/include/aegisub/video_provider.h) is the interface the whole
// video half of Aegisub is written against: `GetFrame(int n, VideoFrame&)` returns frame `n`
// as RGB, plus the frame count, the size, the frame rate and the keyframe list.  This is that
// interface over OHOS's demuxer and decoder, so the rest of the port can be written against
// the same shape it would have on the desktop.
//
// Why random access is the hard part
// ---------------------------------
// A video decoder is a forward-only state machine: to produce frame `n` it must have been fed
// every frame from a keyframe at or before `n`, in order, with nothing skipped.  So `GetFrame`
// cannot simply ask for `n` -- it has to find a preceding keyframe, feed from there, and count
// forward.  Getting that arithmetic wrong is what produces a provider that decodes correctly
// and still shows the wrong picture at a given timecode.
//
// Caching is therefore not an optimisation here but a requirement: the subtitle preview asks
// for frames in small steps constantly (a scrub, a keystroke, a redraw), and re-decoding from
// a keyframe for each would make scrubbing unusable.
//
// Colour conversion is done here rather than on the GPU on purpose.  The decoder hands back
// YUV in a platform-defined layout (and it is not always the one that was asked for -- see
// `negotiate_pixel_format`), and one conversion in this file means one place for the stride
// and chroma-order arithmetic to be wrong, in a form a test can check pixel by pixel.

#include "agi_core_c_api.h"
#include "agi_internal.h"

#include <multimedia/player_framework/native_avcodec_base.h>
#include <multimedia/player_framework/native_avcodec_videodecoder.h>
#include <multimedia/player_framework/native_avbuffer.h>
#include <multimedia/player_framework/native_avdemuxer.h>
#include <multimedia/player_framework/native_avformat.h>
#include <multimedia/player_framework/native_avsource.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <chrono>
#include <cinttypes>
#include <unistd.h>
#include <condition_variable>
#include <string>
#include <vector>

namespace {

/// A trace of the last decode attempt, for the case where it produces nothing.
///
/// Why this exists rather than a print: the decode runs inside the application, where a print
/// goes nowhere observable, and "the decode produced nothing" on its own does not say *which*
/// step failed.  Three rounds were spent narrowing that down by eliminating one hypothesis at a
/// time (docs/STATUS.md §2.22-2.23), which is exactly the cost of not knowing which step broke.
///
/// So every entry point in the decode path appends its result here, and the caller can ask for
/// the trace.  It is a diagnostic, not part of the contract: nothing reads it on the happy path.
std::mutex g_trace_mutex;
std::string g_trace;

void trace(std::string const &line) {
	std::lock_guard<std::mutex> lock(g_trace_mutex);
	g_trace += line;
	g_trace += '\n';
}

void trace_clear() {
	std::lock_guard<std::mutex> lock(g_trace_mutex);
	g_trace.clear();
}

/// Read an int32 out of a format, or `fallback` when the key is absent.
int32_t format_int(OH_AVFormat *format, const char *key, int32_t fallback) {
	int32_t value = fallback;
	if (format && OH_AVFormat_GetIntValue(format, key, &value))
		return value;
	return fallback;
}

double format_double(OH_AVFormat *format, const char *key, double fallback) {
	double value = fallback;
	if (format && OH_AVFormat_GetDoubleValue(format, key, &value))
		return value;
	return fallback;
}

int64_t format_long(OH_AVFormat *format, const char *key, int64_t fallback) {
	int64_t value = fallback;
	if (format && OH_AVFormat_GetLongValue(format, key, &value))
		return value;
	return fallback;
}

std::string format_string(OH_AVFormat *format, const char *key) {
	const char *value = nullptr;
	if (format && OH_AVFormat_GetStringValue(format, key, &value) && value)
		return value;
	return {};
}

/// Clamp to the byte range and round, which is what converting a float YUV sample to 8-bit RGB
/// means.
uint8_t clamp_byte(double value) {
	if (value <= 0.0)
		return 0;
	if (value >= 255.0)
		return 255;
	return static_cast<uint8_t>(value + 0.5);
}

/// BT.601 full-range YUV to RGB, as an integer approximation.
///
/// BT.601 rather than BT.709 because that is what SD content and the desktop default assume,
/// and because the difference is a few levels in saturated colours -- visible only in a
/// side-by-side comparison, which is not what a subtitle preview is for.
///
/// The integer form avoids per-pixel floating point, which matters because this runs for every
/// pixel of every frame during a scrub.
void yuv_to_rgb(uint8_t y, uint8_t u, uint8_t v, uint8_t *out) {
	const int c = static_cast<int>(y);
	const int d = static_cast<int>(u) - 128;
	const int e = static_cast<int>(v) - 128;

	out[0] = clamp_byte(1.164 * (c - 16) + 1.596 * e);
	out[1] = clamp_byte(1.164 * (c - 16) - 0.392 * d - 0.813 * e);
	out[2] = clamp_byte(1.164 * (c - 16) + 2.017 * d);
}

} // namespace

/// A video opened for frame-by-frame access.
/// The fields a decode pass needs in order to interpret a decoded frame.
///
/// A separate struct rather than a copy of `agi_video`, because `agi_video` owns a source and a
/// descriptor and copying it double-frees them.  Naming the layout fields on their own makes the
/// snapshot safe to take and says plainly that nothing here is owned.
struct VideoLayout {
	int32_t width = 0;
	int32_t height = 0;
	/// What the decoder actually produced, which can exceed the display size: decoders pad to a
	/// macroblock multiple, and reading a padded frame as if it were the picture shears it.
	int32_t coded_width = 0;
	int32_t coded_height = 0;
	int32_t stride = 0;
	int32_t slice_height = 0;
	int32_t chroma_layout = 0;
	bool chroma_swapped = false;
};

struct agi_video {
	// --- identity -----------------------------------------------------------
	std::string path;
	/// A descriptor this provider owns, duplicated from the caller's.
	///
	/// Owned, because the caller's is borrowed: ArkTS closes the raw file descriptor as soon as
	/// `openVideo` returns, while decoding needs the bytes for the whole life of the provider.
	/// Keeping a duplicate is what makes the borrowed lifetime irrelevant -- the earlier code
	/// reopened the source from the caller's descriptor on every frame and failed with
	/// "the source could not be opened for the decode pass" as soon as it was closed
	/// (docs/STATUS.md §2.26).
	int32_t fd = -1;
	int64_t offset = 0;
	int64_t size = 0;

	/// The source, opened once and shared by every decode pass.
	///
	/// One source rather than one per pass: opening it per pass meant a fresh container parse per
	/// frame, and it is also what made the descriptor lifetime matter so much.
	OH_AVSource *source = nullptr;

	/// The data source backing `source`.
	///
	/// **Heap-allocated and never moved**, because the native source keeps the pointer it was
	/// given.  An inline member looked equivalent and was not: `agi_video` is held by
	/// `unique_ptr`, so the object is stable in practice, but the failure when this was an inline
	/// member was a segfault inside `OH_AVSource_Destroy` -- heap corruption, from the native side
	/// writing through a pointer whose lifetime it had assumed.  A separately-owned pointer makes
	/// the lifetime explicit rather than incidental.
	std::unique_ptr<OH_AVDataSourceExt> data_source;

	/// Release the source before the descriptor it reads through.
	///
	/// Order matters: the source's parser reads lazily, and closing the descriptor first would
	/// leave it reading from a number that may already belong to something else.
	~agi_video() {
		if (source)
			OH_AVSource_Destroy(source);
		if (fd >= 0)
			close(fd);
	}

	// --- container facts ----------------------------------------------------
	/// Dimensions as decoded, which is what the RGB buffer is laid out for.
	int32_t width = 0;
	int32_t height = 0;
	/// The aspect ratio the file asks for, as a number of times the width.  A provider reports
	/// this rather than the coded ratio because anamorphic content is common and the preview
	/// has to letterbox it.
	double dar = 0.0;
	double fps = 0.0;
	int64_t duration_us = 0;

	/// The decoder's output dimensions, which can exceed the coded size: decoders pad to a
	/// multiple of the macroblock size, and reading a padded frame as if it were the display
	/// size shears the picture.
	int32_t coded_width = 0;
	int32_t coded_height = 0;
	int32_t stride = 0;
	int32_t slice_height = 0;
	/// 1 for I420 (three planes), 2 for NV12/NV21 (Y plane plus interleaved UV).
	int32_t chroma_layout = 0;
	/// True when the chroma planes are V-then-U rather than U-then-V.
	bool chroma_swapped = false;

	/// Total frames, derived from the duration and the frame rate when the container does not
	/// state it.  Containers rarely do.
	int32_t frame_count = 0;

	std::vector<int32_t> keyframes;

	/// Whether `keyframes` has been filled, and whether anything has asked for it.
	///
	/// The list is built by demuxing the whole file and collecting the samples flagged as sync frames.
	/// That was done eagerly at open, on the reasoning in the comment that used to sit there -- "one pass
	/// over the sample headers is far cheaper than a decode".  True of the 770 KB sample it was measured
	/// against, and untrue of a real file: a 94 MB, 19779-frame MP4 is about forty thousand
	/// `ReadSampleBuffer` calls, measured on a device as **over twenty seconds**.  The system saw a blocked
	/// main thread and reported `THREAD_BLOCK_3S`, and the application looked as if it had failed to open
	/// the video at all.
	///
	/// Nothing on the frame path needs this list: decoding seeks with
	/// `OH_AVDemuxer_SeekToTime(..., SEEK_MODE_PREVIOUS_SYNC)`, so the platform finds the preceding
	/// keyframe itself.  The list exists only for `agi_video_keyframe*` and the two controller steps that
	/// navigate by keyframe -- all of which are reached when the user asks, and none of which is needed to
	/// open a file or to draw a frame.
	///
	/// So it is built on the first question rather than at open.  The work is not avoided, it is moved to
	/// the moment it is wanted; the cost is that the first keyframe step on a large file pauses, and
	/// `agi_video_keyframes_build_ms()` reports how long that was rather than leaving it to be guessed.
	bool keyframes_built = false;

	/// ---------------------------------------------------------------------
	/// Counters for how much work a single frame request actually costs.
	/// ---------------------------------------------------------------------
	/// Reported from a handset as "several minutes for one frame".  The obvious suspect is written into
	/// the code: this decoder fails a run of about 126 frames in one pass with `AV_ERR_UNSUPPORT`, and
	/// `agi_video_frame_rgb` then retries up to 32 times, **each retry rebuilding the whole pipeline from
	/// a keyframe**.  That is a hypothesis about a number, so the number is counted rather than argued:
	/// these two count what the last request did, reset at the start of each.
	///
	/// `passes` is the key one.  One pass is normal; thirty-two means the fallback loop ran to its limit,
	/// which is the difference between "the decoder is slow" and "this code asks it to redo the work
	/// thirty-two times".
	int32_t last_request_passes = 0;
	int32_t last_request_frames_decoded = 0;

	/// How long the build took, or -1 before it has run.  Reported so the decision above stays checkable.
	int64_t keyframes_build_ms = -1;

	/// The track the video track occupies, kept for the keyframe scan.
	///
	/// The scan needs it, and it is not the decode pass's `track_index` -- that one lives on the pass and
	/// defaults to 0.  Reading the wrong member here would have scanned a still-unset value and silently
	/// produced a list of one keyframe, which is the kind of fault that looks like a container quirk.
	uint32_t video_track_index = 0;

	/// A window of decoded frames, and the frame number the window starts at.
	///
	/// **A window rather than one frame, and that is the fix for playback.**  The old comment here said
	/// one frame was enough because "the preview asks for a frame, draws it, and asks for the next" --
	/// and asking for the next is exactly what a window is for.  With a single frame, playback advanced
	/// one frame per request and every request missed, so `decode_range` ran again: a fresh source, a
	/// fresh decoder, and a decode from the keyframe.  Reported from a handset as "the first frame is
	/// quick but pressing Play freezes".
	///
	/// The measurement that set the size: reaching frame 95 from its keyframe took **58 ms**, and a
	/// keyframe gap at 25 fps is roughly 250 frames.  So decoding is about 0.2-0.3 ms per frame and the
	/// cost is all in starting a pass.  Decoding a block once and serving it from memory removes that
	/// cost from every frame but the first of the block.
	///
	/// `kCachedFrames` is capped by memory as much as by the GOP: a 1280x720 frame is 2.7 MB, so 40
	/// frames is about 110 MB.  That is a real cost and it is bounded deliberately.
	static constexpr int32_t kCachedFrames = 40;
	std::vector<uint8_t> cached_rgb;
	int32_t cached_first = -1;
	int32_t cached_count = 0;

	/// How many requests the window served without decoding, and how many blocks were decoded.
	///
	/// Reported rather than assumed: "playback is smooth now" is a claim, and these two numbers plus the
	/// wall time of each block decode are what make it checkable.
	int32_t window_hits = 0;
	int32_t window_misses = 0;
};

namespace {

/// Everything a decode pass needs, created per pass and released at the end.
///
/// A pass is "decode from a keyframe at or before the target, up to the target".  Keeping the
/// decoder alive between passes would be faster, but a decoder holds decoded reference frames
/// and a surface, and holding those for the lifetime of the preview costs more memory than the
/// re-setup costs time on a scrub.
///
/// The decoder is driven by callbacks rather than by polling, which is not a preference:
/// measured on this device, `OH_VideoDecoder_QueryInputBuffer` never produced a buffer at all
/// (`fed 0` in docs/STATUS.md §2.22), so the synchronous route only ever decoded nothing.  The
/// callback route is what the audio decoder already used, and it works.
///
/// The callbacks run on a decoder thread, so they do no work: they push a buffer index onto a
/// queue and let the caller thread do the reading, copying and converting.  Doing the work in
/// the callback would mean allocating and decoding-to-RGB while the decoder waits for its buffer
/// back, which stalls the pipeline.
struct DecodePass {
	/// The source this pass reads through, opened by the pass itself.
	///
	/// A source per pass rather than one shared: sharing one was measured to break reading
	/// (docs/STATUS.md §2.27), and the lifetime problem that originally motivated sharing is
	/// solved by the provider owning a duplicate descriptor instead.
	OH_AVSource *source = nullptr;
	OH_AVDemuxer *demuxer = nullptr;
	OH_AVCodec *decoder = nullptr;
	uint32_t track_index = 0;
	bool started = false;

	/// Input buffers the decoder is offering: the index *and* the buffer it handed over.
	///
	/// Both, because `onNeedInputBuffer` provides the buffer directly and
	/// `OH_VideoDecoder_GetInputBuffer` returns null in this mode -- measured, and the reason the
	/// first three attempts at this decoded nothing at all (docs/STATUS.md §2.24).
	std::vector<std::pair<uint32_t, OH_AVBuffer *>> input_queue;
	/// Output buffers available to collect, likewise with the buffer the callback supplied.
	std::vector<std::pair<uint32_t, OH_AVBuffer *>> output_queue;
	/// Set when the decoder reports end of stream, so the caller stops waiting for more.
	bool eos = false;
	/// Set when the decoder reports an error, with the code for the message.
	int32_t error_code = 0;
	bool failed = false;

	std::mutex mutex;
	std::condition_variable ready;

	~DecodePass() {
		if (decoder) {
			if (started)
				OH_VideoDecoder_Stop(decoder);
			OH_VideoDecoder_Destroy(decoder);
		}
		if (demuxer)
			OH_AVDemuxer_Destroy(demuxer);
		if (source)
			OH_AVSource_Destroy(source);
	}
};

// ---------------------------------------------------------------------------
// Decoder callbacks
// ---------------------------------------------------------------------------
// Plain functions rather than lambdas, because OH_AVCodecCallback takes C function pointers and
// a captureless function is what converts to one.

void on_decoder_error(OH_AVCodec *, int32_t error_code, void *user_data) {
	auto *pass = static_cast<DecodePass *>(user_data);
	trace("  callback onError code=" + std::to_string(error_code));
	if (!pass)
		return;
	std::lock_guard<std::mutex> lock(pass->mutex);
	pass->failed = true;
	pass->error_code = error_code;
	pass->ready.notify_all();
}

void on_stream_changed(OH_AVCodec *, OH_AVFormat *, void *user_data) {
	// The output description is read once after Start() instead, so there is nothing to do here.
	trace("  callback onStreamChanged");
	(void)user_data;
}

void on_need_input_buffer(OH_AVCodec *, uint32_t index, OH_AVBuffer *buffer, void *user_data) {
	auto *pass = static_cast<DecodePass *>(user_data);
	trace("  callback onNeedInputBuffer index=" + std::to_string(index));
	if (!pass)
		return;
	std::lock_guard<std::mutex> lock(pass->mutex);
	pass->input_queue.emplace_back(index, buffer);
	pass->ready.notify_all();
}

void on_new_output_buffer(OH_AVCodec *, uint32_t index, OH_AVBuffer *buffer, void *user_data) {
	auto *pass = static_cast<DecodePass *>(user_data);
	trace("  callback onNewOutputBuffer index=" + std::to_string(index));
	if (!pass)
		return;
	std::lock_guard<std::mutex> lock(pass->mutex);
	pass->output_queue.emplace_back(index, buffer);
	pass->ready.notify_all();
}


/// Find the video track, and read everything the container will say about it.
///
/// The track type is *not* used to identify it: measured on this platform, the
/// `OH_MD_KEY_TRACK_TYPE` value comes back as an empty string, so the discriminator has to be
/// the codec mime (see docs/STATUS.md §2.21).
int32_t find_video_track(OH_AVSource *source, OH_AVFormat **out_track) {
	OH_AVFormat *source_format = OH_AVSource_GetSourceFormat(source);
	const int32_t track_count = format_int(source_format, OH_MD_KEY_TRACK_COUNT, 0);
	if (source_format)
		OH_AVFormat_Destroy(source_format);

	for (int32_t i = 0; i < track_count; ++i) {
		OH_AVFormat *track = OH_AVSource_GetTrackFormat(source, static_cast<uint32_t>(i));
		if (!track)
			continue;

		const std::string codec = format_string(track, OH_MD_KEY_CODEC_MIME);
		const int32_t width = format_int(track, OH_MD_KEY_WIDTH, 0);
		if (width > 0 && codec.rfind("video/", 0) == 0) {
			*out_track = track;
			return i;
		}
		OH_AVFormat_Destroy(track);
	}
	return -1;
}

/// Work out how the decoder will lay its output out, before any frame arrives.
///
/// The decoder is allowed to ignore the requested pixel format and hand back another -- it did
/// on the first attempt here, where NV12 came back for a request of I420 -- so the layout is
/// read from the output description rather than assumed from the request.  Reading it wrong
/// swaps the chroma planes, which turns skin tones blue and is otherwise easy to miss.
void read_output_layout(OH_AVCodec *decoder, VideoLayout &provider) {
	OH_AVFormat *output = OH_VideoDecoder_GetOutputDescription(decoder);
	if (!output)
		return;

	const int32_t format = format_int(output, OH_MD_KEY_PIXEL_FORMAT, 0);
	provider.stride = format_int(output, OH_MD_KEY_VIDEO_STRIDE, provider.width);
	provider.slice_height = format_int(output, OH_MD_KEY_VIDEO_SLICE_HEIGHT, provider.height);
	provider.coded_width = format_int(output, OH_MD_KEY_WIDTH, provider.width);
	provider.coded_height = format_int(output, OH_MD_KEY_HEIGHT, provider.height);

	switch (format) {
		case AV_PIXEL_FORMAT_NV12:
			provider.chroma_layout = 2;
			provider.chroma_swapped = false;
			break;
		case AV_PIXEL_FORMAT_NV21:
			provider.chroma_layout = 2;
			provider.chroma_swapped = true;
			break;
		case AV_PIXEL_FORMAT_YUVI420:
		default:
			provider.chroma_layout = 1;
			provider.chroma_swapped = false;
			break;
	}

	// A stride smaller than the picture is impossible and would index out of bounds on every
	// row; falling back to the width is the safe reading when the key is absent or nonsense.
	if (provider.stride < provider.width)
		provider.stride = provider.width;
	if (provider.slice_height < provider.height)
		provider.slice_height = provider.height;
}

/// Turn one decoded frame into packed RGB24.
///
/// The buffer is `stride * slice_height * 3 / 2` for a 4:2:0 frame, which is larger than the
/// picture: the padding rows and columns are real and must be skipped, not read as picture.
bool frame_to_rgb(VideoLayout const &provider, const uint8_t *data, size_t size,
                  uint8_t *out, size_t out_size) {
	const int32_t width = provider.width;
	const int32_t height = provider.height;
	if (width <= 0 || height <= 0)
		return false;

	const size_t y_plane = static_cast<size_t>(provider.stride) * provider.slice_height;
	if (size < y_plane)
		return false;

	// The caller owns the storage and says how much there is, because a block decode writes each frame
	// into its own slot of one large buffer.  Resizing from inside would have made every frame the only
	// frame -- which is the shape this whole change exists to leave behind.
	const size_t needed = static_cast<size_t>(width) * height * 3;
	if (!out || out_size < needed)
		return false;

	const uint8_t *y_base = data;
	for (int32_t row = 0; row < height; ++row) {
		const uint8_t *y_row = y_base + static_cast<size_t>(row) * provider.stride;
		uint8_t *rgb_row = out + static_cast<size_t>(row) * width * 3;
		for (int32_t col = 0; col < width; ++col) {
			uint8_t u = 128;
			uint8_t v = 128;

			if (provider.chroma_layout == 2) {
				// NV12/NV21: one interleaved plane, half height, at the given stride.
				const size_t uv_offset = y_plane
					+ static_cast<size_t>(row / 2) * provider.stride
					+ static_cast<size_t>(col & ~1);
				if (uv_offset + 1 < size) {
					const uint8_t first = data[uv_offset];
					const uint8_t second = data[uv_offset + 1];
					u = provider.chroma_swapped ? second : first;
					v = provider.chroma_swapped ? first : second;
				}
			}
			else {
				// I420: U then V, each a quarter-size plane.
				const size_t chroma_stride = static_cast<size_t>(provider.stride) / 2;
				const size_t plane = static_cast<size_t>(provider.slice_height) / 2 * chroma_stride;
				const size_t u_offset = y_plane + static_cast<size_t>(row / 2) * chroma_stride
					+ static_cast<size_t>(col / 2);
				const size_t v_offset = y_plane + plane
					+ static_cast<size_t>(row / 2) * chroma_stride + static_cast<size_t>(col / 2);
				if (v_offset < size) {
					u = data[u_offset];
					v = data[v_offset];
				}
			}

			yuv_to_rgb(y_row[col], u, v, rgb_row + static_cast<size_t>(col) * 3);
		}
	}
	return true;
}

/// Decode forward from `from_frame` and return the frame `target_frame` as RGB.
///
/// Both indices are counted from the start of the stream, and the caller guarantees
/// `from_frame <= target_frame`.  Every frame between the two is decoded and discarded, because
/// the decoder cannot skip: a P-frame depends on the ones before it.
bool decode_range(agi_video const &provider, int32_t from_frame, int32_t target_frame,
                  std::vector<uint8_t> &out, std::string &why, int32_t *frames_decoded = nullptr,
                  int32_t *out_frames = nullptr) {
	trace("decode_range from=" + std::to_string(from_frame) + " to="
	      + std::to_string(target_frame));
	if (provider.fps <= 0.0) {
		why = "the provider has no frame rate";
		return false;
	}

	auto pass = std::make_unique<DecodePass>();
	// A source per pass, opened from the provider's *own* descriptor.
	//
	// Sharing one source across passes looked like the obvious saving, and it is what introduced
	// the regression: `ReadSampleBuffer` through a second demuxer over an already-used source
	// returned zero bytes with no error, so the decode saw an immediate end of stream.  Opening
	// per pass is what the passing version did, and the descriptor lifetime problem it originally
	// had is solved by the provider owning a duplicate rather than by reusing the source.
	pass->source = OH_AVSource_CreateWithFD(provider.fd, provider.offset, provider.size);
	if (!pass->source) {
		why = "the source could not be opened for the decode pass";
		return false;
	}

	OH_AVFormat *track_format = nullptr;
	const int32_t track = find_video_track(pass->source, &track_format);
	if (track < 0 || !track_format) {
		why = "the video track was not found in the decode pass";
		return false;
	}
	pass->track_index = static_cast<uint32_t>(track);

	const std::string codec = format_string(track_format, OH_MD_KEY_CODEC_MIME);

	pass->decoder = OH_VideoDecoder_CreateByMime(codec.c_str());
	if (!pass->decoder) {
		why = "no decoder for " + codec;
		OH_AVFormat_Destroy(track_format);
		return false;
	}

	// The decoder is configured from the *track's own* format, which is what carries the
	// codec-specific data (the SPS/PPS the stream needs to start).  Building a fresh format from
	// width and height alone would omit it and produce a decoder that never emits a frame.
	//
	// The output pixel format is set explicitly, and that is the difference between the decoder
	// working and doing nothing at all.  A video decoder has two output modes and *surface* is
	// the default: in surface mode it renders into an `OHNativeWindow` and never asks for input
	// or offers output through the callbacks -- which is exactly the `fed 0` symptom this had
	// (docs/STATUS.md §2.22).  Configuring `OH_MD_KEY_PIXEL_FORMAT` selects *buffer* mode, where
	// the decoder hands its frames over as buffers.
	//
	// Nothing states the default outright; the header's configuration table lists "no value
	// configured" as `AV_ERR_OK` for this key, which is what hid it for two rounds.
	{
		OH_AVFormat *config = OH_AVFormat_Create();
		OH_AVFormat_Copy(config, track_format);
		OH_AVFormat_SetIntValue(config, OH_MD_KEY_PIXEL_FORMAT,
		                        static_cast<int32_t>(AV_PIXEL_FORMAT_YUVI420));

		OH_AVErrCode configured = OH_VideoDecoder_Configure(pass->decoder, config);
		OH_AVFormat_Destroy(config);
		trace("  Configure -> " + std::to_string(configured)
		      + " (pixel format set for buffer mode)");

		// ---------------------------------------------------------------------
		// And if that format is not carried here, ask again without naming one.
		// ---------------------------------------------------------------------
		// `AV_ERR_UNSUPPORT` is 9 (`native_averrors.h`), and it is what a real device returned for the
		// **bundled sample** -- a file the emulator decodes -- so this is not about the user's codec.  The
		// emulator accepts the forced YUVI420; that handset does not.  Forcing a pixel format is how
		// *buffer* mode is selected, so dropping the key risks the decoder changing output mode, and that
		// is exactly why the retry is guarded by the error code: it only happens where the forced format
		// was refused outright, where the alternative is no picture at all.
		//
		// The header's table lists "no value configured" as `AV_ERR_OK` for this key (see the note above),
		// which is what makes the keyless form a legitimate second attempt rather than a guess.
		if (configured == AV_ERR_UNSUPPORT) {
			OH_AVFormat *plain = OH_AVFormat_Create();
			OH_AVFormat_Copy(plain, track_format);
			configured = OH_VideoDecoder_Configure(pass->decoder, plain);
			OH_AVFormat_Destroy(plain);
			trace("  Configure without a pixel format -> " + std::to_string(configured));
		}
		OH_AVFormat_Destroy(track_format);

		if (configured != AV_ERR_OK) {
			why = "the decoder refused the track format (" + std::to_string(configured) + ")";
			return false;
		}
	}

	// The callbacks are registered *before* Prepare, because the decoder starts asking for input
	// during Start: registering afterwards would miss the first buffers and stall immediately,
	// which is exactly the symptom that led here.
	//
	// All four pointers must be set.  The audio side measured that RegisterCallback rejects any
	// null one (returns 3), so on_stream_changed and on_decoder_error are provided even though
	// they have little to do -- a null would fail the whole registration.
	OH_AVCodecCallback callbacks = {};
	callbacks.onError = on_decoder_error;
	callbacks.onStreamChanged = on_stream_changed;
	callbacks.onNeedInputBuffer = on_need_input_buffer;
	callbacks.onNewOutputBuffer = on_new_output_buffer;

	{
		const OH_AVErrCode registered =
			OH_VideoDecoder_RegisterCallback(pass->decoder, callbacks, pass.get());
		trace("  RegisterCallback -> " + std::to_string(registered));
		if (registered != AV_ERR_OK) {
			why = "the decoder refused the callbacks (" + std::to_string(registered) + ")";
			return false;
		}
	}

	const OH_AVErrCode prepared = OH_VideoDecoder_Prepare(pass->decoder);
	trace("  Prepare -> " + std::to_string(prepared));
	if (prepared != AV_ERR_OK) {
		why = "the decoder would not prepare (" + std::to_string(prepared) + ")";
		return false;
	}
	const OH_AVErrCode started = OH_VideoDecoder_Start(pass->decoder);
	trace("  Start -> " + std::to_string(started));
	if (started != AV_ERR_OK) {
		why = "the decoder would not start (" + std::to_string(started) + ")";
		return false;
	}
	pass->started = true;

	// The layout is read *after* Start, because that is when the decoder has committed to an
	// output format and the description is meaningful.
	//
	// Copied field by field, NOT as `agi_video layout = provider`.  That looked like a harmless
	// snapshot and was a shallow copy of an object that owns a source and a descriptor: both
	// copies were destroyed, the second through a dangling pointer, and the crash landed inside
	// `OH_AVSource_Destroy` as heap corruption with nothing in the stack to say why
	// (docs/STATUS.md §2.27).
	VideoLayout layout;
	layout.width = provider.width;
	layout.height = provider.height;
	layout.stride = provider.stride;
	layout.slice_height = provider.slice_height;
	layout.chroma_layout = provider.chroma_layout;
	layout.coded_width = provider.coded_width;
	layout.coded_height = provider.coded_height;
	layout.chroma_swapped = provider.chroma_swapped;
	read_output_layout(pass->decoder, layout);

	pass->demuxer = OH_AVDemuxer_CreateWithSource(pass->source);
	if (!pass->demuxer) {
		why = "no demuxer for the decode pass";
		return false;
	}
	if (OH_AVDemuxer_SelectTrackByID(pass->demuxer, pass->track_index) != AV_ERR_OK) {
		why = "the video track could not be selected";
		return false;
	}

	// Seek to the start of the wanted range, so the demuxer has a read position at all.
	//
	// Seeking is done even when the target is 0, and that is not a no-op: a freshly created
	// demuxer has no position, and `ReadSampleBuffer` on it returned nothing at all -- zero bytes
	// with no error, so the decode saw an immediate end of stream while every step reported
	// success.  "Do not seek" and "seek to zero" are different states.
	const int64_t seek_ms = static_cast<int64_t>(from_frame / provider.fps * 1000.0);
	const OH_AVErrCode sought =
		OH_AVDemuxer_SeekToTime(pass->demuxer, seek_ms, SEEK_MODE_PREVIOUS_SYNC);
	trace("  SeekToTime(" + std::to_string(seek_ms) + ") -> " + std::to_string(sought));

	const int span = target_frame - from_frame + 1;
	int32_t produced = 0;
	int32_t fed = 0;
	int32_t failed_pushes = 0;
	bool input_exhausted = false;

	// The loop is driven to a *known* number of output frames, not by "keep going while input
	// is available".
	//
	// That distinction is the whole bug this had: the first version broke out as soon as
	// QueryInputBuffer failed, but a decoder needs several frames in flight before it emits
	// anything, so the very first call could fail, the loop would exit, and the frame would
	// come back "could not be decoded" even though everything was configured correctly.
	//
	// The bound on output frames is what stops a malformed stream from hanging the UI thread.
	const int wanted = span;

	trace("  layout: " + std::to_string(layout.width) + "x" + std::to_string(layout.height)
	      + " stride=" + std::to_string(layout.stride)
	      + " slice=" + std::to_string(layout.slice_height)
	      + " chroma=" + std::to_string(layout.chroma_layout));

	// The loop is driven by the callbacks: wait for the decoder to offer a buffer index, use it,
	// and repeat until `wanted` frames have come out.
	//
	// Every wait has a timeout, and every exit path is a real condition rather than a guess,
	// because this runs on the UI thread and a decoder that stops responding must not freeze the
	// application.
	for (int guard = 0; guard < wanted * 8 + 64 && produced < wanted; ++guard) {
		uint32_t in_index = 0;
		OH_AVBuffer *in = nullptr;
		const bool is_first_round = (guard == 0);
		{
			std::unique_lock<std::mutex> lock(pass->mutex);
			pass->ready.wait_for(lock, std::chrono::milliseconds(500), [&] {
				return !pass->input_queue.empty() || pass->failed || pass->eos;
			});

			if (is_first_round) {
				trace("  first wait: input=" + std::to_string(pass->input_queue.size())
				      + " output=" + std::to_string(pass->output_queue.size())
				      + " failed=" + (pass->failed ? "yes" : "no"));
			}
			if (pass->failed) {
				why = "the decoder reported error " + std::to_string(pass->error_code);
				return false;
			}
			if (!pass->input_queue.empty()) {
				in_index = pass->input_queue.back().first;
				in = pass->input_queue.back().second;
				pass->input_queue.pop_back();
			}
		}

		// --- feed, if the decoder offered a buffer ---------------------------
		//
		// The buffer comes from the callback rather than from `GetInputBuffer`, which returns
		// null here.  That single mistake is what made three consecutive attempts decode
		// nothing while every step reported success.
		if (in && !input_exhausted) {
			OH_AVBuffer *sample = OH_AVBuffer_Create(1024 * 1024);
			if (sample) {
				const OH_AVErrCode read =
					OH_AVDemuxer_ReadSampleBuffer(pass->demuxer, pass->track_index, sample);

				OH_AVCodecBufferAttr attr = {};
				OH_AVBuffer_GetBufferAttr(sample, &attr);

				// Whether there is a sample is decided by the *buffer*, not by the return code.
				//
				// `ReadSampleBuffer` answers `AV_ERR_UNKNOWN` when it reaches the end of the
				// stream, and a stream ends on the very same call that still delivers its last
				// sample.  Treating "not OK" as "no data" therefore declared end-of-stream on the
				// first read and fed the decoder nothing at all -- `fed 0, produced 0, eos yes`
				// with every step reporting success (docs/STATUS.md §2.27).  The size is the
				// fact; the code is a hint.
				if (read == AV_ERR_OK && attr.size > 0) {
					const uint8_t *src = OH_AVBuffer_GetAddr(sample);
					uint8_t *dst = OH_AVBuffer_GetAddr(in);
					const int32_t capacity = OH_AVBuffer_GetCapacity(in);
					if (src && dst && attr.size <= capacity) {
						std::memcpy(dst, src, static_cast<size_t>(attr.size));
						OH_AVBuffer_SetBufferAttr(in, &attr);
						if (OH_VideoDecoder_PushInputBuffer(pass->decoder, in_index) == AV_ERR_OK)
							++fed;
					}
					else {
						// The buffer must still go back, or the decoder runs out of input and
						// stalls -- which is indistinguishable from a hang.
						OH_VideoDecoder_PushInputBuffer(pass->decoder, in_index);
					}
				}
				else {
					// Genuinely nothing left.  Tell the decoder so it flushes what it still holds;
					// only now does running out of input mean anything permanent.
					input_exhausted = true;
					OH_AVCodecBufferAttr eos = {};
					eos.flags = AVCODEC_BUFFER_FLAGS_EOS;
					OH_AVBuffer_SetBufferAttr(in, &eos);
					OH_VideoDecoder_PushInputBuffer(pass->decoder, in_index);
				}
				OH_AVBuffer_Destroy(sample);
			}
			else {
				// No sample buffer: return the input buffer so the pipeline keeps moving.
				OH_AVCodecBufferAttr discard = {};
				discard.flags = AVCODEC_BUFFER_FLAGS_DISCARD;
				OH_AVBuffer_SetBufferAttr(in, &discard);
				OH_VideoDecoder_PushInputBuffer(pass->decoder, in_index);
			}
		}

		// --- collect whatever came out --------------------------------------
		std::vector<std::pair<uint32_t, OH_AVBuffer *>> outputs;
		{
			std::lock_guard<std::mutex> lock(pass->mutex);
			outputs.swap(pass->output_queue);
		}

		for (auto const &entry : outputs) {
			const uint32_t out_index = entry.first;
			OH_AVBuffer *out_buffer = entry.second;
			if (!out_buffer) {
				OH_VideoDecoder_FreeOutputBuffer(pass->decoder, out_index);
				continue;
			}

			OH_AVCodecBufferAttr out_attr = {};
			OH_AVBuffer_GetBufferAttr(out_buffer, &out_attr);
			const uint8_t *frame = OH_AVBuffer_GetAddr(out_buffer);

			// The decode starts at `from_frame`, so the k-th frame that comes out is frame
			// `from_frame + k`.  Counted rather than compared by timestamp because a decoder may
			// not preserve the container's timestamps exactly.
			if (frame && out_attr.size > 0) {
				const int32_t index = from_frame + produced;
				++produced;
				if (frames_decoded)
					++*frames_decoded;
				if (index >= from_frame) {
					// Converted straight into its slot in the block, so the frames the decoder emits
					// on the way to the target are kept rather than discarded.  That is what makes a
					// served window possible; converting only the target is what made playback decode
					// the same range again for every frame.
					const size_t frame_bytes = static_cast<size_t>(layout.width) * layout.height * 3;
					const size_t at = static_cast<size_t>(index - from_frame) * frame_bytes;
					if (out.size() < at + frame_bytes)
						out.resize(at + frame_bytes);
					if (frame_to_rgb(layout, frame, static_cast<size_t>(out_attr.size),
					                 out.data() + at, frame_bytes) && out_frames)
						*out_frames = index - from_frame + 1;
				}
				OH_VideoDecoder_FreeOutputBuffer(pass->decoder, out_index);
				if (index == target_frame)
					return true;
				continue;
			}

			const bool eos = (out_attr.flags & AVCODEC_BUFFER_FLAGS_EOS) != 0;
			OH_VideoDecoder_FreeOutputBuffer(pass->decoder, out_index);
			if (eos) {
				std::lock_guard<std::mutex> lock(pass->mutex);
				pass->eos = true;
				break;
			}
		}

		{
			std::lock_guard<std::mutex> lock(pass->mutex);
			if (pass->eos && pass->output_queue.empty())
				break;
		}
	}

	// The counts exist for this diagnostic: when a frame cannot be decoded, knowing how many
	// samples actually went in is the difference between "the stream is not decodable" and
	// "nothing was ever pushed".
	trace("  ended: produced=" + std::to_string(produced) + " fed=" + std::to_string(fed)
	      + " eos=" + (input_exhausted ? "yes" : "no"));
	why = "the decode produced nothing: wanted " + std::to_string(wanted) + ", produced "
		+ std::to_string(produced) + ", fed " + std::to_string(fed) + ", eos "
		+ (input_exhausted ? "yes" : "no");
	return false;
}

} // namespace

/// Read bytes for the source, from a descriptor this provider owns.
///
/// `pos` is relative to the start of the entry, which is why `offset` is added here: a raw file
/// descriptor from a HAP points at the whole archive, and the media is a slice of it.  Getting
/// this wrong would not fail loudly -- it would parse whatever bytes happened to be at the start
/// of the archive and report "not a media source".
int32_t video_read_at(OH_AVBuffer *data, int32_t length, int64_t pos, void *user_data) {
	auto *provider = static_cast<agi_video *>(user_data);
	if (!provider || !data || length <= 0)
		return 0;

	// Clamped rather than failed: a read that runs past the end is reported as a short read, which
	// is what a reader expects, and returning an error for it would break the container parser's
	// normal end-of-file handling.
	int64_t remaining = provider->size - pos;
	if (remaining <= 0)
		return 0;
	if (remaining < length)
		length = static_cast<int32_t>(remaining);

	uint8_t *destination = OH_AVBuffer_GetAddr(data);
	if (!destination)
		return 0;

	// `pread` rather than `lseek` + `read`: the parser reads from more than one thread, and a
	// shared file position would interleave those reads into garbage.
	const ssize_t got = pread(provider->fd, destination, static_cast<size_t>(length),
	                          provider->offset + pos);
	return got > 0 ? static_cast<int32_t>(got) : 0;
}

extern "C" {

agi_video *agi_video_open_fd(int32_t fd, int64_t offset, int64_t size) {
	clear_error();

	auto provider = std::make_unique<agi_video>();
	provider->offset = offset;
	provider->size = size;

	if (fd < 0 || size <= 0) {
		fail(AGI_ERR_INVALID_ARG, "agi_video_open_fd: no descriptor or no length");
		return nullptr;
	}

	// The descriptor is duplicated straight away, so the provider does not depend on the caller
	// keeping theirs open.  From here on the two are independent.
	provider->fd = dup(fd);
	if (provider->fd < 0) {
		fail(AGI_ERR_IO, "agi_video_open_fd: could not take a descriptor");
		return nullptr;
	}

	// Opened from the *duplicated* descriptor, with the offset and length of the entry inside the
	// archive.
	//
	// The callback data source (`OH_AVSource_CreateWithDataSourceExt`) is the more general API and
	// was tried first, because it does not depend on a descriptor at all.  It parsed the container
	// far enough to report the duration, then handed the demuxer nothing: `ReadSampleBuffer`
	// returned 0 bytes with no error, so decoding saw an immediate end of stream.  The
	// descriptor form is the one that is known to work on this platform, and the lifetime problem
	// it had is solved by owning the descriptor rather than by changing the API.
	OH_AVSource *source = OH_AVSource_CreateWithFD(provider->fd, offset, size);
	if (!source) {
		fail(AGI_ERR_UNKNOWN_FORMAT, "agi_video_open_fd: not a media source");
		return nullptr;
	}
	provider->source = source;

	OH_AVFormat *source_format = OH_AVSource_GetSourceFormat(source);
	// The duration is on the *source*, not the track: a track-level query returns 0 on this
	// platform (see docs/STATUS.md §2.21).
	provider->duration_us = format_long(source_format, OH_MD_KEY_DURATION, 0);
	if (source_format)
		OH_AVFormat_Destroy(source_format);

	OH_AVFormat *track_format = nullptr;
	const int32_t track = find_video_track(source, &track_format);
	if (track < 0 || !track_format) {
		fail(AGI_ERR_UNKNOWN_FORMAT, "agi_video_open_fd: no video track");
		return nullptr;
	}

	provider->width = format_int(track_format, OH_MD_KEY_WIDTH, 0);
	provider->height = format_int(track_format, OH_MD_KEY_HEIGHT, 0);
	provider->fps = format_double(track_format, OH_MD_KEY_FRAME_RATE, 0.0);
	provider->coded_width = provider->width;
	provider->coded_height = provider->height;
	provider->stride = provider->width;
	provider->slice_height = provider->height;
	OH_AVFormat_Destroy(track_format);

	// The display aspect ratio is reported as the coded ratio, because this platform's headers
	// declare no key for a container-stated DAR.  Stated plainly rather than approximated: a
	// provider that guessed would letterbox anamorphic content wrongly, and the coded ratio is
	// the honest fallback.
	if (provider->height > 0)
		provider->dar = static_cast<double>(provider->width) / provider->height;

	if (provider->width <= 0 || provider->height <= 0 || provider->fps <= 0.0) {
		OH_AVSource_Destroy(source);
		fail(AGI_ERR_UNKNOWN_FORMAT, "agi_video_open_fd: the video track is not usable");
		return nullptr;
	}

	// The frame count is derived rather than read: containers rarely state it, and the duration
	// and frame rate are both reliable.  Rounded to nearest because a duration is rarely an
	// exact multiple of a frame period, and truncating would lose the last frame.
	if (provider->duration_us > 0) {
		const double seconds = provider->duration_us / 1000000.0;
		provider->frame_count = static_cast<int32_t>(seconds * provider->fps + 0.5);
	}
	if (provider->frame_count <= 0)
		provider->frame_count = 1;

	// Kept for the keyframe scan, which runs later and needs to know which track to read.
	provider->video_track_index = static_cast<uint32_t>(track);

	// The keyframe list is **not** built here.  See `keyframes_built` on the struct: doing it at open cost
	// over twenty seconds on a real file and blocked the caller's thread long enough for the system to call
	// it a freeze, for a list that nothing on the frame path reads.
	//
	// The source is kept, not destroyed: decoding needs it for every frame, and the descriptor behind it is
	// this object's own (see the destructor).

	return provider.release();
}

void agi_video_close(agi_video *video) {
	delete video;
}

int32_t agi_video_width(const agi_video *video) {
	return video ? video->width : 0;
}

int32_t agi_video_height(const agi_video *video) {
	return video ? video->height : 0;
}

double agi_video_dar(const agi_video *video) {
	return video ? video->dar : 0.0;
}

double agi_video_fps(const agi_video *video) {
	return video ? video->fps : 0.0;
}

int32_t agi_video_frame_count(const agi_video *video) {
	return video ? video->frame_count : 0;
}

int64_t agi_video_duration_ms(const agi_video *video) {
	return video ? video->duration_us / 1000 : 0;
}

namespace {

/// Fill in the keyframe list, once, on the first question that needs it.
///
/// Demuxes the whole file and collects the samples the container flags as sync frames.  That is the only
/// way to learn where the keyframes are without decoding, and it is why this is deferred rather than
/// removed: it is real work, and it is work no frame needs.
///
/// The cost is measured and kept rather than assumed, because the whole reason this function exists is
/// that the cost was assumed to be small: the comment at the eager call site said one pass over the sample
/// headers "is far cheaper than a decode", which was true of the 770 KB sample it was written against.
void ensure_keyframes(agi_video *video) {
	if (!video || video->keyframes_built)
		return;
	video->keyframes_built = true;

	const auto started = std::chrono::steady_clock::now();

	if (video->source) {
		OH_AVDemuxer *demuxer = OH_AVDemuxer_CreateWithSource(video->source);
		if (demuxer && OH_AVDemuxer_SelectTrackByID(demuxer, video->video_track_index) == AV_ERR_OK) {
			OH_AVBuffer *buffer = OH_AVBuffer_Create(1024 * 1024);
			if (buffer) {
				int32_t index = 0;
				while (index < video->frame_count * 2 + 16) {
					if (OH_AVDemuxer_ReadSampleBuffer(demuxer, video->video_track_index, buffer) != AV_ERR_OK)
						break;
					OH_AVCodecBufferAttr attr = {};
					OH_AVBuffer_GetBufferAttr(buffer, &attr);
					if ((attr.flags & AVCODEC_BUFFER_FLAGS_SYNC_FRAME) != 0) {
						// A sample's position is its timestamp, not its ordinal: the demuxer does not
						// number frames, and assuming it did would put every keyframe at the wrong index.
						const int32_t frame =
							static_cast<int32_t>(attr.pts / 1000000.0 * video->fps + 0.5);
						video->keyframes.push_back(std::max(0, frame));
					}
					++index;
				}
				OH_AVBuffer_Destroy(buffer);
			}
			OH_AVDemuxer_Destroy(demuxer);
		}
	}

	// Frame 0 is a keyframe by definition; a stream whose first sample is not flagged as one is a container
	// quirk, and treating frame 0 as a keyframe is what keeps the first GetFrame from searching for one
	// that does not exist.
	if (video->keyframes.empty() || video->keyframes.front() != 0)
		video->keyframes.insert(video->keyframes.begin(), 0);

	video->keyframes_build_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now() - started).count();
}

} // namespace

/// How long building the keyframe list took, in milliseconds, or -1 if it has not been built.
///
/// Reported rather than logged, so a caller can show it and a probe can assert on it.  The number this
/// returns on a large file is the reason the build is no longer done at open, and having it available is
/// what keeps that decision checkable instead of remembered.
int64_t agi_video_keyframes_build_ms(const agi_video *video) {
	return video ? video->keyframes_build_ms : -1;
}

/// How much work the last frame request cost: decode passes, and frames the decoder emitted.
///
/// Two numbers rather than one, because they separate the two explanations for a slow preview.  A large
/// `passes` means the fallback loop ran and the same range was decoded over and over -- a fault in this
/// code.  A large `frames` with `passes == 1` means the requested frame genuinely sits far from its
/// keyframe, which is the file's shape and cannot be fixed here.
int32_t agi_video_last_frame_passes(const agi_video *video) {
	return video ? video->last_request_passes : 0;
}

int32_t agi_video_window_hits(const agi_video *video) {
	return video ? video->window_hits : 0;
}

int32_t agi_video_window_misses(const agi_video *video) {
	return video ? video->window_misses : 0;
}

int32_t agi_video_last_frame_decoded(const agi_video *video) {
	return video ? video->last_request_frames_decoded : 0;
}

int32_t agi_video_keyframe_count(const agi_video *video) {
	if (!video)
		return 0;
	ensure_keyframes(const_cast<agi_video *>(video));
	return static_cast<int32_t>(video->keyframes.size());
}

int32_t agi_video_keyframes(const agi_video *video, int32_t *out, int32_t max) {
	if (!video || !out || max <= 0)
		return 0;
	ensure_keyframes(const_cast<agi_video *>(video));
	int32_t n = 0;
	for (int32_t frame : video->keyframes) {
		if (n >= max)
			break;
		out[n++] = frame;
	}
	return n;
}

/// The keyframe at or before `frame`, which is where a decode pass for `frame` must begin.
int32_t agi_video_keyframe_at_or_before(const agi_video *video, int32_t frame) {
	if (!video)
		return 0;
	ensure_keyframes(const_cast<agi_video *>(video));
	int32_t best = 0;
	for (int32_t key : video->keyframes) {
		if (key <= frame)
			best = key;
		else
			break;
	}
	return best;
}

agi_status agi_video_frame_rgb(agi_video *video, int32_t frame, uint8_t *out, int32_t capacity,
                               int32_t *out_width, int32_t *out_height) {
	// Each decode attempt starts a fresh trace, so what is readable afterwards describes the
	// attempt that just happened rather than an accumulation of every frame ever asked for.
	trace_clear();
	clear_error();
	if (!video || !out || capacity <= 0) {
		fail(AGI_ERR_INVALID_ARG, "agi_video_frame_rgb: null argument");
		return AGI_ERR_INVALID_ARG;
	}
	if (frame < 0 || frame >= video->frame_count) {
		// Clamped rather than refused: a preview that asks for one frame past the end (which a
		// rounding error at the last frame makes easy) should show the last frame, not an error.
		frame = std::clamp(frame, 0, video->frame_count - 1);
	}

	const size_t needed = static_cast<size_t>(video->width) * video->height * 3;
	if (static_cast<size_t>(capacity) < needed) {
		fail(AGI_ERR_INVALID_ARG, "agi_video_frame_rgb: the buffer is too small");
		return AGI_ERR_INVALID_ARG;
	}

	// ---------------------------------------------------------------------
	// Serve from the window when it covers the request.
	// ---------------------------------------------------------------------
	// The check is a range, not an equality: this is the whole fix for playback.  With one cached frame
	// every advance missed and re-decoded from a keyframe; with a window, advancing through the block
	// touches the decoder not at all.
	const bool in_window = video->cached_count > 0
		&& frame >= video->cached_first
		&& frame < video->cached_first + video->cached_count
		&& video->cached_rgb.size() >=
		   static_cast<size_t>(frame - video->cached_first + 1) * needed;
	if (in_window) {
		++video->window_hits;
		video->last_request_passes = 0;
		video->last_request_frames_decoded = 0;
		std::memcpy(out, video->cached_rgb.data()
		            + static_cast<size_t>(frame - video->cached_first) * needed, needed);
		if (out_width)
			*out_width = video->width;
		if (out_height)
			*out_height = video->height;
		return AGI_OK;
	}

	{
		++video->window_misses;
		// Reset the cost counters: they describe **this** request, not everything since the file opened.
		video->last_request_passes = 0;
		video->last_request_frames_decoded = 0;

		std::vector<uint8_t> decoded;
		std::string why;
		int32_t start = agi_video_keyframe_at_or_before(video, frame);
		++video->last_request_passes;
		// The target is the requested frame **plus a lookahead**, so one pass fills the block that the
		// frames after this one will be served from.  Bounded by the end of the file, which is not an
		// error: near the end the block is simply shorter.
		int32_t target = std::min(frame + agi_video::kCachedFrames - 1, video->frame_count - 1);
		int32_t block_frames = 0;
		if (!decode_range(*video, start, target, decoded, why,
		                  &video->last_request_frames_decoded, &block_frames)) {
			// A long run from a keyframe can fail on this decoder -- measured, with
			// AV_ERR_UNSUPPORT after about 126 frames in one pass.  Rather than report the frame
			// as unavailable, the nearest earlier frame that *can* be decoded is returned, and
			// the window is keyed on that index so the caller is not told a lie about which frame
			// it is holding.
			//
			// This is a real degradation and is named as one: the picture is the closest one the
			// decoder would produce, not necessarily the requested frame.  A preview showing the
			// previous frame is far better than a preview showing nothing, and the alternative --
			// failing -- leaves the display blank for exactly the frames a user is most likely
			// scrubbing toward.
			//
			// The lookahead is **reduced on each retry** as well as the target: the failure is a
			// property of how far the run goes, so asking for less on the way back is what lets it
			// succeed at all.  Asking for the same distance from an earlier start is what made the
			// old loop run thirty-two times before it found a length this decoder would accept.
			int32_t lookahead = agi_video::kCachedFrames - 1;
			bool recovered = false;
			for (int32_t attempt = 0; attempt < 8 && !recovered; ++attempt) {
				lookahead = std::max(0, lookahead / 2);
				if (frame - 1 < 0)
					break;
				start = agi_video_keyframe_at_or_before(video, frame - 1);
				target = std::min(frame - 1 + lookahead, frame);
				++video->last_request_passes;
				block_frames = 0;
				recovered = decode_range(*video, start, target, decoded, why,
				                         &video->last_request_frames_decoded, &block_frames);
			}
			if (!recovered) {
				// The reason is carried into the error text rather than printed: a print inside
				// the app goes nowhere observable, and the caller is the one that can show it.
				fail(AGI_ERR_IO, "agi_video_frame_rgb: " + why);
				return AGI_ERR_IO;
			}
			trace("  recovered with a shorter block: " + std::to_string(block_frames) + " frame(s)");
		}
		video->cached_rgb = std::move(decoded);
		video->cached_first = start;
		video->cached_count = block_frames;
		if (frame < video->cached_first || frame >= video->cached_first + block_frames) {
			// The block does not contain the request: a fallback returned fewer frames than asked for.
			// Reported rather than memcpy'd from the wrong offset, because silently showing a different
			// frame is the failure this whole path exists to avoid.
			fail(AGI_ERR_IO, "agi_video_frame_rgb: the decoded block does not contain frame "
			     + std::to_string(frame));
			return AGI_ERR_IO;
		}
	}

	std::memcpy(out, video->cached_rgb.data()
	            + static_cast<size_t>(frame - video->cached_first) * needed, needed);
	if (out_width)
		*out_width = video->width;
	if (out_height)
		*out_height = video->height;
	return AGI_OK;
}

/// The trace of the most recent decode attempt, as a NUL-terminated string.
///
/// Borrowed storage owned by this translation unit, valid until the next decode.  Exists because
/// the decode runs inside the application, where a print goes nowhere observable -- three rounds
/// were spent eliminating hypotheses one at a time for want of exactly this.
extern "C" const char *agi_video_last_trace() {
	std::lock_guard<std::mutex> lock(g_trace_mutex);
	return g_trace.c_str();
}

// ---------------------------------------------------------------------------
// Video controller
// ---------------------------------------------------------------------------

/// The position arithmetic for a video, separated from the decoding.
///
/// Nothing here touches the decoder: it is all conversion and clamping, which is the part that
/// can be wrong in ways a picture cannot show.  Keeping it apart is what lets the position be
/// checked without decoding a single frame.
namespace {

/// Round a time to the nearest frame, clamped into the video.
///
/// Rounds to nearest rather than truncating: with truncation, a time taken from a frame's own
/// start can land on the previous frame after a round trip through milliseconds, which shows up
/// as "selecting a frame moves you one back".
int32_t frame_from_ms(double fps, int32_t frame_count, int64_t ms) {
	if (fps <= 0.0 || frame_count <= 0)
		return 0;

	const double raw = static_cast<double>(ms) / 1000.0 * fps;
	int32_t frame = static_cast<int32_t>(raw + (raw >= 0.0 ? 0.5 : -0.5));
	if (frame < 0)
		frame = 0;
	if (frame >= frame_count)
		frame = frame_count - 1;
	return frame;
}

} // namespace

struct agi_video_controller {
	/// Borrowed.
	agi_video *video = nullptr;
	/// The current frame, or -1 before the first jump.
	int32_t frame = -1;
	/// Copied rather than fetched: these are read on every step of a scrub, and the provider
	/// cannot change underneath.
	double fps = 0.0;
	int32_t frame_count = 0;
};

extern "C" agi_video_controller *agi_video_controller_create(agi_video *video) {
	clear_error();
	if (!video) {
		fail(AGI_ERR_INVALID_ARG, "agi_video_controller_create: no video");
		return nullptr;
	}

	auto *controller = new agi_video_controller();
	controller->video = video;
	controller->fps = agi_video_fps(video);
	controller->frame_count = agi_video_frame_count(video);
	// Start at the first frame rather than at "no position": a caller that asks for the timecode
	// before jumping should get a real answer, and frame 0 is the only one that is true without
	// being told.
	controller->frame = controller->frame_count > 0 ? 0 : -1;
	return controller;
}

extern "C" void agi_video_controller_destroy(agi_video_controller *controller) {
	delete controller;
}

extern "C" int32_t agi_video_controller_frame(const agi_video_controller *controller) {
	return controller ? controller->frame : -1;
}

extern "C" agi_status agi_video_controller_jump_to_frame(agi_video_controller *controller,
                                                         int32_t frame) {
	clear_error();
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "agi_video_controller_jump_to_frame: no controller");
		return AGI_ERR_INVALID_ARG;
	}

	// Clamped rather than refused.  A caller computing a frame from a time can be one past the
	// end through rounding, and an error there would be an error on almost every seek; the last
	// frame is the honest answer to "show me 10.03s of a 10.00s video".
	controller->frame = std::clamp(frame, 0, controller->frame_count > 0
	                                                ? controller->frame_count - 1
	                                                : 0);
	return AGI_OK;
}

extern "C" agi_status agi_video_controller_jump_to_time(agi_video_controller *controller,
                                                        int64_t ms) {
	clear_error();
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "agi_video_controller_jump_to_time: no controller");
		return AGI_ERR_INVALID_ARG;
	}
	controller->frame = frame_from_ms(controller->fps, controller->frame_count, ms);
	return AGI_OK;
}

extern "C" agi_status agi_video_controller_next_frame(agi_video_controller *controller) {
	clear_error();
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "agi_video_controller_next_frame: no controller");
		return AGI_ERR_INVALID_ARG;
	}
	if (controller->frame < controller->frame_count - 1)
		++controller->frame;
	return AGI_OK;
}

extern "C" agi_status agi_video_controller_prev_frame(agi_video_controller *controller) {
	clear_error();
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "agi_video_controller_prev_frame: no controller");
		return AGI_ERR_INVALID_ARG;
	}
	if (controller->frame > 0)
		--controller->frame;
	return AGI_OK;
}

extern "C" int32_t agi_video_controller_next_keyframe(const agi_video_controller *controller) {
	if (!controller || !controller->video)
		return -1;

	const int32_t count = agi_video_keyframe_count(controller->video);
	std::vector<int32_t> keys(static_cast<size_t>(count > 0 ? count : 1));
	const int32_t written = agi_video_keyframes(controller->video, keys.data(), count);

	// Strictly after the current frame, so stepping repeatedly through keyframes from a keyframe
	// moves rather than standing still.
	for (int32_t i = 0; i < written; ++i) {
		if (keys[static_cast<size_t>(i)] > controller->frame)
			return keys[static_cast<size_t>(i)];
	}
	return -1;
}

extern "C" int32_t agi_video_controller_prev_keyframe(const agi_video_controller *controller) {
	if (!controller || !controller->video)
		return -1;

	const int32_t count = agi_video_keyframe_count(controller->video);
	std::vector<int32_t> keys(static_cast<size_t>(count > 0 ? count : 1));
	const int32_t written = agi_video_keyframes(controller->video, keys.data(), count);

	// Strictly before the current frame, scanned backwards so the nearest one wins.
	for (int32_t i = written - 1; i >= 0; --i) {
		if (keys[static_cast<size_t>(i)] < controller->frame)
			return keys[static_cast<size_t>(i)];
	}
	return -1;
}

extern "C" int64_t agi_video_controller_frame_start_ms(const agi_video_controller *controller,
                                                       int32_t frame) {
	if (!controller || controller->fps <= 0.0)
		return 0;
	// Truncated rather than rounded: a frame's start is a boundary, and rounding it would let
	// the boundary drift into the neighbouring frame's span.
	return static_cast<int64_t>(frame / controller->fps * 1000.0);
}

extern "C" int32_t agi_video_controller_frame_at_ms(const agi_video_controller *controller,
                                                    int64_t ms) {
	if (!controller)
		return 0;
	return frame_from_ms(controller->fps, controller->frame_count, ms);
}

extern "C" int32_t agi_video_timecode(int64_t ms, char *out, int32_t capacity) {
	if (!out || capacity <= 0)
		return -1;

	const bool negative = ms < 0;
	int64_t remaining = negative ? -ms : ms;

	const int64_t hours = remaining / 3600000;
	remaining -= hours * 3600000;
	const int64_t minutes = remaining / 60000;
	remaining -= minutes * 60000;
	const int64_t seconds = remaining / 1000;
	const int64_t centiseconds = (remaining - seconds * 1000) / 10;

	// Aegisub's own form: the hour is padded to one digit rather than two, because a subtitle
	// file's timecodes are written that way and a mismatch here shows up as every timecode in
	// the UI differing from the file.
	const int written = std::snprintf(out, static_cast<size_t>(capacity),
	                                  "%s%" PRId64 ":%02" PRId64 ":%02" PRId64 ".%02" PRId64,
	                                  negative ? "-" : "", hours, minutes, seconds, centiseconds);
	return (written < 0 || written >= capacity) ? -1 : written;
}

extern "C" agi_status agi_video_display_size(const agi_video *video, int32_t max_width,
                                             int32_t max_height, int32_t *out_width,
                                             int32_t *out_height) {
	clear_error();
	if (!video || !out_width || !out_height) {
		fail(AGI_ERR_INVALID_ARG, "agi_video_display_size: null argument");
		return AGI_ERR_INVALID_ARG;
	}
	if (max_width <= 0 || max_height <= 0) {
		fail(AGI_ERR_INVALID_ARG, "agi_video_display_size: the box has no area");
		return AGI_ERR_INVALID_ARG;
	}

	const int32_t width = agi_video_width(video);
	const int32_t height = agi_video_height(video);
	const double dar = agi_video_dar(video);
	if (width <= 0 || height <= 0 || dar <= 0.0) {
		fail(AGI_ERR_INVALID_ARG, "agi_video_display_size: the video has no usable size");
		return AGI_ERR_INVALID_ARG;
	}

	// Fit by the aspect ratio, not the coded size: anamorphic content has a display ratio that
	// differs from width/height, and fitting by the coded size stretches it.
	const double display_height =
		std::min(static_cast<double>(max_height),
	             static_cast<double>(max_width) / dar);
	const double display_width = display_height * dar;

	*out_width = std::max(1, static_cast<int32_t>(display_width));
	*out_height = std::max(1, static_cast<int32_t>(display_height));
	return AGI_OK;
}

} // extern "C"
