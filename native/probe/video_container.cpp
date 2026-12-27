// Aegisub on OHOS -- opens a video through the platform demuxer and reports what is in it.
//
// Why this is a step of its own
// -----------------------------
// A `VideoProvider` has to answer questions the container, not the codec, owns: which track is
// the video, how many frames it holds, what the frame rate is, how long it runs, and which
// frames are keyframes.  Those all come from the demuxer, and getting them wrong produces a
// provider that decodes fine and still seeks to the wrong place.
//
// So the container is interrogated first, and its answers are reported verbatim -- the same
// order that worked for the audio side, where the format probe came before the decoder.

#include "agi_core_c_api.h"

#include <multimedia/player_framework/native_avcodec_base.h>
#include <multimedia/player_framework/native_avformat.h>
#include <multimedia/player_framework/native_avsource.h>
#include <multimedia/player_framework/native_avdemuxer.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

int failures = 0;
int checks = 0;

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

/// Read an int32 out of a format, or `fallback` when the key is absent.
int32_t format_int(OH_AVFormat *format, const char *key, int32_t fallback) {
	int32_t value = fallback;
	if (OH_AVFormat_GetIntValue(format, key, &value))
		return value;
	return fallback;
}

int64_t format_long(OH_AVFormat *format, const char *key, int64_t fallback) {
	int64_t value = fallback;
	if (OH_AVFormat_GetLongValue(format, key, &value))
		return value;
	return fallback;
}

/// Read a string out of a format, into a std::string.
std::string format_string(OH_AVFormat *format, const char *key) {
	const char *value = nullptr;
	if (OH_AVFormat_GetStringValue(format, key, &value) && value)
		return value;
	return {};
}

} // namespace

namespace agi_video_checks {

/// Interrogate a video the caller has opened.
///
/// Reports the container's own answers.  Nothing is asserted about values that depend on the
/// particular file -- an assertion on "the frame rate is 30" would be a fact about the sample,
/// not about the port -- but the structural questions are asserted: a video track is found,
/// the demuxer is created, and a sample can be read from it.
int probe_video_fd(int32_t fd, int64_t offset, int64_t size) {
	std::printf("\n-- video container --\n");

	OH_AVSource *source = OH_AVSource_CreateWithFD(fd, offset, size);
	check(source != nullptr, "the demuxer opens the file as a media source");
	if (!source) {
		std::printf("      video container checks: %d run, %d failed\n", checks, failures);
		return failures;
	}

	OH_AVFormat *source_format = OH_AVSource_GetSourceFormat(source);
	const int32_t track_count = format_int(source_format, OH_MD_KEY_TRACK_COUNT, 0);
	note("tracks: " + std::to_string(track_count));
	check(track_count > 0, "the source reports at least one track");

	// The duration lives on the *source*, not on the track: asking a track for it returns 0 on
	// this platform, which is what the first version of this probe asserted against and failed.
	// A provider needs it to turn a frame number into a timecode, so it is read from where it
	// actually is.
	const int64_t source_duration = format_long(source_format, OH_MD_KEY_DURATION, 0);
	note("source duration: " + std::to_string(source_duration / 1000) + " ms");
	check(source_duration > 0, "the source reports a duration");
	if (source_format)
		OH_AVFormat_Destroy(source_format);

	int32_t video_track = -1;
	std::string video_codec;
	for (int32_t i = 0; i < track_count; ++i) {
		OH_AVFormat *track = OH_AVSource_GetTrackFormat(source, static_cast<uint32_t>(i));
		if (!track)
			continue;

		const std::string mime = format_string(track, OH_MD_KEY_TRACK_TYPE);
		const std::string codec = format_string(track, OH_MD_KEY_CODEC_MIME);
		const int32_t width = format_int(track, OH_MD_KEY_WIDTH, 0);
		const int32_t height = format_int(track, OH_MD_KEY_HEIGHT, 0);
		const double frame_rate = [&] {
			double value = 0.0;
			OH_AVFormat_GetDoubleValue(track, OH_MD_KEY_FRAME_RATE, &value);
			return value;
		}();

		// Everything the container will say is printed, including the keys whose values have no
		// symbolic constants: the point of this probe is to learn what this platform reports,
		// and a value that is only printed is still usable as evidence.
		//
		// Measured on this device: `type` comes back as an empty string, so it cannot be used to
		// discriminate -- which is why the codec mime is what the video track is recognised by.
		note("  track " + std::to_string(i) + ": type=\"" + mime + "\" codec=\""
		     + (codec.empty() ? "?" : codec) + "\" " + std::to_string(width) + "x"
		     + std::to_string(height) + " fps=" + std::to_string(frame_rate));

		// A video track is recognised by carrying a video codec mime and having dimensions.  The
		// prefix test rather than an exact match so a codec this build has no constant for still
		// counts as video, which matters because the constants list is shorter than the platform's
		// codec set.
		const bool looks_like_video =
			width > 0 && height > 0 && codec.rfind("video/", 0) == 0;

		if (video_track < 0 && looks_like_video) {
			video_track = i;
			video_codec = codec;
			check(width > 0 && height > 0, "the video track reports non-zero dimensions");
			// The frame rate is what a provider converts a frame number into a time with, so its
			// absence is worth knowing before the provider is written.
			check(frame_rate > 0.0, "the video track reports a frame rate");
		}
		OH_AVFormat_Destroy(track);
	}

	check(video_track >= 0, "a video track was found");
	if (video_track < 0) {
		OH_AVSource_Destroy(source);
		std::printf("      video container checks: %d run, %d failed\n", checks, failures);
		return failures;
	}

	// The demuxer is created and a sample read from it: finding a track is not the same as
	// being able to pull data out of it, and it is the data that the provider needs.
	OH_AVDemuxer *demuxer = OH_AVDemuxer_CreateWithSource(source);
	check(demuxer != nullptr, "a demuxer is created for the source");
	if (demuxer) {
		const bool selected =
			OH_AVDemuxer_SelectTrackByID(demuxer, static_cast<uint32_t>(video_track)) == AV_ERR_OK;
		check(selected, "the video track is selected");

		if (selected) {
			OH_AVBuffer *buffer = OH_AVBuffer_Create(1024 * 1024);
			check(buffer != nullptr, "a sample buffer is allocated");
			if (buffer) {
				const OH_AVErrCode read =
					OH_AVDemuxer_ReadSampleBuffer(demuxer, static_cast<uint32_t>(video_track),
					                              buffer);
				check(read == AV_ERR_OK, "a sample is read from the video track");
				if (read == AV_ERR_OK) {
					OH_AVCodecBufferAttr attr = {};
					OH_AVBuffer_GetBufferAttr(buffer, &attr);
					note("first sample: " + std::to_string(attr.size) + " bytes, pts "
					     + std::to_string(attr.pts / 1000) + " ms, flags "
					     + std::to_string(attr.flags));
					check(attr.size > 0, "the first sample carries data");
				}
				OH_AVBuffer_Destroy(buffer);
			}
		}
		OH_AVDemuxer_Destroy(demuxer);
	}

	OH_AVSource_Destroy(source);

	std::printf("      video container checks: %d run, %d failed\n", checks, failures);
	return failures;
}

} // namespace agi_video_checks

/// The entry point the app calls; declared where it is used.
int probe_video_container_fd(int32_t fd, int64_t offset, int64_t size) {
	return agi_video_checks::probe_video_fd(fd, offset, size);
}
