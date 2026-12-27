// Aegisub on OHOS -- the contract between the waveform view and its renderer.
//
// Why this type is defined here rather than in agi_wave_view.cpp
// -------------------------------------------------------------
// The renderer has to read the viewport, the cursor, the spans and the markers on every
// frame, and it has to hang its GL objects somewhere.  Putting that behind accessors would
// mean a dozen getters whose only caller is one file, and would still need somewhere to
// store the GL state.
//
// So the struct is shared, but *only* between the two files that make up the display:
// agi_wave_view.cpp owns it (it creates and destroys it) and agi_wave_render_ohos.cpp
// reads it.  Nothing else includes this header -- the public API keeps passing
// `agi_wave_view *` around as an opaque handle, and the CLI build replaces the renderer
// with a stub that never looks inside.
//
// The `render` member is deliberately `void *`: it is the renderer's own state, and
// naming its type here would drag <EGL/egl.h> and the XComponent headers into the
// view file, which is exactly the dependency the split exists to avoid.

#pragma once

#include "agi_core_c_api.h"

#include <vector>

/// A gesture in progress.
///
/// Reset when a gesture ends, so the next one starts from a clean slate rather than
/// inheriting the previous gesture's travel distance -- which would make every tap after a
/// drag look like a drag.
struct agi_wave_gesture {
	bool active = false;
	/// Total movement since the gesture began, in pixels.  Compared against the tap slop
	/// as a total, not per-event, so a slow drag is not mistaken for a tap merely because
	/// no single move was large.
	double travelled = 0.0;
	/// Last single-finger position, for panning.
	double last_x = 0.0;
	/// Whether a second finger has been seen, which permanently disqualifies tap-to-seek
	/// for this gesture.
	bool multi_touched = false;
};

/// An open waveform view.
struct agi_wave_view {
	/// Borrowed, not owned.  The decoded samples are kept alive by the agi_audio handle
	/// (and by the player, if one exists); the caller closes the audio after the view.
	agi_audio *audio = nullptr;

	// --- viewport -----------------------------------------------------------
	double start_ms = 0.0;
	/// Milliseconds per pixel, i.e. the zoom.  A double because a zoom step is a
	/// division, and rounding it to whole milliseconds per pixel makes fine zooms
	/// unreachable.
	double ms_per_pixel = 20.0;
	int32_t width_px = 0;
	int32_t height_px = 0;

	// --- decoration ---------------------------------------------------------
	/// Playback position in milliseconds, or negative when hidden.
	double cursor_ms = -1.0;
	std::vector<agi_wave_span> spans;
	std::vector<double> markers;

	/// The video frame to draw behind the waveform, if any.
	///
	/// Kept here rather than only in the renderer because it is submitted by ArkTS and consumed by
	/// the renderer, and because "is there a frame, and is it the one already uploaded" is state
	/// the renderer needs to answer without re-uploading on every redraw.
	std::vector<uint8_t> video_rgb;
	int32_t video_width = 0;
	int32_t video_height = 0;
	float video_opacity = 0.0f;
	/// Set when the pixels above have changed since the last upload.
	bool video_dirty = false;

	/// The rendered subtitle layer, if any: RGBA, the size of the render frame.
	///
	/// **One layer, not one image per glyph.**  libass returns a *list* of images, and compositing
	/// them is not a GL concern -- the CLI build has to be able to do it too, and it has no GL.  So
	/// the list is flattened into a single RGBA layer before it arrives here, and the renderer only
	/// has to upload one texture.  See `agi_wave_view_set_subtitle_lines` for why the flattening
	/// takes the maximum coverage rather than summing overlaps.
	///
	/// RGB carries the line's colour and A carries its coverage, so the fragment shader can
	/// multiply one by the other and get coloured text rather than a coloured rectangle.
	std::vector<uint8_t> subtitle_rgba;
	int32_t subtitle_width = 0;
	int32_t subtitle_height = 0;
	/// Set when the layer above has changed since the last upload.
	bool subtitle_dirty = false;

	agi_wave_gesture gesture;

	/// The renderer's state, or null when there is no renderer (the CLI build) or no
	/// surface has been created yet.  Owned by the renderer.
	void *render = nullptr;
};

// ---------------------------------------------------------------------------
// Renderer hooks
// ---------------------------------------------------------------------------
// extern "C" so the definitions in agi_wave_render_ohos.cpp and the stubs in
// agi_wave_render_stub.cpp agree with these declarations; without it the definitions
// default to C++ linkage and the two disagree, which the compiler reports as
// "declaration ... has a different language linkage".

extern "C" {

/// Release the GL resources attached to a view.  Called by agi_wave_view_destroy.
///
/// Separate from the view's lifetime because a view outlives its surface: the XComponent
/// can be destroyed and recreated (rotation, backgrounding) while the zoom and scroll the
/// user chose stay.
void agi_wave_view_detach_render(agi_wave_view *view);

/// Ask the renderer to draw a frame, if it has a surface.
///
/// A no-op when there is none, which is why every mutating entry point can call it
/// unconditionally rather than each having to know whether rendering is possible.
void agi_wave_view_request_render(agi_wave_view *view);

/// Non-zero when the renderer has a usable GL surface.
int32_t agi_wave_render_has_surface(const agi_wave_view *view);

/// Select a diagnostic variant of the subtitle fragment stage, for one run.
///
///   * `solid` draws an opaque rectangle, ignoring the layer: proves the quad is rasterised and the
///     uniforms reach the shader.
///   * `show_uv` draws the interpolated texture coordinates as colour: proves the same *and* that
///     `v_tex` spans the range the sampler expects.
///
/// Both exist because the alternative -- reading the texture back -- is more code and answers less.
/// Must be called before the GL context is created for the choice to take effect.
void agi_wave_render_set_subtitle_variant(int32_t solid, int32_t show_uv);

/// Take libass's rendered image list and flatten it into the view's subtitle layer.
///
/// `images` is the `ASS_Image *` list from `ass_render_frame`, as a `void *` so that this header
/// does not have to include libass's headers -- the CLI build links libass but the renderer's
/// translation units should not depend on it.
///
/// **Flattening belongs here rather than in the GL renderer** because it is not a GL concern: the
/// CLI build composites the same list for its checks and has no GL at all, so one implementation
/// serves both.  Passing `nullptr` clears the layer, which is how "no line at this timestamp" is
/// expressed.
///
/// Returns the number of images composited, or 0 when the layer was cleared.
int32_t agi_wave_view_set_subtitle_lines(agi_wave_view *view, const void *images, int32_t width,
                                         int32_t height);

/// Draw a frame.  Only called when has_surface() reported true.
agi_status agi_wave_render_draw(agi_wave_view *view);

/// Build the GL surface from an XComponent surface id.
///
/// The route the UI actually uses.  The documented surface-holder route needs
/// `OH_ArkUI_SurfaceHolder`, which ArkTS cannot reach on this API version --
/// `getXComponentContext()` returns undefined after `onLoad` -- while the surface id comes
/// straight from `XComponentController.getXComponentSurfaceId()`.
///
/// Returns AGI_ERR_IO when the surface is not ready to be turned into a window, which is a
/// normal state during layout rather than a fault.
agi_status agi_wave_view_attach_surface(agi_wave_view *view, uint64_t surface_id);

} // extern "C"
