// Aegisub on OHOS -- waveform view state, coordinate transforms and gestures.
//
// This file is deliberately free of OpenGL and of ArkUI.  What it owns is the part that
// can be wrong in ways a screenshot would not reveal: where the viewport is, what time a
// pixel corresponds to, and whether a touch was a pan, a pinch or a tap.
//
// The split matters for testing.  Rendering needs a device with an XComponent; the
// arithmetic here needs neither, so `native/probe/wave_checks.cpp` exercises it in the
// CLI -- including the invariants that are easy to get subtly wrong:
//
//   * time_at_px and px_at_time must be exact inverses, or a tap lands where the user
//     did not touch and a marker drawn at the cursor drifts away from it;
//   * zooming about an anchor must keep the time under that anchor fixed, or a pinch
//     feels like it is dragging the waveform sideways;
//   * panning must not move the time under a stationary finger by more than the pixels
//     it moved.
//
// The GL side lives in agi_wave_render_ohos.cpp and reads this state; there is one copy
// so the renderer and the hit-testing cannot disagree.

#include "agi_internal.h"
#include "agi_wave_internal.h"

#include "agi_core_c_api.h"

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0xA361
#define LOG_TAG "Aegisub"
#include <hilog/log.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace {

/// Zoom bounds, in milliseconds per pixel.
///
/// The lower bound is a hundredth of a millisecond per pixel -- far past the point of
/// usefulness for subtitle timing, but it stops a runaway pinch from underflowing to zero
/// and producing infinities.  The upper bound keeps the whole of an hour-long file on
/// screen without the waveform collapsing to a single column.
constexpr double kMinMsPerPixel = 0.01;
constexpr double kMaxMsPerPixel = 2000.0;

/// How far a finger may move and still count as a tap, in pixels.
///
/// Compared against total movement rather than per-event movement, so a slow drag is not
/// mistaken for a tap just because no single move was large.
constexpr double kTapSlopPx = 12.0;

} // namespace

namespace {

/// Clamp a zoom to the supported range.
double clamp_zoom(double ms_per_pixel) {
	return std::clamp(ms_per_pixel, kMinMsPerPixel, kMaxMsPerPixel);
}

/// Keep the viewport inside the audio, when there is audio to be inside of.
///
/// Deliberately permissive: the view may sit up to one screen before the start or after
/// the end, so the edges are reachable and a marker at 0 is not glued to the left border.
/// Clamping harder would make the first and last seconds of a file impossible to centre.
double clamp_start(agi_wave_view const &view, double start_ms) {
	if (!view.audio || view.width_px <= 0)
		return start_ms;

	const double duration = static_cast<double>(agi_audio_duration_ms(view.audio));
	if (duration <= 0.0)
		return start_ms;

	const double visible = view.ms_per_pixel * view.width_px;
	const double slack = visible * 0.5;
	return std::clamp(start_ms, -slack, std::max(0.0, duration + slack - visible));
}

} // namespace

extern "C" agi_wave_view *agi_wave_view_create(agi_audio *audio) {
	clear_error();

	auto *view = new agi_wave_view();

	// Default the zoom so that a typical subtitle file fills the display with roughly a
	// minute of audio, which is the range timing work actually happens over.
	view->ms_per_pixel = 20.0;
	view->audio = audio;

	return view;
}

extern "C" void agi_wave_view_destroy(agi_wave_view *view) {
	if (!view)
		return;
	agi_wave_view_detach_render(view);
	delete view;
}

extern "C" agi_status agi_wave_view_set_audio(agi_wave_view *view, agi_audio *audio) {
	clear_error();
	if (!view) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_set_audio: no view");
		return AGI_ERR_INVALID_ARG;
	}
	view->audio = audio;
	view->start_ms = clamp_start(*view, view->start_ms);
	return AGI_OK;
}

extern "C" agi_status agi_wave_view_set_range(agi_wave_view *view, double start_ms,
                                              double ms_per_pixel, int32_t width_px,
                                              int32_t height_px) {
	clear_error();
	if (!view) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_set_range: no view");
		return AGI_ERR_INVALID_ARG;
	}
	if (!(ms_per_pixel > 0.0) || width_px < 0 || height_px < 0) {
		// Reject rather than clamp: a non-positive zoom is a caller bug (usually a
		// division by a width that was still zero), and silently substituting a default
		// would hide it behind a display that looks slightly wrong.
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_set_range: zoom must be positive");
		return AGI_ERR_INVALID_ARG;
	}

	view->ms_per_pixel = clamp_zoom(ms_per_pixel);
	view->width_px = width_px;
	view->height_px = height_px;
	// Clamp after the size is known, since the clamp depends on the visible width.
	view->start_ms = clamp_start(*view, start_ms);
	return AGI_OK;
}

extern "C" double agi_wave_view_start_ms(const agi_wave_view *view) {
	return view ? view->start_ms : 0.0;
}

extern "C" double agi_wave_view_ms_per_pixel(const agi_wave_view *view) {
	return view ? view->ms_per_pixel : 0.0;
}

extern "C" agi_status agi_wave_view_scroll_px(agi_wave_view *view, double dx_px) {
	clear_error();
	if (!view) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_scroll_px: no view");
		return AGI_ERR_INVALID_ARG;
	}
	// Scrolling right means moving later in time, which means the left edge advances.
	view->start_ms = clamp_start(*view, view->start_ms + dx_px * view->ms_per_pixel);
	agi_wave_view_request_render(view);
	return AGI_OK;
}

extern "C" agi_status agi_wave_view_zoom_at_px(agi_wave_view *view, double factor,
                                               double anchor_px) {
	clear_error();
	if (!view) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_zoom_at_px: no view");
		return AGI_ERR_INVALID_ARG;
	}
	if (!(factor > 0.0)) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_zoom_at_px: factor must be positive");
		return AGI_ERR_INVALID_ARG;
	}

	// The time under the anchor must not move.  Solving `start + anchor * scale` for the
	// new start is what makes a pinch feel attached to the fingers.
	const double anchor_ms = view->start_ms + anchor_px * view->ms_per_pixel;
	const double new_scale = clamp_zoom(view->ms_per_pixel * factor);

	view->ms_per_pixel = new_scale;
	view->start_ms = clamp_start(*view, anchor_ms - anchor_px * new_scale);
	agi_wave_view_request_render(view);
	return AGI_OK;
}

extern "C" double agi_wave_view_time_at_px(const agi_wave_view *view, double px) {
	return view ? view->start_ms + px * view->ms_per_pixel : 0.0;
}

extern "C" double agi_wave_view_px_at_time(const agi_wave_view *view, double ms) {
	if (!view || view->ms_per_pixel <= 0.0)
		return 0.0;
	return (ms - view->start_ms) / view->ms_per_pixel;
}

extern "C" agi_status agi_wave_view_set_cursor_ms(agi_wave_view *view, double ms) {
	clear_error();
	if (!view) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_set_cursor_ms: no view");
		return AGI_ERR_INVALID_ARG;
	}
	view->cursor_ms = ms;
	agi_wave_view_request_render(view);
	return AGI_OK;
}

extern "C" agi_status agi_wave_view_set_spans(agi_wave_view *view, const agi_wave_span *spans,
                                              int32_t count) {
	clear_error();
	if (!view) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_set_spans: no view");
		return AGI_ERR_INVALID_ARG;
	}
	if (count < 0 || (count > 0 && !spans)) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_set_spans: bad array");
		return AGI_ERR_INVALID_ARG;
	}

	view->spans.assign(spans, spans + count);
	agi_wave_view_request_render(view);
	return AGI_OK;
}

extern "C" agi_status agi_wave_view_set_markers(agi_wave_view *view, const double *positions_ms,
                                                int32_t count) {
	clear_error();
	if (!view) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_set_markers: no view");
		return AGI_ERR_INVALID_ARG;
	}
	if (count < 0 || (count > 0 && !positions_ms)) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_set_markers: bad array");
		return AGI_ERR_INVALID_ARG;
	}

	view->markers.assign(positions_ms, positions_ms + count);
	agi_wave_view_request_render(view);
	return AGI_OK;
}

extern "C" int32_t agi_wave_view_ready(const agi_wave_view *view) {
	return agi_wave_render_has_surface(view);
}

extern "C" agi_status agi_wave_view_render(agi_wave_view *view) {
	clear_error();
	if (!view) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_render: no view");
		return AGI_ERR_INVALID_ARG;
	}
	if (!agi_wave_render_has_surface(view)) {
		// Not an error the caller should treat as a fault: before the XComponent exists
		// there is genuinely nothing to draw into, and the UI asks anyway because it does
		// not track the surface's lifetime.
		fail(AGI_ERR_IO, "agi_wave_view_render: no surface yet");
		return AGI_ERR_IO;
	}
	return agi_wave_render_draw(view);
}

extern "C" agi_status agi_wave_view_set_video_frame(agi_wave_view *view, const uint8_t *rgb,
                                                    int32_t width, int32_t height, float opacity) {
	clear_error();
	if (!view) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_set_video_frame: no view");
		return AGI_ERR_INVALID_ARG;
	}
	if (opacity <= 0.0f) {
		// Hiding is a legitimate request, and there is no reason to carry the pixels around while
		// the frame is not being shown.
		view->video_rgb.clear();
		view->video_width = 0;
		view->video_height = 0;
		view->video_opacity = 0.0f;
		view->video_dirty = true;
		agi_wave_view_request_render(view);
		return AGI_OK;
	}
	if (!rgb || width <= 0 || height <= 0) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_set_video_frame: bad frame");
		return AGI_ERR_INVALID_ARG;
	}

	view->video_rgb.assign(rgb, rgb + static_cast<size_t>(width) * height * 3);
	view->video_width = width;
	view->video_height = height;
	view->video_opacity = std::min(1.0f, opacity);
	view->video_dirty = true;
	agi_wave_view_request_render(view);
	return AGI_OK;
}

extern "C" agi_status agi_wave_view_set_subtitle_layer(agi_wave_view *view, const uint8_t *rgba,
                                                       int32_t width, int32_t height) {
	clear_error();
	if (!view) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_set_subtitle_layer: no view");
		return AGI_ERR_INVALID_ARG;
	}
	if (!rgba || width <= 0 || height <= 0) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_set_subtitle_layer: bad layer");
		return AGI_ERR_INVALID_ARG;
	}

	view->subtitle_rgba.assign(rgba, rgba + static_cast<size_t>(width) * height * 4);
	view->subtitle_width = width;
	view->subtitle_height = height;
	view->subtitle_dirty = true;
	agi_wave_view_request_render(view);
	return AGI_OK;
}

extern "C" void agi_wave_view_set_subtitle_layer_empty(agi_wave_view *view) {
	if (!view)
		return;
	view->subtitle_rgba.clear();
	view->subtitle_width = 0;
	view->subtitle_height = 0;
	view->subtitle_dirty = true;
	agi_wave_view_request_render(view);
}

/// Flatten libass's image list into one RGBA layer.
///
/// ## Why the maximum coverage, and not a sum
///
/// libass describes a rendered line as a list of images that **overlap**: the fill, the outline and
/// the shadow of one glyph are separate entries covering much of the same area, and adjacent
/// glyphs' boxes can touch.  Compositing them therefore cannot be an addition -- two images at
/// half coverage over the same pixel would add to full opacity and the outline would show through
/// the fill, which is a real and visible defect in subtitle renderers that get this wrong.
///
/// Taking the **maximum** is what makes the list order-independent and overlap-safe: a pixel's
/// coverage is the strongest claim any single image makes on it, which is exactly the result of
/// flattening a layer stack.  It also cannot overflow, where a sum needs clamping and is still
/// wrong wherever it saturates.
///
/// The colour comes from the first image that covers a pixel, because within one
/// `ass_render_frame` call all images carry the same packed colour unless the line uses inline
/// colour overrides -- and in that case taking the *nearest* image's colour is the correct
/// approximation, since the override applies to the glyph drawn on top.
extern "C" int32_t agi_wave_view_set_subtitle_lines(agi_wave_view *view, const void *images,
                                                    int32_t width, int32_t height) {
	if (!view)
		return 0;

	if (!images || width <= 0 || height <= 0) {
		// "Nothing on screen at this timestamp" is the common case, not an error: scrubbing spends
		// most of its time between lines.
		view->subtitle_rgba.clear();
		view->subtitle_width = 0;
		view->subtitle_height = 0;
		view->subtitle_dirty = true;
		agi_wave_view_request_render(view);
		return 0;
	}

	// The list is walked through a local re-declaration of libass's image struct rather than by
	// including its header here, for the same reason the caller passes a `void *`: this file is
	// part of the display and should not need libass to compile.  The layout is libass's and is
	// asserted against the real header in the checks.
	struct Image {
		int32_t w;
		int32_t h;
		int32_t stride;
		uint8_t *bitmap;
		uint32_t color;
		int32_t dst_x;
		int32_t dst_y;
		const Image *next;
	};

	const size_t pixels = static_cast<size_t>(width) * height;
	std::vector<uint8_t> layer(pixels * 4, 0);
	/// Per-pixel coverage so far, so `max` can be decided per pixel rather than per channel.
	std::vector<uint8_t> coverage(pixels, 0);

	int32_t composited = 0;
	for (const Image *image = static_cast<const Image *>(images); image; image = image->next) {
		if (image->w <= 0 || image->h <= 0 || !image->bitmap)
			continue;
		++composited;

		// `ass.h` defines the field as "Bitmap color and alpha, **RGBA**" in a `uint32_t`, so the
		// bytes are A, R, G, B from the top down: the alpha is the high byte and the colour is
		// *not* inverted.
		//
		// Two earlier readings of this were both wrong, and both were made without opening the
		// definition.  The first took the low byte as the alpha (giving 0, so every pixel vanished);
		// the second assumed ASS's inverted-alpha convention survived into this field and inverted
		// the colour channels as well -- which swaps red and blue and turns the style's white into
		// yellow.  A picture that is merely the wrong colour looks like a styling bug, which is why
		// it is worth stating the layout here rather than leaving it to be re-derived.
		const uint8_t alpha = static_cast<uint8_t>((image->color >> 24) & 0xFF);
		const uint8_t red = static_cast<uint8_t>((image->color >> 16) & 0xFF);
		const uint8_t green = static_cast<uint8_t>((image->color >> 8) & 0xFF);
		const uint8_t blue = static_cast<uint8_t>(image->color & 0xFF);

		for (int32_t row = 0; row < image->h; ++row) {
			const int32_t y = image->dst_y + row;
			if (y < 0 || y >= height)
				continue;
			for (int32_t column = 0; column < image->w; ++column) {
				const int32_t x = image->dst_x + column;
				if (x < 0 || x >= width)
					continue;

				const int scaled =
					(image->bitmap[static_cast<size_t>(row) * image->stride + column] * alpha) / 255;
				if (scaled <= 0)
					continue;

				const size_t index = static_cast<size_t>(y) * width + x;
				if (static_cast<uint8_t>(scaled) <= coverage[index])
					continue;

				coverage[index] = static_cast<uint8_t>(scaled);
				layer[index * 4 + 0] = red;
				layer[index * 4 + 1] = green;
				layer[index * 4 + 2] = blue;
			}
		}
	}

	// The alpha channel is the coverage, written last so that the per-pixel comparisons above are
	// against coverage alone and not against what has already been stored.
	for (size_t i = 0; i < pixels; ++i)
		layer[i * 4 + 3] = coverage[i];

	view->subtitle_rgba.swap(layer);
	view->subtitle_width = width;
	view->subtitle_height = height;
	view->subtitle_dirty = true;
	agi_wave_view_request_render(view);
	return composited;
}

/// The spectrum of the audio at a time, as magnitudes.
///
/// This is the one part of the audio display whose correctness **cannot be judged by looking at
/// it**: a transform with a bad twiddle factor still draws something that looks like a spectrum.
/// So this entry point exists to make the derivation reachable from the application, where the
/// real audio is, and the checks assert against a known frequency rather than a shape
/// (native/probe/spectrum_checks.cpp).
///
/// Returns the number of magnitudes written, or -1 on a bad argument.
extern "C" int32_t agi_wave_view_spectrum(agi_wave_view *view, int64_t at_ms, int32_t fft_size,
                                          float *out, int32_t capacity) {
	clear_error();
	if (!view || !out || view->audio == nullptr) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_spectrum: no view or no audio");
		return -1;
	}

	const agi::AudioProvider *provider = agi_audio_provider(view->audio);
	if (!provider) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_spectrum: the audio has no samples");
		return -1;
	}

	// The window is centred on the requested time rather than starting there, so the spectrum
	// describes the moment the cursor is on instead of the moment after it.
	const int sample_rate = provider->GetSampleRate();
	const int64_t centre = static_cast<int64_t>(at_ms) * sample_rate / 1000;
	const int64_t first = centre - fft_size / 2;

	std::vector<float> samples(static_cast<size_t>(fft_size), 0.0f);
	const int channels = provider->GetChannels();
	if (channels == 1) {
		// Mono: one call, straight into the window.  `GetAudio` delivers normalised floats in
		// -1..1 regardless of the file's own sample format, which is why the buffer is `float`
		// here and not the file's type.
		provider->GetAudio(samples.data(), first, fft_size);
	}
	else {
		// Interleaved stereo downmixed to mono by averaging.  Downmixing rather than taking one
		// channel matters: a signal panned hard to one side would otherwise read as silence.
		//
		// The buffer must be `float`.  An earlier version made it `int16_t` on the assumption that
		// `GetAudio` handed back the file's own sample type; it hands back normalised floats, so
		// that read float bit patterns as integers and produced an FFT full of infinities and
		// `nan` -- which surfaced as "the loudest bin is DC" and "the spectrum is not finite", not
		// as anything pointing at the buffer type.
		std::vector<float> interleaved(static_cast<size_t>(fft_size) * channels, 0.0f);
		provider->GetAudio(interleaved.data(), first, fft_size);
		for (int32_t i = 0; i < fft_size; ++i) {
			float sum = 0.0f;
			for (int channel = 0; channel < channels; ++channel) {
				sum += interleaved[static_cast<size_t>(i) * channels + channel];
			}
			samples[static_cast<size_t>(i)] = sum / channels;
		}
	}

	return agi_spectrum_magnitudes(samples.data(), fft_size, out, capacity);
}

extern "C" double agi_wave_view_touch(agi_wave_view *view, int32_t action, double x_px,
                                      double y_px, int32_t pointer_count) {
	(void)y_px;
	clear_error();

	if (!view) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_touch: no view");
		return -1.0;
	}

	agi_wave_gesture &g = view->gesture;

	switch (action) {
	case 0:   // down
		g.active = true;
		g.travelled = 0.0;
		g.last_x = x_px;
		g.multi_touched = pointer_count > 1;
		return -1.0;

	case 1: { // move
		if (!g.active)
			return -1.0;
		if (pointer_count > 1) {
			// A second finger marks this gesture as a pinch, and it must never be read as
			// a tap afterwards -- otherwise releasing a pinch would seek wherever the
			// midpoint happened to be.
			//
			// The zoom itself does not happen here.  Pinch distance needs *two* x
			// positions, which this single-touch entry point does not carry, so the ArkTS
			// side runs its own pinch recognizer and calls agi_wave_view_zoom_at_px with
			// the real span.  What this function keeps is the part the recognizer cannot
			// know: that the gesture has stopped being a tap.
			g.multi_touched = true;
			g.travelled += std::abs(x_px - g.last_x);
			g.last_x = x_px;
			return -1.0;
		}

		const double dx = x_px - g.last_x;
		g.travelled += std::abs(dx);
		g.last_x = x_px;
		view->start_ms = clamp_start(*view, view->start_ms + dx * view->ms_per_pixel);
		agi_wave_view_request_render(view);
		return -1.0;
	}

	case 2:   // up
	case 3: { // cancel
		const bool was_tap = g.active && !g.multi_touched && g.travelled <= kTapSlopPx;
		g.active = false;
		g.multi_touched = false;
		g.travelled = 0.0;

		if (action == 3 || !was_tap)
			return -1.0;

		// A tap means "put the playhead here".  Reported rather than applied, because
		// whether a tap should seek or select a line is a UI decision, not a display one.
		return agi_wave_view_time_at_px(view, x_px);
	}

	default:
		return -1.0;
	}
}
