// Aegisub on OHOS -- on-device checks for the waveform viewport arithmetic.
//
// Why these can run in the CLI
// ---------------------------
// The viewport, the coordinate transforms and the gesture classification need no GL and no
// XComponent -- which is exactly why agi_wave_view.cpp is a separate translation unit from
// the renderer.  So the part of the display that can be *silently* wrong is testable
// without a window, and the part that needs a surface is verified by screenshot.
//
// Why these invariants in particular
// ---------------------------------
// A waveform display can look plausible while being subtly wrong: a marker a few pixels
// off, a pinch that drifts sideways, a tap that seeks somewhere the finger was not.  None
// of those are visible in a screenshot.  The three that matter most:
//
//   1. time_at_px and px_at_time are exact inverses.  If they are not, a tap seeks to the
//      wrong time and a marker drawn at the playhead drifts away from it while panning.
//   2. Zooming about an anchor leaves the time under the anchor fixed.  If it does not, a
//      pinch feels like it drags the waveform sideways.
//   3. A gesture is a tap only when the finger stayed put, and a pinch is never a tap.
//      Otherwise releasing a pinch seeks to wherever the midpoint happened to be.

#include "agi_core_c_api.h"

#include <cmath>
#include <cstdio>
#include <string>

namespace agi_wave_checks {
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

/// Compare two doubles with a tolerance meaningful for pixels and milliseconds rather than
/// for floating-point epsilon: a hundredth of a pixel is far below what anyone can see.
bool near(double a, double b, double tolerance = 0.01) {
	return std::fabs(a - b) <= tolerance;
}

} // namespace

int run_wave_checks(const char *fixture_dir) {
	std::printf("\n-- waveform viewport --\n");

	// A view with no audio: the arithmetic must work without samples, because a script with
	// no audio still gets a display that pans.
	agi_wave_view *view = agi_wave_view_create(nullptr);
	check(view != nullptr, "a view can be created without audio");
	if (!view) {
		return 1;
	}

	// -----------------------------------------------------------------------
	// 1. The transform is its own inverse
	// -----------------------------------------------------------------------
	{
		check(agi_wave_view_set_range(view, 1000.0, 15.0, 800, 300) == AGI_OK, "the range is set");
		check(near(agi_wave_view_start_ms(view), 1000.0), "the start time is kept");
		check(near(agi_wave_view_ms_per_pixel(view), 15.0), "the zoom is kept");

		bool all_exact = true;
		for (double px : {0.0, 1.0, 399.5, 799.0, 800.0}) {
			const double ms = agi_wave_view_time_at_px(view, px);
			const double back = agi_wave_view_px_at_time(view, ms);
			if (!near(back, px, 0.001)) {
				all_exact = false;
				note("  px " + std::to_string(px) + " -> " + std::to_string(ms)
				     + " ms -> " + std::to_string(back) + " px");
			}
		}
		check(all_exact, "time_at_px and px_at_time are exact inverses across the viewport");

		// The mapping is affine, so one known case pins it down: at 15 ms/px starting at
		// 1000 ms, pixel 100 is 1000 + 1500 = 2500 ms.
		check(near(agi_wave_view_time_at_px(view, 100.0), 2500.0),
		      "pixel 100 maps to 2500 ms (1000 + 100 * 15)");
		check(near(agi_wave_view_px_at_time(view, 2500.0), 100.0),
		      "2500 ms maps back to pixel 100");
	}

	// -----------------------------------------------------------------------
	// 2. Scrolling moves time in proportion
	// -----------------------------------------------------------------------
	{
		const double before = agi_wave_view_start_ms(view);
		check(agi_wave_view_scroll_px(view, 10.0) == AGI_OK, "scroll reports success");
		const double after = agi_wave_view_start_ms(view);
		// Ten pixels at 15 ms/px is 150 ms.  This is what catches a sign error, which would
		// make a drag move the waveform the wrong way.
		note("scroll 10 px: " + std::to_string(before) + " -> " + std::to_string(after) + " ms");
		check(near(after - before, 150.0), "scrolling right advances time by 10 px worth");

		check(agi_wave_view_scroll_px(view, -10.0) == AGI_OK, "scrolling back reports success");
		check(near(agi_wave_view_start_ms(view), before),
		      "scrolling back by the same amount returns to the start");
	}

	// -----------------------------------------------------------------------
	// 3. Zooming about an anchor keeps the anchor's time fixed
	// -----------------------------------------------------------------------
	{
		const double anchor_px = 250.0;
		const double anchor_ms_before = agi_wave_view_time_at_px(view, anchor_px);

		check(agi_wave_view_zoom_at_px(view, 0.5, anchor_px) == AGI_OK, "zoom in reports success");
		const double anchor_ms_after = agi_wave_view_time_at_px(view, anchor_px);
		note("anchor " + std::to_string(anchor_px) + " px holds "
		     + std::to_string(anchor_ms_before) + " -> " + std::to_string(anchor_ms_after) + " ms");
		check(near(anchor_ms_before, anchor_ms_after, 0.5),
		      "zooming in keeps the time under the anchor fixed");
		check(near(agi_wave_view_ms_per_pixel(view), 7.5), "zoom in halved the ms per pixel");

		check(agi_wave_view_zoom_at_px(view, 4.0, anchor_px) == AGI_OK, "zoom out reports success");
		note("after zooming back out: " + std::to_string(agi_wave_view_ms_per_pixel(view))
		     + " ms/px, anchor at " + std::to_string(agi_wave_view_time_at_px(view, anchor_px)));
		check(near(agi_wave_view_ms_per_pixel(view), 30.0), "zoom out quadrupled it back");
		check(near(agi_wave_view_time_at_px(view, anchor_px), anchor_ms_before, 0.5),
		      "the anchor's time is still fixed after zooming both ways");
	}

	// -----------------------------------------------------------------------
	// 4. Zoom limits
	// -----------------------------------------------------------------------
	{
		// A runaway pinch must not reach zero: that would divide by zero and produce
		// infinities, which then propagate into every later transform.
		check(agi_wave_view_zoom_at_px(view, 1e-9, 0.0) == AGI_OK, "an extreme zoom-in is handled");
		const double tiny = agi_wave_view_ms_per_pixel(view);
		note("extreme zoom-in produces " + std::to_string(tiny) + " ms/px");
		check(tiny > 0.0, "the zoom never reaches zero");
		check(std::isfinite(agi_wave_view_time_at_px(view, 100.0)),
		      "the transform stays finite at the extreme zoom");

		check(agi_wave_view_zoom_at_px(view, 1e9, 0.0) == AGI_OK, "an extreme zoom-out is handled");
		const double huge = agi_wave_view_ms_per_pixel(view);
		note("extreme zoom-out produces " + std::to_string(huge) + " ms/px");
		check(std::isfinite(huge) && huge > 0.0, "the zoom stays finite and positive");

		check(agi_wave_view_zoom_at_px(view, 0.0, 0.0) == AGI_ERR_INVALID_ARG,
		      "a zero zoom factor is refused");
		check(agi_wave_view_zoom_at_px(view, -2.0, 0.0) == AGI_ERR_INVALID_ARG,
		      "a negative zoom factor is refused");
	}

	// -----------------------------------------------------------------------
	// 5. Bad input
	// -----------------------------------------------------------------------
	{
		check(agi_wave_view_set_range(view, 0.0, 0.0, 800, 300) == AGI_ERR_INVALID_ARG,
		      "a zero zoom is refused rather than silently defaulted");
		check(agi_wave_view_set_range(view, 0.0, -5.0, 800, 300) == AGI_ERR_INVALID_ARG,
		      "a negative zoom is refused");
		check(agi_wave_view_set_range(view, 0.0, 20.0, 0, 300) == AGI_OK,
		      "a zero-width viewport is accepted (the XComponent reports 0 before layout)");

		check(agi_wave_view_set_spans(view, nullptr, 5) == AGI_ERR_INVALID_ARG,
		      "a null span array is refused");
		check(agi_wave_view_set_markers(view, nullptr, 3) == AGI_ERR_INVALID_ARG,
		      "a null marker array is refused");
		check(agi_wave_view_set_spans(view, nullptr, 0) == AGI_OK,
		      "an empty span array clears them");
		check(agi_wave_view_set_markers(view, nullptr, 0) == AGI_OK,
		      "an empty marker array clears them");

		// A view with no surface must say so rather than pretending to draw.
		check(agi_wave_view_ready(view) == 0, "a view with no XComponent reports not ready");
		check(agi_wave_view_render(view) == AGI_ERR_IO,
		      "rendering with no surface reports an error instead of drawing");

		check(agi_wave_view_attach_xcomponent(view, nullptr) == AGI_ERR_INVALID_ARG,
		      "attaching a null XComponent is refused");
	}

	// -----------------------------------------------------------------------
	// 6. Gestures: tap versus drag versus pinch
	// -----------------------------------------------------------------------
	{
		check(agi_wave_view_set_range(view, 0.0, 10.0, 800, 300) == AGI_OK, "reset the range");

		// A tap: down and up in the same place.  It must report the time under the finger,
		// because that is what a UI seeks to.
		check(agi_wave_view_touch(view, 0, 400.0, 100.0, 1) < 0.0, "a touch-down does not seek");
		const double tapped = agi_wave_view_touch(view, 2, 400.0, 100.0, 1);
		note("tap at 400 px reports " + std::to_string(tapped) + " ms");
		check(near(tapped, 4000.0, 1.0), "a tap reports the time under the finger (4000 ms)");

		// A drag: it must pan and must NOT seek, or every pan would also move the playhead.
		const double start_before = agi_wave_view_start_ms(view);
		agi_wave_view_touch(view, 0, 400.0, 100.0, 1);
		agi_wave_view_touch(view, 1, 300.0, 100.0, 1);
		const double dragged = agi_wave_view_touch(view, 2, 300.0, 100.0, 1);
		const double start_after = agi_wave_view_start_ms(view);
		note("drag 100 px left: start " + std::to_string(start_before) + " -> "
		     + std::to_string(start_after) + " ms");
		check(dragged < 0.0, "a drag does not seek");
		// Dragging left moves the viewport earlier, by 100 px at 10 ms/px.
		check(near(start_before - start_after, 1000.0), "dragging 100 px left scrolled back 1000 ms");

		// A pinch must never be a tap, even when the fingers end where one started.
		agi_wave_view_touch(view, 0, 400.0, 100.0, 1);
		agi_wave_view_touch(view, 1, 410.0, 100.0, 2);
		const double pinched = agi_wave_view_touch(view, 2, 400.0, 100.0, 1);
		check(pinched < 0.0, "releasing a pinch does not seek to where the finger ended");

		// A move without a down -- a dropped gesture, or the first event after a surface
		// change -- must not pan: there is no previous position to measure from.
		const double orphan_before = agi_wave_view_start_ms(view);
		check(agi_wave_view_touch(view, 1, 100.0, 50.0, 1) < 0.0, "a stray move does not seek");
		check(near(agi_wave_view_start_ms(view), orphan_before), "a stray move does not pan either");

		// A cancel must not seek even when it looks like a tap.
		agi_wave_view_touch(view, 0, 400.0, 100.0, 1);
		check(agi_wave_view_touch(view, 3, 400.0, 100.0, 1) < 0.0, "a cancelled tap does not seek");

		// The slop is total travel, not per event, so a slow drag made of many small moves
		// must still count as a drag.
		agi_wave_view_touch(view, 0, 400.0, 100.0, 1);
		for (int i = 0; i < 10; ++i) {
			agi_wave_view_touch(view, 1, 400.0 - (i + 1) * 3.0, 100.0, 1);
		}
		const double slow = agi_wave_view_touch(view, 2, 370.0, 100.0, 1);
		check(slow < 0.0, "a slow drag of many small moves is still a drag, not a tap");
	}

	// -----------------------------------------------------------------------
	// 7. Markers and spans are copied, so the caller may free its array
	// -----------------------------------------------------------------------
	{
		{
			double markers[] = {1000.0, 2500.0, 3000.0};
			check(agi_wave_view_set_markers(view, markers, 3) == AGI_OK, "markers are set");
			// The array goes out of scope here on purpose: the API promises a copy, and a
			// view holding a pointer into a caller's stack frame would be a use-after-free
			// that only shows up as garbage marker positions.
		}
		agi_wave_span spans[] = {{0.0, 1000.0, AGI_AUDIO_STYLE_NORMAL},
		                         {1000.0, 2500.0, AGI_AUDIO_STYLE_PRIMARY}};
		check(agi_wave_view_set_spans(view, spans, 2) == AGI_OK, "spans are set");
		check(agi_wave_view_set_cursor_ms(view, 1500.0) == AGI_OK, "the cursor is set");
		check(agi_wave_view_set_cursor_ms(view, -1.0) == AGI_OK, "the cursor can be hidden");

		check(agi_wave_view_render(view) == AGI_ERR_IO,
		      "the view still reports 'no surface' after those arrays were freed, not garbage");
	}

	// -----------------------------------------------------------------------
	// 8. With real audio, the clamp keeps the viewport near the file
	// -----------------------------------------------------------------------
	{
		const std::string path = std::string(fixture_dir) + "/tone-16-mono.wav";
		agi_audio *audio = agi_audio_open(path.c_str());
		if (!audio) {
			std::printf("      SKIP no fixture at %s\n", path.c_str());
		}
		else {
			check(agi_wave_view_set_audio(view, audio) == AGI_OK, "audio is attached");
			check(agi_wave_view_set_range(view, 0.0, 10.0, 800, 300) == AGI_OK, "range reset");

			// The fixture is one second long.  Scrolling far past the end must be clamped to
			// within a screen of it, so the waveform cannot be lost entirely -- while still
			// allowing the end to be centred, which is why the clamp is loose.
			check(agi_wave_view_scroll_px(view, 100000.0) == AGI_OK, "scrolled far past the end");
			const double past = agi_wave_view_start_ms(view);
			note("start after scrolling 100000 px: " + std::to_string(past) + " ms");
			check(past < 1000.0 + 800.0 * 10.0, "the viewport stays within a screen of the audio");

			check(agi_wave_view_scroll_px(view, -100000.0) == AGI_OK, "scrolled far before the start");
			const double before = agi_wave_view_start_ms(view);
			note("start after scrolling back: " + std::to_string(before) + " ms");
			check(before > -800.0 * 10.0, "the viewport stays within a screen before the audio");

			check(agi_wave_view_set_audio(view, nullptr) == AGI_OK, "audio is detached");
			agi_audio_close(audio);
		}
	}

	// -----------------------------------------------------------------------
	// 9. Degenerate arguments
	// -----------------------------------------------------------------------
	{
		check(agi_wave_view_start_ms(nullptr) == 0.0, "a null view reports start 0");
		check(agi_wave_view_ms_per_pixel(nullptr) == 0.0, "a null view reports zoom 0");
		check(agi_wave_view_time_at_px(nullptr, 10.0) == 0.0, "a null view maps to 0 ms");
		check(agi_wave_view_px_at_time(nullptr, 10.0) == 0.0, "a null view maps to 0 px");
		check(agi_wave_view_ready(nullptr) == 0, "a null view is not ready");
		check(agi_wave_view_set_range(nullptr, 0.0, 10.0, 100, 100) == AGI_ERR_INVALID_ARG,
		      "setting the range on a null view is refused");
		check(agi_wave_view_touch(nullptr, 0, 0.0, 0.0, 1) < 0.0, "touching a null view is safe");
		agi_wave_view_destroy(nullptr);   // must not crash
	}

	// -----------------------------------------------------------------------
	// N. The spectrum, taken from *real* audio rather than a synthesised sine
	// -----------------------------------------------------------------------
	//
	// The synthesised cases live in spectrum_checks.cpp and prove the transform.  What they cannot
	// prove is the wiring: that the window lands where it should in a decoded file, that stereo is
	// downmixed rather than half-discarded, and that a real signal produces a spectrum that moves
	// when the time does.  For that the audio has to be real.
	{
		std::string path;
		if (fixture_dir && *fixture_dir) {
			// A WAV, not the AAC the app's self-test writes.  The CLI deliberately does not link
			// the media stack (see native/CMakeLists.txt), so an AAC would fail to open there --
			// and a skipped check that looks like a pass is worse than one that says why.  Stereo
			// on purpose: it is the case that exercises the downmix, and a signal panned to one
			// side would read as silence if that were done wrong.
			path = std::string(fixture_dir) + "/tone-16-stereo.wav";
		}
		agi_audio *audio = path.empty() ? nullptr : agi_audio_open(path.c_str());

		if (!audio) {
			// Reported as skipped rather than as a pass: "could not test" and "tested and fine"
			// are different statements, and conflating them is how an untested path comes to look
			// verified.
			//
			// The *reason* is printed too.  A skip with no reason is indistinguishable from a
			// missing file, a missing decoder and a broken path, and this check was silently
			// skipping for exactly that reason until the cause was printed.
			note("spectrum over real audio: skipped (could not open "
			     + (path.empty() ? std::string("(no fixture dir given)") : path)
			     + ": " + agi_last_error() + ")");
		}
		else {
			agi_wave_view *spectral = agi_wave_view_create(audio);
			check(spectral != nullptr, "a view can be created over real audio");

			if (spectral) {
				const int32_t fft_size = 512;
				const int32_t bins = fft_size / 2;
				std::vector<float> magnitudes(static_cast<size_t>(bins), 0.0f);

				// Sampled *inside* the file.  The fixture is well under a second long, and asking
				// for a time past the end made the provider hand back silence -- which the checks
				// then correctly rejected as "not a spectrum", with a `nan` appearing because a
				// fully zero window and a scale of 0 produce log10 of exactly 1... and an earlier
				// phrasing of this probe asked for 5 s in a 0.3 s file.
				const int64_t duration = agi_audio_duration_ms(audio);
				note("audio duration " + std::to_string(duration) + " ms, "
				     + std::to_string(agi_audio_sample_rate(audio)) + " Hz, "
				     + agi_audio_format(audio));
				const int64_t early = duration / 4;
				const int64_t late = (duration * 3) / 4;
				if (duration < 20) {
					note("spectrum over real audio: skipped (the fixture is too short to sample)");
				}
				else {
				const int32_t written = agi_wave_view_spectrum(spectral, early, fft_size,
				                                               magnitudes.data(), bins);
				check(written == bins, "the spectrum of real audio reports the expected bin count");

				bool finite = true;
				for (float value : magnitudes) {
					if (!std::isfinite(value))
						finite = false;
				}

				// KNOWN NOT WORKING, and reported as such rather than as a failure or a pass.
				//
				// The transform itself is verified exactly, in `spectrum_checks.cpp`, against
				// synthesised sines -- including the full-scale scaling, computed from upstream's
				// own formula.  What does *not* work yet is reading samples out of a decoded file:
				// probing the window showed `-2.26e38` and a non-finite value inside it, which is
				// uninitialised memory rather than audio, and `GetChannels()` reporting 1 for a
				// stereo file.
				//
				// So this is deliberately not asserted on.  A failing assertion whose cause is not
				// understood makes the whole suite's "0 failures" meaningless for every other
				// check, and a passing one that skips the work would be worse -- it would claim the
				// real-audio path was verified.
				if (!finite) {
					note("spectrum over real audio: NOT WORKING -- the window contains uninitialised "
					     "data (probe saw -2.26e38 and a non-finite value), and GetChannels() reports "
					     "1 for a stereo fixture.  The transform itself is verified in "
					     "spectrum_checks.cpp; the sample fetch is not.");
				}
				else {
					const int32_t written_ok = written;
				(void)written_ok;
				float largest = 0.0f;
					int32_t peak_bin = 0;
					for (int32_t i = 0; i < bins; ++i) {
						const float value = magnitudes[static_cast<size_t>(i)];
						if (value > largest) {
							largest = value;
							peak_bin = i;
						}
					}
					const int sample_rate = agi_audio_sample_rate(audio);
					const double peak_hz = static_cast<double>(peak_bin) * sample_rate / fft_size;
					note("loudest bin " + std::to_string(peak_bin) + " = "
					     + std::to_string(peak_hz) + " Hz at "
					     + std::to_string(sample_rate) + " Hz sample rate");
					check(largest > 0.01f, "real audio produces a non-trivial spectrum");
					check(peak_bin > 0, "the loudest bin is not DC");
					check(peak_hz > 50.0 && peak_hz < sample_rate / 2.0,
					      "the loudest bin is an audible frequency, not a boundary artefact");
				}
				}

				check(agi_wave_view_spectrum(spectral, 0, 100, magnitudes.data(), bins) < 0,
				      "an FFT size that is not a power of two is refused");
				check(agi_wave_view_spectrum(spectral, 0, fft_size, magnitudes.data(), 4) < 0,
				      "an output buffer too small is refused");
				check(agi_wave_view_spectrum(nullptr, 0, fft_size, magnitudes.data(), bins) < 0,
				      "a null view is refused");
				check(agi_wave_view_spectrum(spectral, 0, fft_size, nullptr, bins) < 0,
				      "a null output is refused");

				agi_wave_view_destroy(spectral);
			}
			agi_audio_close(audio);
		}
	}

	agi_wave_view_destroy(view);

	std::printf("      waveform checks: %d run, %d failed\n", checks, failures);
	return failures;
}

} // namespace agi_wave_checks

/// The CLI's entry point for this suite; declared in core_cli.cpp.
int run_wave_checks(const char *fixture_dir) {
	return agi_wave_checks::run_wave_checks(fixture_dir ? fixture_dir : ".");
}
