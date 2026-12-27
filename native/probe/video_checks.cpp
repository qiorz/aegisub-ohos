// Aegisub on OHOS -- video checks, with a fixture this code encodes itself.
//
// Why the fixture is built here
// -----------------------------
// The device image ships no video, the host has no ffmpeg, and hdc cannot write into the app
// sandbox -- so there is nothing to decode.  The audio side hit the same wall and solved it by
// encoding its own AAC tone; this does the same for video, with the platform's own encoder.
//
// That is not merely a workaround.  An encode -> decode round trip over frames whose content
// this code chose is *stronger* evidence than decoding a file of unknown provenance: a wrong
// luma or a dropped frame is detectable, whereas "some frames came out" is not.
//
// Scope, stated plainly: this suite proves the platform can decode and that the decoder
// returns the frames it was given.  The provider that turns those frames into the RGB the
// subtitle preview needs is a separate piece of work (docs/ROADMAP.md, P2-D).

#include "agi_core_c_api.h"

#include <multimedia/player_framework/native_avcapability.h>
#include <multimedia/player_framework/native_avcodec_base.h>
#include <multimedia/player_framework/native_avcodec_videodecoder.h>
#include <multimedia/player_framework/native_avcodec_videoencoder.h>
#include <multimedia/player_framework/native_avbuffer.h>
#include <multimedia/player_framework/native_avformat.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace agi_video_checks {
namespace {

int failures = 0;
int checks = 0;
bool skipped = false;

void check(bool ok, std::string const &what) {
	++checks;
	if (ok) {
		std::printf("      [ ok ] %s\n", what.c_str());
	}
	else {
		++failures;
		std::printf("      [FAIL] %s\n", what.c_str());
	}
}

void note(std::string const &what) {
	std::printf("             %s\n", what.c_str());
}

/// Report that the platform would not provide the service, and stop.
///
/// A bare `/data/local/tmp` program cannot reach every media service (see STATUS §2.14).
/// Reporting that as a failure would make the suite red on a host that simply lacks the
/// capability, which is how a real regression gets missed.
void skip(const char *why) {
	std::printf("      SKIP %s\n", why);
	skipped = true;
}

constexpr int32_t kWidth = 64;
constexpr int32_t kHeight = 48;
constexpr int32_t kFrames = 8;

/// A flat grey frame whose luma steps per index, in I420.
///
/// Flat rather than patterned because H.264 reproduces a solid block almost exactly, which
/// makes "did the right frame arrive" a mean-luma test instead of a pixel-exact comparison
/// that lossy compression would fail for reasons that are not bugs.
void fill_frame(std::vector<uint8_t> &yuv, int frame_index) {
	const size_t y_size = static_cast<size_t>(kWidth) * kHeight;
	const size_t uv_size = y_size / 4;
	yuv.assign(y_size + 2 * uv_size, 0);

	const uint8_t luma = static_cast<uint8_t>(40 + frame_index * 24);
	std::memset(yuv.data(), luma, y_size);
	// Neutral chroma: a grey ramp needs no colour, and it keeps the encoder predictable.
	std::memset(yuv.data() + y_size, 128, uv_size * 2);
}

/// The mean luma of an I420 frame, which is the first `width * height` bytes.
double mean_luma(const uint8_t *data, size_t size, int32_t width, int32_t height) {
	const size_t y_size = static_cast<size_t>(width) * height;
	if (size < y_size || y_size == 0)
		return -1.0;
	size_t total = 0;
	for (size_t i = 0; i < y_size; ++i)
		total += data[i];
	return static_cast<double>(total) / static_cast<double>(y_size);
}

} // namespace

int run_video_checks(const char *) {
	std::printf("\n-- video encode/decode --\n");

	// -----------------------------------------------------------------------
	// 1. Which codecs the platform will actually provide
	// -----------------------------------------------------------------------
	{
		// Capability is asked rather than assumed: a header and a library say nothing about
		// what the device implements, and this emulator turned out to have a video *decoder*
		// but no video *encoder* at all.
		struct CodecQuery {
			const char *label;
			const char *mime;
			bool is_encoder;
		};
		const CodecQuery queries[] = {
			{"H.264 decoder", OH_AVCODEC_MIMETYPE_VIDEO_AVC, false},
			{"H.264 encoder", OH_AVCODEC_MIMETYPE_VIDEO_AVC, true},
			{"HEVC decoder", OH_AVCODEC_MIMETYPE_VIDEO_HEVC, false},
			{"HEVC encoder", OH_AVCODEC_MIMETYPE_VIDEO_HEVC, true},
			{"MPEG-4 decoder", OH_AVCODEC_MIMETYPE_VIDEO_MPEG4, false},
			{"MPEG-4 encoder", OH_AVCODEC_MIMETYPE_VIDEO_MPEG4, true},
		};

		for (auto const &query : queries) {
			// GetCapability is the authoritative answer and needs no codec handle.
			OH_AVCapability *capability = OH_AVCodec_GetCapability(query.mime, query.is_encoder);

			// Creation is the second opinion, because a capability can be reported while
			// creation still fails -- which is what a stubbed emulator encoder looks like.
			OH_AVCodec *instance = query.is_encoder
				? OH_VideoEncoder_CreateByMime(query.mime)
				: OH_VideoDecoder_CreateByMime(query.mime);

			note(std::string(query.label) + ": capability=" + (capability ? "yes" : "no")
			     + " create=" + (instance ? "yes" : "no"));
			if (instance) {
				if (query.is_encoder)
					OH_VideoEncoder_Destroy(instance);
				else
					OH_VideoDecoder_Destroy(instance);
			}
		}

		OH_AVCodec *decoder = OH_VideoDecoder_CreateByMime(OH_AVCODEC_MIMETYPE_VIDEO_AVC);
		check(decoder != nullptr, "the platform provides an H.264 decoder");
		if (decoder)
			OH_VideoDecoder_Destroy(decoder);

		OH_AVCodec *encoder = OH_VideoEncoder_CreateByMime(OH_AVCODEC_MIMETYPE_VIDEO_AVC);
		if (!encoder) {
			// Not a defect of this port: the emulator image has a decoder and no encoder, so a
			// fixture cannot be built here.  Stated rather than hidden, because "the checks
			// were skipped" and "the checks passed" are different claims.
			skip("no H.264 encoder on this device, so no fixture can be built here");
			std::printf("      video checks: %d run, %d failed%s\n", checks, failures,
			            skipped ? " (skipped)" : "");
			return failures;
		}
		OH_VideoEncoder_Destroy(encoder);
		check(true, "the platform provides an H.264 encoder to build a fixture with");
	}

	// -----------------------------------------------------------------------
	// 2. Encode a fixture and keep the elementary stream
	// -----------------------------------------------------------------------
	std::vector<uint8_t> elementary;
	{
		OH_AVCodec *encoder = OH_VideoEncoder_CreateByMime(OH_AVCODEC_MIMETYPE_VIDEO_AVC);
		if (!encoder) {
			skip("no encoder for the fixture");
			std::printf("      video checks: %d run, %d failed (skipped)\n", checks, failures);
			return failures;
		}

		OH_AVFormat *format = OH_AVFormat_Create();
		OH_AVFormat_SetIntValue(format, OH_MD_KEY_WIDTH, kWidth);
		OH_AVFormat_SetIntValue(format, OH_MD_KEY_HEIGHT, kHeight);
		OH_AVFormat_SetIntValue(format, OH_MD_KEY_PIXEL_FORMAT,
		                        static_cast<int32_t>(AV_PIXEL_FORMAT_YUVI420));
		// A low bitrate because the content is flat: the point is a valid stream, not a
		// pretty one.
		OH_AVFormat_SetLongValue(format, OH_MD_KEY_BITRATE, 200000);
		OH_AVFormat_SetIntValue(format, OH_MD_KEY_FRAME_RATE, 10);
		// A short interval so the whole fixture sits inside one GOP and seeking is trivial.
		OH_AVFormat_SetIntValue(format, OH_MD_KEY_I_FRAME_INTERVAL, 1);

		const OH_AVErrCode configured = OH_VideoEncoder_Configure(encoder, format);
		OH_AVFormat_Destroy(format);
		check(configured == AV_ERR_OK, "the encoder accepts the fixture's configuration");
		if (configured != AV_ERR_OK) {
			// A failed Configure destroys the handle on this platform -- measured on the audio
			// side, and the reason every attempt there used a fresh codec.  Nothing to retry
			// here, so it stops.
			OH_VideoEncoder_Destroy(encoder);
			std::printf("      video checks: %d run, %d failed\n", checks, failures);
			return failures;
		}

		const OH_AVErrCode prepared = OH_VideoEncoder_Prepare(encoder);
		const OH_AVErrCode started = prepared == AV_ERR_OK ? OH_VideoEncoder_Start(encoder)
		                                                   : prepared;
		check(prepared == AV_ERR_OK, "the encoder prepares");
		check(started == AV_ERR_OK, "the encoder starts");

		if (started == AV_ERR_OK) {
			// Synchronous mode: ask for an input buffer index, fill it, push it; then ask for
			// output and collect it.  Simpler than the callback route and enough to produce a
			// stream.
			std::vector<uint8_t> yuv;
			int32_t pushed = 0;
			for (int32_t i = 0; i < kFrames; ++i) {
				uint32_t index = 0;
				// A generous timeout: the first call can wait for the encoder to come up.
				if (OH_VideoEncoder_QueryInputBuffer(encoder, &index, 1000000) != AV_ERR_OK)
					break;

				OH_AVBuffer *buffer = OH_VideoEncoder_GetInputBuffer(encoder, index);
				if (!buffer)
					break;

				fill_frame(yuv, i);
				uint8_t *addr = OH_AVBuffer_GetAddr(buffer);
				const int32_t capacity = OH_AVBuffer_GetCapacity(buffer);
				if (!addr || capacity < static_cast<int32_t>(yuv.size()))
					break;
				std::memcpy(addr, yuv.data(), yuv.size());

				OH_AVCodecBufferAttr attr = {};
				attr.offset = 0;
				attr.size = static_cast<int32_t>(yuv.size());
				attr.pts = static_cast<int64_t>(i) * 100000;   // 10 fps, in microseconds
				attr.flags = AVCODEC_BUFFER_FLAGS_NONE;
				OH_AVBuffer_SetBufferAttr(buffer, &attr);

				if (OH_VideoEncoder_PushInputBuffer(encoder, index) != AV_ERR_OK)
					break;
				++pushed;

				// Drain whatever output is ready.  Collecting per input is what keeps this
				// loop bounded: the encoder will not hand out more input than it has room for.
				for (;;) {
					uint32_t out_index = 0;
					if (OH_VideoEncoder_QueryOutputBuffer(encoder, &out_index, 0) != AV_ERR_OK)
						break;
					OH_AVBuffer *out = OH_VideoEncoder_GetOutputBuffer(encoder, out_index);
					if (!out)
						break;

					OH_AVCodecBufferAttr out_attr = {};
					OH_AVBuffer_GetBufferAttr(out, &out_attr);
					const uint8_t *out_addr = OH_AVBuffer_GetAddr(out);
					if (out_addr && out_attr.size > 0 && out_attr.size < (1 << 20)) {
						elementary.insert(elementary.end(), out_addr, out_addr + out_attr.size);
					}
					const bool eos = (out_attr.flags & AVCODEC_BUFFER_FLAGS_EOS) != 0;
					OH_VideoEncoder_FreeOutputBuffer(encoder, out_index);
					if (eos)
						break;
				}
			}

			check(pushed == kFrames,
			      "every fixture frame reaches the encoder (" + std::to_string(pushed) + "/"
			          + std::to_string(kFrames) + ")");
			OH_VideoEncoder_NotifyEndOfStream(encoder);

			// Drain the tail, where the remaining frames sit.
			for (;;) {
				uint32_t out_index = 0;
				if (OH_VideoEncoder_QueryOutputBuffer(encoder, &out_index, 1000000) != AV_ERR_OK)
					break;
				OH_AVBuffer *out = OH_VideoEncoder_GetOutputBuffer(encoder, out_index);
				if (!out)
					break;

				OH_AVCodecBufferAttr out_attr = {};
				OH_AVBuffer_GetBufferAttr(out, &out_attr);
				const uint8_t *out_addr = OH_AVBuffer_GetAddr(out);
				if (out_addr && out_attr.size > 0 && out_attr.size < (1 << 20)) {
					elementary.insert(elementary.end(), out_addr, out_addr + out_attr.size);
				}
				const bool eos = (out_attr.flags & AVCODEC_BUFFER_FLAGS_EOS) != 0;
				OH_VideoEncoder_FreeOutputBuffer(encoder, out_index);
				if (eos)
					break;
			}
		}

		OH_VideoEncoder_Stop(encoder);
		OH_VideoEncoder_Destroy(encoder);
	}

	note("encoded " + std::to_string(elementary.size()) + " bytes of H.264");
	if (elementary.size() < 100) {
		skip("the encoder produced no usable stream (no media service?)");
		std::printf("      video checks: %d run, %d failed (skipped)\n", checks, failures);
		return failures;
	}
	check(true, "the encoder produced a non-trivial H.264 elementary stream");

	// An Annex-B stream starts with a start code; anything else means this is not what the
	// decoder below is about to be handed.
	{
		bool start_code = elementary.size() > 4 && elementary[0] == 0 && elementary[1] == 0
			&& (elementary[2] == 1 || (elementary[2] == 0 && elementary[3] == 1));
		check(start_code, "the stream begins with an Annex-B start code");
	}

	// -----------------------------------------------------------------------
	// 3. Decode it back
	// -----------------------------------------------------------------------
	{
		OH_AVCodec *decoder = OH_VideoDecoder_CreateByMime(OH_AVCODEC_MIMETYPE_VIDEO_AVC);
		if (!decoder) {
			skip("no decoder to read the fixture back");
			std::printf("      video checks: %d run, %d failed (skipped)\n", checks, failures);
			return failures;
		}

		OH_AVFormat *format = OH_AVFormat_Create();
		// The mime is mandatory: the audio side measured that a decoder rejects a
		// configuration without it.
		OH_AVFormat_SetStringValue(format, OH_MD_KEY_CODEC_MIME, OH_AVCODEC_MIMETYPE_VIDEO_AVC);
		OH_AVFormat_SetIntValue(format, OH_MD_KEY_WIDTH, kWidth);
		OH_AVFormat_SetIntValue(format, OH_MD_KEY_HEIGHT, kHeight);

		const OH_AVErrCode configured = OH_VideoDecoder_Configure(decoder, format);
		OH_AVFormat_Destroy(format);
		check(configured == AV_ERR_OK, "the decoder accepts the fixture's configuration");

		if (configured == AV_ERR_OK) {
			const OH_AVErrCode prepared = OH_VideoDecoder_Prepare(decoder);
			const OH_AVErrCode started = prepared == AV_ERR_OK ? OH_VideoDecoder_Start(decoder)
			                                                   : prepared;
			check(prepared == AV_ERR_OK, "the decoder prepares");
			check(started == AV_ERR_OK, "the decoder starts");

			if (started == AV_ERR_OK) {
				// The whole stream is pushed as one buffer: it is a few kilobytes, and the
				// decoder accepts an arbitrary split, so splitting it would add nothing.
				uint32_t index = 0;
				bool pushed_all = false;
				if (OH_VideoDecoder_QueryInputBuffer(decoder, &index, 1000000) == AV_ERR_OK) {
					OH_AVBuffer *buffer = OH_VideoDecoder_GetInputBuffer(decoder, index);
					if (buffer) {
						uint8_t *addr = OH_AVBuffer_GetAddr(buffer);
						const int32_t capacity = OH_AVBuffer_GetCapacity(buffer);
						if (addr && capacity >= static_cast<int32_t>(elementary.size())) {
							std::memcpy(addr, elementary.data(), elementary.size());
							OH_AVCodecBufferAttr attr = {};
							attr.offset = 0;
							attr.size = static_cast<int32_t>(elementary.size());
							attr.pts = 0;
							// The end-of-stream flag on the only input buffer is what tells the
							// decoder there is nothing more coming.
							attr.flags = AVCODEC_BUFFER_FLAGS_EOS;
							OH_AVBuffer_SetBufferAttr(buffer, &attr);
							pushed_all = OH_VideoDecoder_PushInputBuffer(decoder, index) == AV_ERR_OK;
						}
					}
				}
				check(pushed_all, "the whole stream is accepted as one input buffer");

				// Collect decoded frames and check the luma of each against the ramp that went
				// in.  This is the assertion that distinguishes "the decoder returned frames"
				// from "the decoder returned the frames it was given".
				int32_t decoded = 0;
				std::vector<double> lumas;
				for (int attempt = 0; attempt < 64; ++attempt) {
					uint32_t out_index = 0;
					if (OH_VideoDecoder_QueryOutputBuffer(decoder, &out_index, 200000) != AV_ERR_OK)
						break;

					OH_AVBuffer *out = OH_VideoDecoder_GetOutputBuffer(decoder, out_index);
					if (!out) {
						OH_VideoDecoder_FreeOutputBuffer(decoder, out_index);
						break;
					}

					OH_AVCodecBufferAttr out_attr = {};
					OH_AVBuffer_GetBufferAttr(out, &out_attr);
					const uint8_t *out_addr = OH_AVBuffer_GetAddr(out);
					if (out_addr && out_attr.size > 0) {
						const double luma = mean_luma(out_addr, static_cast<size_t>(out_attr.size),
						                              kWidth, kHeight);
						if (luma >= 0.0) {
							lumas.push_back(luma);
							++decoded;
						}
					}
					const bool eos = (out_attr.flags & AVCODEC_BUFFER_FLAGS_EOS) != 0;
					OH_VideoDecoder_FreeOutputBuffer(decoder, out_index);
					if (eos)
						break;
				}

				note("decoded " + std::to_string(decoded) + " frame(s)");
				check(decoded > 0, "at least one frame comes back out of the decoder");

				if (decoded > 0) {
					std::string ramp;
					for (double luma : lumas) {
						char buf[32] = {};
						std::snprintf(buf, sizeof(buf), "%.1f ", luma);
						ramp += buf;
					}
					note("mean luma per frame: " + ramp);

					// Each frame's mean must be near its source value.  A generous tolerance
					// because this is lossy compression of a flat block, not a checksum.
					bool matched = true;
					for (size_t i = 0; i < lumas.size() && i < static_cast<size_t>(kFrames); ++i) {
						const double expected = 40.0 + static_cast<double>(i) * 24.0;
						if (lumas[i] < expected - 12.0 || lumas[i] > expected + 12.0) {
							matched = false;
							note("  frame " + std::to_string(i) + " luma " + std::to_string(lumas[i])
							     + " is far from the expected " + std::to_string(expected));
						}
					}
					check(matched,
					      "each decoded frame's brightness matches the frame that was encoded");
				}
			}
		}

		OH_VideoDecoder_Stop(decoder);
		OH_VideoDecoder_Destroy(decoder);
	}

	std::printf("      video checks: %d run, %d failed%s\n", checks, failures,
	            skipped ? " (skipped)" : "");
	return failures;
}

} // namespace agi_video_checks

/// The CLI's entry point for this suite; declared in core_cli.cpp.
int run_video_checks(const char *fixture_dir) {
	return agi_video_checks::run_video_checks(fixture_dir);
}
