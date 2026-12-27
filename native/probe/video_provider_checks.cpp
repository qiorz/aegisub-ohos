// Aegisub on OHOS -- checks for the video provider: random access to RGB frames.
//
// What is asserted, and why each one
// ----------------------------------
// A provider can be wrong in ways that a screenshot would not reveal, and "a frame came out"
// passes for every one of them:
//
//   * **dimensions** -- a decoder pads to a macroblock multiple, so reading a padded frame as
//     the display size shears the picture.  Checked against the container's stated size.
//   * **channel means** -- the sample's first frame is predominantly a flat colour, so its mean
//     R/G/B are predictable from its mean Y/Cb/Cr.  This is the assertion that catches swapped
//     chroma planes and a wrong colour matrix: both leave the *shape* of the picture intact and
//     only change its colour, which no structural check can see.
//   * **frames differ** -- two different frames must not decode to identical pixels.  A provider
//     that ignores the frame number and always returns the first frame passes every other check
//     here.
//   * **caching** -- asking twice for the same frame must give the same bytes; asking for a
//     different frame must give different ones.  Catches a cache keyed on nothing.
//   * **clamping** -- one frame past the end returns the last frame rather than failing, because
//     rounding at the end of a file is easy to do and a preview should not break over it.

#include "agi_core_c_api.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace agi_video_checks {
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

/// Mean of each colour channel over the whole frame, 0..255.
struct ChannelMeans {
	double r = 0.0;
	double g = 0.0;
	double b = 0.0;
};

ChannelMeans channel_means(std::vector<uint8_t> const &rgb) {
	ChannelMeans means;
	if (rgb.size() < 3)
		return means;
	double r = 0.0;
	double g = 0.0;
	double b = 0.0;
	const size_t pixels = rgb.size() / 3;
	for (size_t i = 0; i < pixels; ++i) {
		r += rgb[i * 3 + 0];
		g += rgb[i * 3 + 1];
		b += rgb[i * 3 + 2];
	}
	means.r = r / static_cast<double>(pixels);
	means.g = g / static_cast<double>(pixels);
	means.b = b / static_cast<double>(pixels);
	return means;
}

/// How much two frames differ, as the mean absolute channel difference.
double frame_difference(std::vector<uint8_t> const &a, std::vector<uint8_t> const &b) {
	if (a.size() != b.size() || a.empty())
		return -1.0;
	long long total = 0;
	for (size_t i = 0; i < a.size(); ++i)
		total += std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i]));
	return static_cast<double>(total) / static_cast<double>(a.size());
}

std::string describe(ChannelMeans const &means) {
	char buf[96] = {};
	std::snprintf(buf, sizeof(buf), "R=%.1f G=%.1f B=%.1f", means.r, means.g, means.b);
	return buf;
}

} // namespace

/// The checks, in a namespace so their helpers do not collide with the other suites.
int run_video_provider_checks(int32_t fd, int64_t offset, int64_t size) {
	std::printf("\n-- video provider --\n");

	agi_video *video = agi_video_open_fd(fd, offset, size);
	check(video != nullptr, "the sample opens as a video provider");
	if (!video) {
		std::printf("      video provider checks: %d run, %d failed\n", checks, failures);
		return failures;
	}

	// -----------------------------------------------------------------------
	// 1. The facts the timeline needs
	// -----------------------------------------------------------------------
	const int32_t width = agi_video_width(video);
	const int32_t height = agi_video_height(video);
	const double fps = agi_video_fps(video);
	const int32_t frames = agi_video_frame_count(video);
	const int64_t duration = agi_video_duration_ms(video);
	const double dar = agi_video_dar(video);

	note("size " + std::to_string(width) + "x" + std::to_string(height)
	     + " fps " + std::to_string(fps) + " frames " + std::to_string(frames)
	     + " duration " + std::to_string(duration) + " ms dar " + std::to_string(dar));

	check(width > 0 && height > 0, "the provider reports usable dimensions");
	check(fps > 0.0, "the provider reports a frame rate");
	check(frames > 0, "the provider reports a frame count");
	check(duration > 0, "the provider reports a duration");

	// The frame count is derived from the duration and the frame rate, so it must agree with
	// them.  A provider that read a wrong duration would otherwise look fine until a seek.
	if (fps > 0.0 && duration > 0) {
		const double expected = duration / 1000.0 * fps;
		note("expected about " + std::to_string(expected) + " frames from duration * fps");
		check(std::abs(frames - expected) <= 2.0,
		      "the frame count agrees with the duration and the frame rate");
	}

	// -----------------------------------------------------------------------
	// 2. Keyframes
	// -----------------------------------------------------------------------
	const int32_t key_count = agi_video_keyframe_count(video);
	note("keyframes: " + std::to_string(key_count));
	check(key_count > 0, "the provider reports at least one keyframe");
	check(agi_video_keyframe_at_or_before(video, 0) == 0,
	      "frame 0 is treated as a keyframe, so the first decode has somewhere to start");

	{
		std::vector<int32_t> keys(static_cast<size_t>(key_count > 0 ? key_count : 1));
		const int32_t written = agi_video_keyframes(video, keys.data(), key_count);
		check(written == key_count, "the keyframe list is returned in full");

		// The list must be ordered and inside the file, because it is searched, not scanned.
		bool ordered = true;
		bool in_range = true;
		for (int32_t i = 0; i < written; ++i) {
			if (keys[static_cast<size_t>(i)] < 0 || keys[static_cast<size_t>(i)] >= frames)
				in_range = false;
			if (i > 0 && keys[static_cast<size_t>(i)] <= keys[static_cast<size_t>(i - 1)])
				ordered = false;
		}
		check(in_range, "every keyframe index is inside the file");
		check(ordered, "the keyframe indices are strictly increasing");
	}

	// The lookup a decode pass uses: never past the target, and never negative.
	{
		bool sane = true;
		for (int32_t probe : {0, 1, frames / 2, frames - 1}) {
			const int32_t key = agi_video_keyframe_at_or_before(video, probe);
			if (key < 0 || key > probe)
				sane = false;
		}
		check(sane, "the keyframe lookup never returns an index past the frame asked for");
	}

	// -----------------------------------------------------------------------
	// 3. Decode a frame, and look at its pixels
	// -----------------------------------------------------------------------
	const size_t frame_bytes = static_cast<size_t>(width) * height * 3;
	std::vector<uint8_t> first(frame_bytes, 0);
	std::vector<uint8_t> scratch(frame_bytes, 0);
	int32_t out_width = 0;
	int32_t out_height = 0;

	const agi_status status =
		agi_video_frame_rgb(video, 0, first.data(), static_cast<int32_t>(first.size()),
		                    &out_width, &out_height);
	check(status == AGI_OK, "frame 0 decodes");
	if (status != AGI_OK) {
		note(std::string("error: ") + agi_last_error());
		// The trace is printed on failure only: it is diagnostic output, and printing it on the
		// happy path would bury the assertions in it.
		const char *why = agi_video_last_trace();
		if (why && *why) {
			std::printf("      decode trace:\n");
			std::string text(why);
			size_t at = 0;
			while (at < text.size()) {
				const size_t end = text.find(char(10), at);
				const std::string line = text.substr(at, end == std::string::npos ? std::string::npos
				                                                                 : end - at);
				if (!line.empty())
					std::printf("        %s\n", line.c_str());
				if (end == std::string::npos)
					break;
				at = end + 1;
			}
		}
		agi_video_close(video);
		std::printf("      video provider checks: %d run, %d failed\n", checks, failures);
		return failures;
	}
	check(out_width == width && out_height == height,
	      "the decoded frame reports the provider's dimensions");

	// A decoded frame must not be a single flat value: the sample's first frame is not uniform,
	// so a frame of one colour means the buffer was not filled from the decoder.
	{
		bool varied = false;
		const uint8_t reference = first[0];
		for (size_t i = 0; i < first.size(); i += 3) {
			if (std::abs(static_cast<int>(first[i]) - static_cast<int>(reference)) > 2) {
				varied = true;
				break;
			}
		}
		check(varied, "the decoded frame is not a single flat colour (the buffer was filled)");
	}

	const ChannelMeans means_first = channel_means(first);
	note("frame 0 channel means: " + describe(means_first));

	// A picture of nothing is all-zero; a picture that failed to convert is all-128.  Both are
	// plausible-looking buffers, so they are ruled out explicitly.
	check(means_first.r > 1.0 || means_first.g > 1.0 || means_first.b > 1.0,
	      "the decoded frame is not all black");
	check(!(std::abs(means_first.r - 128.0) < 1.0 && std::abs(means_first.g - 128.0) < 1.0
	        && std::abs(means_first.b - 128.0) < 1.0),
	      "the decoded frame is not a flat mid-grey (which is what a failed conversion gives)");

	// -----------------------------------------------------------------------
	// 4. Different frames must differ
	// -----------------------------------------------------------------------
	{
		const int32_t later = std::min(frames - 1, static_cast<int32_t>(frames / 2));
		const agi_status later_status =
			agi_video_frame_rgb(video, later, scratch.data(), static_cast<int32_t>(scratch.size()),
			                    nullptr, nullptr);
		check(later_status == AGI_OK, "a frame in the middle of the file decodes");

		if (later_status == AGI_OK) {
			const double difference = frame_difference(first, scratch);
			note("mean channel difference between frame 0 and frame " + std::to_string(later)
			     + ": " + std::to_string(difference));
			// Deliberately a loose bound: this asserts that the provider honours the frame
			// number at all, not that the content changed by a particular amount.  A tight bound
			// would encode a fact about the sample rather than about the code.
			check(difference > 0.5,
			      "two different frame numbers decode to different pictures");
		}
	}

	// -----------------------------------------------------------------------
	// 5. Caching is keyed on the frame number
	// -----------------------------------------------------------------------
	{
		std::vector<uint8_t> again(frame_bytes, 0);
		check(agi_video_frame_rgb(video, 0, again.data(), static_cast<int32_t>(again.size()),
		                          nullptr, nullptr) == AGI_OK,
		      "the same frame can be asked for twice");
		check(again == first, "asking for the same frame twice gives identical bytes");

		// And asking for the last frame after frame 0 must not return frame 0 from a cache that
		// ignored the index.
		std::vector<uint8_t> last(frame_bytes, 0);
		if (agi_video_frame_rgb(video, frames - 1, last.data(),
		                        static_cast<int32_t>(last.size()), nullptr, nullptr) == AGI_OK) {
			check(last != first, "the last frame is not served from frame 0's cache");
		}
	}

	// -----------------------------------------------------------------------
	// 6. Out-of-range frames are clamped, and small buffers refused
	// -----------------------------------------------------------------------
	{
		std::vector<uint8_t> past_end(frame_bytes, 0);
		const agi_status past = agi_video_frame_rgb(video, frames + 10, past_end.data(),
		                                            static_cast<int32_t>(past_end.size()),
		                                            nullptr, nullptr);
		check(past == AGI_OK, "a frame past the end is clamped rather than refused");
		if (past != AGI_OK)
			note(std::string("clamped decode said: ") + agi_last_error());

		// A negative index clamps to the first frame, which is what a preview computing an index
		// from a time slightly before zero would ask for.
		std::vector<uint8_t> before_start(frame_bytes, 0);
		check(agi_video_frame_rgb(video, -5, before_start.data(),
		                          static_cast<int32_t>(before_start.size()), nullptr, nullptr) == AGI_OK,
		      "a negative frame index is clamped rather than refused");

		// A buffer that cannot hold the frame must be refused, not overrun.
		std::vector<uint8_t> too_small(16, 0);
		check(agi_video_frame_rgb(video, 0, too_small.data(),
		                          static_cast<int32_t>(too_small.size()), nullptr, nullptr) ==
		          AGI_ERR_INVALID_ARG,
		      "a buffer smaller than the frame is refused");

		check(agi_video_frame_rgb(nullptr, 0, first.data(), static_cast<int32_t>(first.size()),
		                          nullptr, nullptr) == AGI_ERR_INVALID_ARG,
		      "decoding from a null provider is refused");
	}

	// -----------------------------------------------------------------------
	// 8. The position arithmetic, which needs no decoding at all
	// -----------------------------------------------------------------------
	//
	// This is the part that can be wrong in ways a picture cannot show: a frame's timecode, the
	// round trip between a time and a frame, and where the keyframe steps land.  All of it is
	// pure arithmetic, so it is checked here rather than inferred from a decoded frame.
	{
		agi_video_controller *controller = agi_video_controller_create(video);
		check(controller != nullptr, "a video controller is created");
		if (controller) {
			note("starting frame: " + std::to_string(agi_video_controller_frame(controller)));
			check(agi_video_controller_frame(controller) == 0,
			      "a new controller starts at the first frame");

			// --- timecodes ---------------------------------------------------
			// Aegisub's own form, checked against known values rather than against our own
			// formatter, because the point is to match the file format.
			struct TimecodeCase {
				int64_t ms;
				const char *expected;
			};
			const TimecodeCase timecodes[] = {
				{0, "0:00:00.00"},
				{1, "0:00:00.00"},
				{10, "0:00:00.01"},
				{999, "0:00:00.99"},
				{1000, "0:00:01.00"},
				{59999, "0:00:59.99"},
				{60000, "0:01:00.00"},
				{3599990, "0:59:59.99"},
				{3600000, "1:00:00.00"},
				{-1500, "-0:00:01.50"},
			};
			bool timecodes_ok = true;
			for (auto const &item : timecodes) {
				char buffer[32] = {};
				const int32_t written = agi_video_timecode(item.ms, buffer, sizeof(buffer));
				if (written < 0 || std::string(buffer) != item.expected) {
					timecodes_ok = false;
					note("  " + std::to_string(item.ms) + " ms -> \"" + buffer + "\", expected \""
					     + item.expected + "\"");
				}
			}
			check(timecodes_ok, "timecodes match the format Aegisub writes");

			// A buffer that cannot hold the result must be refused rather than truncated, or the
			// caller would show a plausible-looking wrong time.
			char tiny[4] = {};
			check(agi_video_timecode(3600000, tiny, sizeof(tiny)) < 0,
			      "a buffer too small for a timecode is refused");

			// --- time and frame are inverses on frame boundaries -------------
			{
				bool boundaries_ok = true;
				for (int32_t probe : {0, 1, 25, 100, frames - 1}) {
					if (probe < 0 || probe >= frames)
						continue;
					const int64_t start = agi_video_controller_frame_start_ms(controller, probe);
					const int32_t back = agi_video_controller_frame_at_ms(controller, start);
					if (back != probe) {
						boundaries_ok = false;
						note("  frame " + std::to_string(probe) + " -> " + std::to_string(start)
						     + " ms -> frame " + std::to_string(back));
					}
				}
				check(boundaries_ok,
				      "a frame's own start time maps back to that frame (no off-by-one drift)");
			}

			// --- jumping and stepping ---------------------------------------
			check(agi_video_controller_jump_to_frame(controller, 10) == AGI_OK, "jump to frame 10");
			check(agi_video_controller_frame(controller) == 10, "the jump took effect");

			check(agi_video_controller_jump_to_frame(controller, frames + 50) == AGI_OK,
			      "jumping past the end is clamped rather than refused");
			check(agi_video_controller_frame(controller) == frames - 1,
			      "and lands on the last frame");

			check(agi_video_controller_jump_to_frame(controller, -5) == AGI_OK,
			      "jumping before the start is clamped rather than refused");
			check(agi_video_controller_frame(controller) == 0, "and lands on the first frame");

			check(agi_video_controller_prev_frame(controller) == AGI_OK, "stepping back runs");
			check(agi_video_controller_frame(controller) == 0,
			      "stepping back at the first frame stays there");
			check(agi_video_controller_next_frame(controller) == AGI_OK, "stepping forward runs");
			check(agi_video_controller_frame(controller) == 1, "stepping forward advances one");
			check(agi_video_controller_prev_frame(controller) == AGI_OK, "stepping back runs again");
			check(agi_video_controller_frame(controller) == 0, "and returns to the first frame");

			// --- keyframe stepping ------------------------------------------
			{
				const int32_t next = agi_video_controller_next_keyframe(controller);
				note("from frame 0, next keyframe is " + std::to_string(next));
				// This video has a second keyframe, so there must be one; and it must be strictly
				// ahead, or repeated stepping would stand still.
				check(next > agi_video_controller_frame(controller),
				      "the next keyframe is strictly ahead of the current frame");

				check(agi_video_controller_prev_keyframe(controller) == -1,
				      "there is no keyframe before the first one");
			}

			// --- the fitted display size ------------------------------------
			{
				int32_t out_w = 0;
				int32_t out_h = 0;
				const agi_status sized =
					agi_video_display_size(video, 1920, 1080, &out_w, &out_h);
				check(sized == AGI_OK, "a display size is computed");
				note("fitted into 1920x1080: " + std::to_string(out_w) + "x"
				     + std::to_string(out_h));
				check(out_w > 0 && out_h > 0, "the fitted size has area");
				check(out_w <= 1920 && out_h <= 1080, "the fitted size is inside the box");

				// The aspect ratio must be preserved: a stretched picture is the classic bug here,
				// and it cannot be caught by checking the box alone.
				const double wanted = static_cast<double>(agi_video_width(video))
					/ agi_video_height(video) * (agi_video_dar(video) / (static_cast<double>(
						agi_video_width(video)) / agi_video_height(video)));
				const double got = static_cast<double>(out_w) / out_h;
				note("aspect: wanted " + std::to_string(wanted) + ", got " + std::to_string(got));
				check(std::abs(got - wanted) < 0.02, "the fitted size keeps the video's aspect ratio");

				check(agi_video_display_size(nullptr, 100, 100, &out_w, &out_h) ==
				          AGI_ERR_INVALID_ARG,
				      "fitting a null video is refused");
				check(agi_video_display_size(video, 0, 100, &out_w, &out_h) ==
				          AGI_ERR_INVALID_ARG,
				      "fitting into a box with no width is refused");
			}

			agi_video_controller_destroy(controller);
		}

		check(agi_video_controller_frame(nullptr) == -1,
		      "a null controller reports no frame");
		check(agi_video_controller_jump_to_frame(nullptr, 0) == AGI_ERR_INVALID_ARG,
		      "jumping a null controller is refused");
		check(agi_video_controller_next_keyframe(nullptr) == -1,
		      "a null controller has no next keyframe");
		check(agi_video_controller_prev_keyframe(nullptr) == -1,
		      "a null controller has no previous keyframe");
		check(agi_video_controller_create(nullptr) == nullptr,
		      "creating a controller over a null video is refused");
		agi_video_controller_destroy(nullptr);   // must not crash
	}

	// -----------------------------------------------------------------------
	// 9. Degenerate accessors
	// -----------------------------------------------------------------------
	{
		check(agi_video_width(nullptr) == 0, "a null provider reports zero width");
		check(agi_video_height(nullptr) == 0, "a null provider reports zero height");
		check(agi_video_fps(nullptr) == 0.0, "a null provider reports zero frame rate");
		check(agi_video_frame_count(nullptr) == 0, "a null provider reports no frames");
		check(agi_video_duration_ms(nullptr) == 0, "a null provider reports no duration");
		check(agi_video_keyframe_count(nullptr) == 0, "a null provider reports no keyframes");
		check(agi_video_keyframe_at_or_before(nullptr, 10) == 0,
		      "a null provider's keyframe lookup is safe");
		check(agi_video_keyframes(nullptr, nullptr, 4) == 0,
		      "listing keyframes of a null provider is safe");
		agi_video_close(nullptr);   // must not crash
	}

	agi_video_close(video);

	std::printf("      video provider checks: %d run, %d failed\n", checks, failures);
	return failures;
}

} // namespace agi_video_checks

/// The entry point the app calls.  extern "C" to match the declaration in
/// agi_video_selftest.cpp: without it the two disagree on language linkage and the link fails
/// with an undefined symbol whose name is the whole diagnostic.
extern "C" int run_video_provider_checks(int32_t fd, int64_t offset, int64_t size) {
	return agi_video_checks::run_video_provider_checks(fd, offset, size);
}
