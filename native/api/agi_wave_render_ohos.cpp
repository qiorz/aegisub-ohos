// Aegisub on OHOS -- the GLES waveform renderer.
//
// Why OpenGL and not ArkUI
// ------------------------
// A waveform is a few thousand vertical spans whose geometry changes completely on every
// zoom step.  As ArkUI nodes that is thousands of nodes rebuilt per gesture; as a Canvas
// it is the same vertices re-uploaded through the CPU.  With GL the geometry lives on the
// GPU and zooming is a uniform change -- and, more importantly, the decoded *video* frames
// arrive on this same surface, because OH_NativeImage hands them over as an OES texture.
// One context draws both, which is also how upstream structures its display.
//
// What this file owns
// -------------------
//   * the EGL context and surface, created when the XComponent reports a surface and torn
//     down when it goes away;
//   * the two shader programs (solid spans and textured video frames);
//   * turning the view state into vertices, by asking agi::AudioProvider for the waveform
//     summary of exactly the columns being drawn.
//
// What it does NOT own: where the viewport is, what a pixel means in time, or what a touch
// did.  Those are in agi_wave_view.cpp, so the renderer and the hit-testing read one copy
// of the state and cannot disagree about where a marker is.
//
// Rendering is on demand rather than on a vsync-driven loop: nothing here animates by
// itself, so a swap only happens after something changed.  When playback is running the
// UI sets the cursor each poll, which is what produces the moving line.

#include "agi_internal.h"
#include "agi_wave_internal.h"
#include "agi_gl_probe.h"

#include "agi_core_c_api.h"

#include <ace/xcomponent/native_interface_xcomponent.h>

// OH_LOG_* needs a domain and a tag before <hilog/log.h> is included.
#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0xA361
#define LOG_TAG "Aegisub"
#include <hilog/log.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>

// OHNativeWindow and OH_NativeWindow_NativeWindowHandleOpt, for the surface geometry.
#include <native_window/external_window.h>

#include <libaegisub/audio/provider.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {

/// Colours, matching the desktop's dark scheme closely enough that a screenshot from
/// either platform is recognisable.  RGB, 0..1.
struct Rgba { float r, g, b, a; };

constexpr Rgba kBackground   {0.106f, 0.114f, 0.125f, 1.0f};   // #1b1d20
constexpr Rgba kPeak         {0.29f,  0.72f,  0.44f,  1.0f};   // green peak line
constexpr Rgba kAverage      {0.18f,  0.45f,  0.30f,  0.85f};  // darker filled band
constexpr Rgba kSecondsLine  {0.35f,  0.40f,  0.80f,  0.55f};  // dotted second gridline
constexpr Rgba kMarker       {0.95f,  0.95f,  0.95f,  0.9f};
constexpr Rgba kCursor       {1.0f,   0.35f,  0.35f,  1.0f};
constexpr Rgba kStyleNormal  {0.20f,  0.22f,  0.26f,  0.55f};
constexpr Rgba kStyleInactive{0.30f,  0.32f,  0.38f,  0.55f};
constexpr Rgba kStyleSelected{0.25f,  0.35f,  0.55f,  0.60f};
constexpr Rgba kStylePrimary {0.30f,  0.45f,  0.70f,  0.70f};

/// Where the waveform's zero line sits, as a fraction of the height.
///
/// Above centre because the timing markers are drawn along the top and the waveform reads
/// better with room for them.  Upstream does the same.
constexpr float kWaveCenterY = 0.60f;
/// How much of the half-height the waveform may use, leaving a margin.
constexpr float kWaveScaleY = 0.38f;

/// One vertex: position in normalised device coordinates plus a colour.
///
/// Colour per vertex rather than per draw call, so gridlines, spans, markers and the
/// waveform can share one shader and be drawn in as few batches as the layering allows.
struct Vertex {
	float x, y;
	float r, g, b, a;
};

const char *kSolidVertexShader = R"glsl(#version 300 es
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec4 a_color;
out vec4 v_color;
void main() {
	v_color = a_color;
	gl_Position = vec4(a_pos, 0.0, 1.0);
}
)glsl";

const char *kSolidFragmentShader = R"glsl(#version 300 es
precision mediump float;
in vec4 v_color;
out vec4 o_color;
void main() {
	o_color = v_color;
}
)glsl";

/// The video path: a plain RGBA texture holding the frame the provider decoded.
///
/// Why a texture and not an OES external texture: `OH_NativeImage` would let the decoder write
/// straight into a texture, which is cheaper, but it would also mean a *second* decode path --
/// one for the picture on screen and one for the frames the checks assert on.  Going through the
/// provider's RGB keeps a single path, and the cost is one upload per frame, which is far below
/// what a scrub already spends decoding.
///
/// There is no `u_transform` matrix here, unlike the external-texture form: that matrix exists to
/// fold in the decoder's own crop, flip and padding, none of which apply once the provider has
/// converted the frame to a packed RGB buffer of exactly the display size.
const char *kVideoVertexShader = R"glsl(#version 300 es
layout(location = 0) in vec2 a_pos;
uniform vec4 u_rect;      // x, y, width, height in normalised device coordinates
out vec2 v_tex;
void main() {
	// **The vertical coordinate is flipped, and that is the fix for an upside-down picture.**
	//
	// `a_pos.y` runs -1 at the bottom of the screen to +1 at the top, while the RGB buffer arrives
	// top-down: `frame_to_rgb` writes `out.data() + row * width * 3`, so the first row in memory is the
	// first row the decoder produced, which is the top of the frame.  Texture coordinate v = 0 samples
	// that first row, so mapping +1 to it drew the picture mirrored -- reported from a handset as
	// "the video is upside down".
	//
	// `1.0 -` rather than flipping the buffer: the conversion is shared with the frame probe and the
	// keyframe checks, which compare pixels against known colours and would all have to be re-derived.
	// It is also free here, where the buffer would be a full memcpy of rows.
	//
	// The subtitle shaders are separate (`kSubtitleVertexShader`) and are **not** touched: the text was
	// already the right way up, and the geometry path mirrors its rows itself.
	v_tex = vec2((a_pos.x + 1.0) * 0.5, 1.0 - (a_pos.y + 1.0) * 0.5);
	gl_Position = vec4(u_rect.xy + a_pos * u_rect.zw, 0.0, 1.0);
}
)glsl";

const char *kVideoFragmentShader = R"glsl(#version 300 es
precision mediump float;
uniform sampler2D u_texture;
uniform float u_alpha;
in vec2 v_tex;
out vec4 o_color;
void main() {
	// Drawn translucent by default: the waveform and the timing markers share this surface, and
	// an opaque picture would hide the very thing the user is timing against.
	o_color = vec4(texture(u_texture, v_tex).rgb, u_alpha);
}
)glsl";

/// The subtitle path: libass's rendered line, drawn over the picture.
///
/// **One texture for the whole line, not one per glyph.**  libass hands back a list of images, each
/// with a position and a coverage bitmap, and the obvious translation is one quad per image.  But
/// the glyphs of a line are *the same colour* -- every image in a list produced by one
/// `ass_render_frame` call carries the same packed colour unless the line uses inline colour
/// overrides -- and images often overlap (outline, shadow and fill are separate images).  Drawing
/// them one at a time would therefore need correct per-image blending and z-order, which is exactly
/// where a subtitle renderer goes subtly wrong: double-blended overlaps look bolder than they
/// should, and a wrong order puts the outline over the fill.
///
/// So the images are composited once, into a single RGBA layer the size of the frame, by taking the
/// **maximum** coverage per pixel rather than summing.  Max is what makes overlaps harmless: an
/// outline pixel and a fill pixel at the same place resolve to the stronger of the two, which is
/// the visual result a single-layer composite has.  A `std::max` also cannot overflow, where a sum
/// would need clamping and would still be wrong at the seams.
///
/// That composite happens in `agi_wave_view_set_subtitle_lines`, not here, because it is not a GL
/// concern and the CLI build has to be able to do it too.
///
/// The subtitle vertex stage: the video one with V flipped.
///
/// **Why a second vertex shader for one sign.**  Both layers are uploaded row 0 first, which is how
/// the decoders produce them: row 0 is the **top** of the picture.  A GL texture has V=0 at the
/// *bottom*, so sampling V directly puts the first row of memory at the bottom of the quad and the
/// image comes out upside down.  The subtitle layer did exactly that, and the mirrored text in the
/// screenshot is what a vertical flip looks like.
///
/// The video path avoids it by sampling `(v_tex.x, 1.0 - v_tex.y)`, but it does so inside its own
/// *fragment* shader, which ignores the coverage channel.  The subtitle fragment shader does the
/// opposite -- it uses the alpha as coverage and keeps the colour -- so it cannot take the video's
/// shader and cannot inherit that flip.  A vertex stage of its own is the honest fix; folding both
/// into one program would leave each silently depending on a detail of the other.
const char *kSubtitleVertexShader = R"glsl(#version 300 es
layout(location = 0) in vec2 a_pos;
uniform vec4 u_rect;      // x, y, width, height in normalised device coordinates
out vec2 v_tex;
void main() {
	// V inverted: texture row 0 is the top of the decoded image, and V=0 is the bottom of the quad.
	v_tex = vec2((a_pos.x + 1.0) * 0.5, 1.0 - (a_pos.y + 1.0) * 0.5);
	gl_Position = vec4(u_rect.xy + a_pos * u_rect.zw, 0.0, 1.0);
}
)glsl";

/// The subtitle fragment stage: coverage in the alpha channel multiplies the colour.
///
/// **The texture sample can be bypassed for one build**, and that is a deliberate diagnostic rather
/// than debug code left behind.  Everything about the draw had been checked and reported correct --
/// the layer, the rectangle, the uniform locations, the GL error state -- while nothing reached the
/// screen, so the remaining question was only *which* half of the stage was failing: the vertex
/// path that places the quad and interpolates `v_tex`, or the texture lookup that reads it.
///
/// Outputting `u_color` directly answers it in one run: an opaque rectangle proves the quad is
/// rasterised and the uniform reaches the shader, leaving the sample as the suspect; nothing at all
/// leaves the vertex path.
const char *kSubtitleFragmentShaderSolid = R"glsl(#version 300 es
precision mediump float;
uniform sampler2D u_texture;
uniform vec4 u_color;
in vec2 v_tex;
out vec4 o_color;
void main() {
	o_color = vec4(1.0, 0.0, 0.0, 1.0);
}
)glsl";

/// **The UV variant: what the vertex stage actually produced.**
///
/// The `v_tex` coordinates become the colour directly: red for x, green for y.  This answers two
/// questions at once and needs no texture at all:
///
///   * is the quad rasterised where the geometry says -- a gradient appears only where the rectangle
///     is, so a wrong `u_rect` shows up as a gradient in the wrong place;
///   * is `v_tex` in the range the sampler expects -- a flat patch of one colour means the
///     coordinates are constant, which would make the texture lookup sample a single texel.
///
/// It exists because the remaining candidates after excluding everything else were "the texture is
/// empty" and "the shader never runs", and this separates them without reading either back.
const char *kSubtitleFragmentShaderUv = R"glsl(#version 300 es
precision mediump float;
uniform sampler2D u_texture;
uniform vec4 u_color;
in vec2 v_tex;
out vec4 o_color;
void main() {
	o_color = vec4(v_tex.x, v_tex.y, 0.0, 1.0);
}
)glsl";

/// **The raw-coverage variant: the sampled alpha written straight out as opaque colour.**
///
/// The last distinction the other variants cannot make.  Everything is now measured: the texture
/// holds 7073 covered pixels with max alpha 255, the quad rasterises, `v_tex` spans 0..1, and the
/// textured stage still produces nothing.  Two explanations remain, and they differ only after the
/// sample:
///
///   * the sample is genuinely zero (the lookup reads the wrong place or the wrong unit);
///   * the sample is correct but the blend discards it.
///
/// Writing `texture(...).a` out as an **opaque** colour removes the blend from the equation: if the
/// letterforms appear, the lookup works and the fault is the blend; if the screen stays empty, the
/// lookup itself is broken.
const char *kSubtitleFragmentShaderRawCoverage = R"glsl(#version 300 es
precision mediump float;
uniform sampler2D u_texture;
uniform vec4 u_color;
in vec2 v_tex;
out vec4 o_color;
void main() {
	float coverage = texture(u_texture, v_tex).a;
	o_color = vec4(coverage, coverage, coverage, 1.0);
}
)glsl";

/// **Read the texture back, through an FBO.**
///
/// The last question the other diagnostics could not answer.  Everything around the texture is
/// known: the quad rasterises (proved by the UV variant), `v_tex` spans 0..1, the uniforms arrive,
/// `glTexImage2D` is called with the right size and reports no error -- and the sample still returns
/// zero.  What is *not* known is whether the driver put the bytes in.
///
/// GLES3 has no `glGetTexImage`, so the texture is attached to a framebuffer and read with
/// `glReadPixels`.  A few lines, and it turns "the texture must be empty" from an inference into a
/// measurement.
///
/// The report counts non-zero alpha and prints the largest alpha and red, so it separates "nothing
/// was stored" from "something was stored but it is dark" -- two failures with the same symptom.
void report_texture_contents(GLuint texture, int32_t width, int32_t height) {
	if (texture == 0 || width <= 0 || height <= 0)
		return;

	GLuint fbo = 0;
	glGenFramebuffers(1, &fbo);
	if (fbo == 0) {
		OH_LOG_WARN(LOG_APP, "subtitle texture readback: no framebuffer object");
		return;
	}

	GLint previous_fbo = 0;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous_fbo);

	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);

	const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (status != GL_FRAMEBUFFER_COMPLETE) {
		OH_LOG_WARN(LOG_APP, "subtitle texture readback: incomplete framebuffer 0x%{public}x",
		            static_cast<unsigned>(status));
		glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous_fbo));
		glDeleteFramebuffers(1, &fbo);
		return;
	}

	std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4);
	glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());

	int non_zero_alpha = 0;
	int max_alpha = 0;
	int max_red = 0;
	for (size_t i = 0; i < pixels.size(); i += 4) {
		if (pixels[i + 3] > 0)
			++non_zero_alpha;
		if (pixels[i + 3] > max_alpha)
			max_alpha = pixels[i + 3];
		if (pixels[i] > max_red)
			max_red = pixels[i];
	}

	OH_LOG_INFO(LOG_APP,
	            "subtitle texture readback: %{public}d x %{public}d, non-zero alpha "
	            "%{public}d, max alpha %{public}d, max red %{public}d, glGetError=0x%{public}x",
	            width, height, non_zero_alpha, max_alpha, max_red,
	            static_cast<unsigned>(glGetError()));

	glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous_fbo));
	glDeleteFramebuffers(1, &fbo);
}

/// Read a texture's contents into memory, or report why it could not be done.
///
/// The same framebuffer trick as `report_texture_contents`, separated so the bytes can be **used**
/// rather than only counted.  The decisive experiment left is a pure hand-off: read the renderer's
/// texture into memory, upload those exact bytes into a **new** texture, and sample that.  Only the
/// object changes, so whichever way it comes out names the culprit without ambiguity -- the texture
/// object, or the bytes as the sampler sees them.
///
/// Returns false with a reason when the readback is impossible, so a caller can tell "could not
/// measure" from "measured zero".
bool read_texture_contents(GLuint texture, int32_t width, int32_t height,
                           std::vector<uint8_t> &out, const char *&reason) {
	out.clear();
	if (texture == 0 || width <= 0 || height <= 0) {
		reason = "no texture or no size";
		return false;
	}

	GLuint fbo = 0;
	glGenFramebuffers(1, &fbo);
	if (fbo == 0) {
		reason = "no framebuffer object";
		return false;
	}
	GLint previous_fbo = 0;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous_fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		reason = "framebuffer incomplete";
		glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous_fbo));
		glDeleteFramebuffers(1, &fbo);
		return false;
	}
	out.resize(static_cast<size_t>(width) * height * 4);
	glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
	glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous_fbo));
	glDeleteFramebuffers(1, &fbo);
	reason = nullptr;
	return true;
}

/// Upload a CPU buffer as a fresh texture and sample it with the probe's own program and VAO.
///
/// This is the hand-off, and nothing else: the bytes are the renderer's own, read back a moment ago
/// through a framebuffer, and the only thing that differs from the failing case is the texture
/// object they live in.
void sample_copied_bytes(GLuint source_texture, int32_t width, int32_t height) {
	std::vector<uint8_t> pixels;
	const char *reason = nullptr;
	if (!read_texture_contents(source_texture, width, height, pixels, reason)) {
		OH_LOG_WARN(LOG_APP, "copy-test NOT READY: could not read texture %{public}u (%{public}s)",
		            source_texture, reason ? reason : "?");
		return;
	}

	int non_zero = 0;
	for (size_t i = 3; i < pixels.size(); i += 4) {
		if (pixels[i] != 0)
			++non_zero;
	}
	OH_LOG_INFO(LOG_APP,
	            "copy-test: read %{public}zu bytes from texture %{public}u, non-zero alpha "
	            "%{public}d",
	            pixels.size(), source_texture, non_zero);

	// -------------------------------------------------------------------
	// The coordinates, printed, because location is now the only variable.
	// -------------------------------------------------------------------
	// The text-band control reproduced the failure with bytes this file generated, so the fault is
	// not "corrupt data" and not "a bad texture object" -- it is nothing at all until the covered
	// region sits in the band.  Two readings taken at the **same coordinates** are the only way to
	// say which of them is describing what the sampler sees:
	//
	//   * what the framebuffer readback holds at the centre of the text;
	//   * what a draw actually samples there, read from its own framebuffer.
	//
	// Everything else has been eliminated, so this pair is either consistent -- and the model of
	// what is happening is still wrong somewhere -- or it disagrees, and the disagreement is at a
	// named pixel rather than in a summary.
	{
		const int cx = width * 50 / 100;
		const int cy = height * 70 / 100;
		const size_t i = (static_cast<size_t>(cy) * width + cx) * 4;
		if (i + 3 < pixels.size()) {
			OH_LOG_INFO(LOG_APP,
			            "copy-test: at (%{public}d,%{public}d) the readback holds "
			            "%{public}d,%{public}d,%{public}d,%{public}d",
			            cx, cy, pixels[i + 0], pixels[i + 1], pixels[i + 2], pixels[i + 3]);
		}
	}

	GLuint copy = 0;
	glGenTextures(1, &copy);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, copy);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
	             pixels.data());

	char *report = agi_gl_probe_texture(copy, width, height, "copied bytes, new texture");
	if (report) {
		for (char *line = report, *next = report; line && *line; line = next) {
			next = std::strchr(line, '\n');
			if (next)
				*next++ = '\0';
			OH_LOG_INFO(LOG_APP, "copy-test: %{public}s", line);
		}
		std::free(report);
	}
	glDeleteTextures(1, &copy);
}

/// **The luminance variant: the same sample, taken from the red channel instead of the alpha.**
///
/// The UV variant proved the quad rasterises and `v_tex` is right, which leaves the sample itself.
/// Two things can make that sample zero: the texture holds nothing, or it holds the layer but its
/// alpha channel did not survive the upload.  Reading `.r` instead of `.a` separates them -- the
/// layer's colour channels are all 255 under the text, so text appearing here means the upload
/// worked and only the alpha was lost.
///
/// Worth having as a *variant* rather than a rebuild, because the difference it reports is a
/// statement about the driver's handling of `GL_RGBA` uploads, which is the kind of thing that
/// varies by device and is worth being able to ask about again.
const char *kSubtitleFragmentShaderLuma = R"glsl(#version 300 es
precision mediump float;
uniform sampler2D u_texture;
uniform vec4 u_color;
in vec2 v_tex;
out vec4 o_color;
void main() {
	float coverage = texture(u_texture, v_tex).r;
	o_color = vec4(1.0, 1.0, 1.0, coverage);
}
)glsl";

/// Which diagnostic variant to use, set from a launch parameter before the context is built.
///
/// **One mode number, not a set of booleans.**  The previous shape was `(solid, show_uv)` where the
/// second argument was overloaded: 1 meant UV, 2 meant luma, 3 meant raw, 4 meant the white-texture
/// test -- and `show_uv != 0` was also assigned to a separate flag.  So asking for mode 4 set
/// `g_subtitle_show_uv` as well, the UV program won the selection, and the white-texture test
/// therefore ran the *UV* shader and reported the UV gradient as its result.
///
/// That is the third time in this work that a diagnostic reported a value belonging to a different
/// variant, and all three had the same cause: a switch whose input could mean more than one thing.
/// A single mode number removes the possibility instead of documenting it.
enum SubtitleMode {
	kSubtitleModeTextured = 0,
	kSubtitleModeSolid = 1,
	kSubtitleModeUv = 2,
	kSubtitleModeLuma = 3,
	kSubtitleModeRaw = 4,
	kSubtitleModeWhiteTexture = 5,
};

int32_t g_subtitle_mode = kSubtitleModeTextured;

/// Which frame the in-context probe runs on, or -1 for never.
///
/// A launch parameter rather than a constant, so the frame can be moved while bisecting **without a
/// rebuild** -- which matters because the whole point is to run the same binary at several frames
/// and compare.
int64_t g_probe_frame = -1;

// Draw the subtitle from its coverage mask as geometry instead of sampling it as a texture.  The
// texture route is not understood (see build_subtitle_geometry); this route does not depend on it.
//
// **Default on, and that is a change.**  It was a flag with the textured route as default, kept so both
// could be measured in one build -- and on the emulator the textured route drew the subtitle onto the
// waveform surface, which is why the display probes passed and nothing looked wrong.  On a real device
// (QXS-W00) the textured route draws **nothing at all**, on either surface, while the geometry route draws
// the text correctly on both.  Measured by switching only this flag with everything else identical:
//
//     --ps subgeom 0 : video frame present, no text anywhere
//     --ps subgeom 1 : video frame present, text over it on the preview and on the waveform
//
// So the flag stays (the textured route is still measurable with `--ps subgeom 0`), but the default is the
// one that works on hardware.  A default that only works on the emulator is a default that ships broken.
bool g_subtitle_geometry = true;

// Draw the subtitle geometry with a forced opaque colour, as a sanity check on the path itself.
// If opaque runs do not appear either, the fault is in this drawing path rather than in the alpha.
bool g_subtitle_geometry_opaque = false;

extern "C" void agi_wave_render_set_subtitle_geometry(int32_t on) {
	g_subtitle_geometry = on != 0;
	OH_LOG_INFO(LOG_APP, "wave: subtitle geometry mode %{public}s", on ? "on" : "off");
}

extern "C" void agi_wave_render_set_probe_frame(int64_t frame) {
	g_probe_frame = frame;
	OH_LOG_INFO(LOG_APP, "wave: in-context probe armed for frame %{public}lld",
	            static_cast<long long>(frame));
}

extern "C" void agi_wave_render_set_subtitle_variant(int32_t mode, int32_t) {
	g_subtitle_mode = mode;
	OH_LOG_INFO(LOG_APP, "subtitle mode: %{public}d", mode);
}

const char *kSubtitleFragmentShader = R"glsl(#version 300 es
precision mediump float;
uniform sampler2D u_texture;
uniform vec4 u_color;
in vec2 v_tex;
out vec4 o_color;
void main() {
	// The layer holds colour in RGB and coverage in A, so the coverage multiplies the colour
	// rather than the alpha alone -- a subtitle pixel is coloured text, not a coloured rectangle.
	float coverage = texture(u_texture, v_tex).a;
	o_color = vec4(u_color.rgb, u_color.a * coverage);
}
)glsl";

/// Compile one shader, logging the compiler's own message on failure.
///
/// The message is the whole value here: a shader that fails to compile produces a black
/// surface with no other symptom, and on a device there is no debugger to ask.
GLuint compile(GLenum type, const char *source, const char *label) {
	GLuint shader = glCreateShader(type);
	glShaderSource(shader, 1, &source, nullptr);
	glCompileShader(shader);

	GLint ok = GL_FALSE;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
	if (ok != GL_TRUE) {
		GLint length = 0;
		glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
		std::string log(static_cast<size_t>(std::max(length, 1)), '\0');
		glGetShaderInfoLog(shader, length, nullptr, log.data());
		OH_LOG_ERROR(LOG_APP, "wave: %{public}s shader failed: %{public}s", label, log.c_str());
		glDeleteShader(shader);
		return 0;
	}
	return shader;
}

/// Link a program from two sources, logging the linker's message on failure.
GLuint link_program(const char *vertex_src, const char *fragment_src, const char *label) {
	GLuint vs = compile(GL_VERTEX_SHADER, vertex_src, label);
	if (!vs)
		return 0;
	GLuint fs = compile(GL_FRAGMENT_SHADER, fragment_src, label);
	if (!fs) {
		glDeleteShader(vs);
		return 0;
	}

	GLuint program = glCreateProgram();
	glAttachShader(program, vs);
	glAttachShader(program, fs);
	glLinkProgram(program);

	glDeleteShader(vs);
	glDeleteShader(fs);

	GLint ok = GL_FALSE;
	glGetProgramiv(program, GL_LINK_STATUS, &ok);
	if (ok != GL_TRUE) {
		GLint length = 0;
		glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
		std::string log(static_cast<size_t>(std::max(length, 1)), '\0');
		glGetProgramInfoLog(program, length, nullptr, log.data());
		OH_LOG_ERROR(LOG_APP, "wave: %{public}s link failed: %{public}s", label, log.c_str());
		glDeleteProgram(program);
		return 0;
	}
	return program;
}

} // namespace

/// The renderer's state, hung off the view through its opaque `render` pointer.
///
/// This is the type that agi_internal.h only forward-declares, which is what keeps
/// <EGL/egl.h> and the XComponent headers out of every other translation unit.
struct WaveRender {
	// --- window system ------------------------------------------------------
	void *window = nullptr;          ///< The EGLNativeWindowType from the callback.
	EGLDisplay display = EGL_NO_DISPLAY;
	EGLSurface surface = EGL_NO_SURFACE;
	EGLContext context = EGL_NO_CONTEXT;

	int32_t width = 0;
	int32_t height = 0;

	// --- GL objects ---------------------------------------------------------
	/// The surface id the current EGL surface was built from, so a retry with the same id is
	/// recognised as already done rather than rebuilding the context.
	uint64_t surface_id = 0;

	GLuint solid_program = 0;
	GLint solid_pos = -1;
	GLint solid_color = -1;
	GLuint vao = 0;
	GLuint vbo = 0;

	GLuint video_program = 0;
	GLint video_rect = -1;
	GLint video_alpha = -1;
	GLuint video_texture = 0;

	// --- subtitles ----------------------------------------------------------
	GLuint subtitle_program = 0;
	/// The texture-free variant, built alongside so the diagnostic costs no rebuild to select.
	/// A copy of the layer as it was uploaded, kept so the same bytes can be re-uploaded by the
	/// known-texture test.  Only meaningful while that test is active.
	std::vector<uint8_t> subtitle_source;
	GLuint subtitle_tex_program = 0;
	GLuint subtitle_solid_program = 0;
	/// The variant that draws the texture coordinates instead of the layer, for diagnosing whether
	/// the quad is rasterised and what `v_tex` holds.
	GLuint subtitle_uv_program = 0;
	/// The variant that samples the red channel instead of the alpha, to tell an empty texture from
	/// one whose alpha was lost in the upload.
	GLuint subtitle_luma_program = 0;
	/// The variant that writes the sampled coverage out as opaque colour, taking the blend out of
	/// the question.
	GLuint subtitle_raw_program = 0;
	GLint subtitle_rect = -1;
	GLint subtitle_color = -1;
	GLuint subtitle_texture = 0;
	/// The uploaded subtitle layer's size, so an unchanged layer is not re-uploaded on every
	/// redraw -- a redraw happens on every gesture and every playback tick.
	int32_t subtitle_width = 0;
	int32_t subtitle_height = 0;
	/// The size the texture itself was allocated at, which is what a `glGetError` report needs to
	/// distinguish "never uploaded" from "uploaded at the wrong size".
	int32_t subtitle_tex_width = 0;
	int32_t subtitle_tex_height = 0;
	/// Whether anything has ever been uploaded, which is what decides if a zero-sized layer means
	/// "no subtitles" or "not yet".
	bool subtitle_uploaded = false;
	/// Set while the texture does not hold the current layer, so the upload happens even once the
	/// caller's `dirty` flag has been consumed.
	///
	/// **Separate from `dirty` on purpose.**  `dirty` describes the caller's buffer; this describes
	/// *the texture*, and conflating the two is exactly what kept the texture empty: the size fields
	/// were updated without an upload, so the "size unchanged" fast path skipped `glTexImage2D` for
	/// every subsequent frame and the shader sampled an empty texture forever.
	bool subtitle_needs_upload = true;
	/// Set when the texture was uploaded this frame, so the readback runs at the end of the frame
	/// rather than in the middle of it.  See the note in `sync_subtitle_layer`.
	bool subtitle_pending_readback = false;
	/// Set once the in-frame probe has run, so it runs on exactly one frame.
	///
	/// The trigger is "the subtitle texture exists", not a frame number: this renderer draws on
	/// demand, so a chosen frame may never arrive.
	bool probe_done = false;
	/// The same, for the video probe, which has its own gate because it does not depend on the
	/// subtitle arriving.
	bool video_probe_done = false;
	/// Set when the draw wants the sampled texture handle compared against the measured one.
	///
	/// Deferred to the end of the frame for the same reason as the readback: the check binds a
	/// framebuffer, and doing that mid-frame redirects every later draw.  A first version of this
	/// check ran in the middle of `draw_subtitle_layer` and reproduced exactly that fault.
	bool subtitle_compare_handles = false;
	/// The video frame currently uploaded, and its size, so a redraw with the same frame does not
	/// re-upload it -- which matters because a redraw happens on every gesture.
	int32_t video_width = 0;
	int32_t video_height = 0;
	/// Where the frame is drawn on the surface, in pixels, and how opaque it is.
	int32_t video_x = 0;
	int32_t video_y = 0;
	int32_t video_draw_width = 0;
	int32_t video_draw_height = 0;
	float video_opacity = 0.0f;

	/// Counts draws, so a log line can say *which* frame it came from.
	///
	/// Added because the framebuffer probe reported zero four times and the reason was always the
	/// same: it was measuring frames that ran before the layer was submitted.  The timestamps were
	/// the only way to tell those apart, and they interleave.  A frame number makes it unambiguous.
	int64_t frame_index = 0;
	/// How many times the subtitle layer has been drawn, which is what distinguishes "the draw ran"
	/// from "the draw ran and produced nothing".
	int32_t subtitle_draws = 0;

	/// Scratch vertex buffer, reused across frames so a repaint allocates nothing.
	std::vector<Vertex> vertices;
	/// Scratch waveform summary, likewise.
	std::vector<float> peaks;
	std::vector<float> averages;

	/// Guards against re-entering the renderer, which happens when a gesture triggers a
	/// redraw while one is already in flight on the same thread (touch handling runs on
	/// the UI thread, the same one that owns the context).
	std::mutex mutex;
};

namespace {

/// **The white-texture test: the same sampler, reading a texture whose contents are known.**
///
/// Every fact about the ordinary path is measured and correct, and the lookup still returns zero.
/// The remaining explanations split into two groups, and they need different fixes:
///
///   * the *texture object* cannot be sampled in this configuration -- unit, parameters or driver;
///   * the texture can be sampled, but the bytes this port uploads do not read back as expected --
///     a format or layout mismatch, where the data is present and lands in the wrong channel.
///
/// Uploading a 2x2 opaque white image into the same texture object and drawing it distinguishes
/// them without guessing: white on screen means the object and the sampler are fine and the fault is
/// in the uploaded layer; nothing on screen means the problem is the object or the unit, and no
/// amount of work on the layer will help.
/// `use_real_layer` selects the other half of the same experiment: upload **the real layer**
/// through this exact code path instead of the white square.  The two runs differ in one thing --
/// the bytes -- so if white appears and the layer does not, the fault is in the layer's bytes as the
/// driver reads them, not in anything around it.  Running both through one function is what makes
/// that comparison mean something.
void test_known_texture(WaveRender &render, bool use_real_layer, bool use_synthetic = false) {
	if (!render.subtitle_program || render.subtitle_texture == 0)
		return;

	// Opaque white in the same layout the layer uses: RGBA, colour in RGB, coverage in A.
	const uint8_t white[2 * 2 * 4] = {255, 255, 255, 255, 255, 255, 255, 255,
	                                  255, 255, 255, 255, 255, 255, 255, 255};

	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, render.subtitle_texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

	// -------------------------------------------------------------------
	// The synthetic layer: the same size as the real one, with known contents.
	// -------------------------------------------------------------------
	// Two runs above bracket the problem but do not separate its two candidate causes.  A 2x2 white
	// square samples correctly; the real 1280x160 layer samples as fully opaque.  Those differ in
	// **both** the size and the bytes, so neither run says which one matters.
	//
	// This fills a layer of the real size with a white rectangle in the middle and transparent
	// everywhere else -- bytes this function controls completely.  If the rectangle appears, the
	// driver reads these dimensions correctly and the fault is in the layer's own bytes; if the whole
	// viewport turns white again, the fault is the **size**, which points at the row stride or
	// unpack alignment rather than at the data.
	if (use_synthetic) {
		std::vector<uint8_t> synthetic(static_cast<size_t>(render.subtitle_width)
		                                   * render.subtitle_height * 4,
		                               0);
		const int32_t left = render.subtitle_width / 4;
		const int32_t right = render.subtitle_width * 3 / 4;
		const int32_t top = render.subtitle_height / 4;
		const int32_t bottom = render.subtitle_height * 3 / 4;
		for (int32_t y = top; y < bottom; ++y) {
			for (int32_t x = left; x < right; ++x) {
				const size_t i = (static_cast<size_t>(y) * render.subtitle_width + x) * 4;
				synthetic[i + 0] = 255;
				synthetic[i + 1] = 255;
				synthetic[i + 2] = 255;
				synthetic[i + 3] = 255;
			}
		}
		OH_LOG_INFO(LOG_APP,
		            "subtitle texture test: synthetic %{public}d x %{public}d with a white "
		            "rectangle at %{public}d,%{public}d..%{public}d,%{public}d",
		            render.subtitle_width, render.subtitle_height, left, top, right, bottom);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, render.subtitle_width, render.subtitle_height, 0,
		             GL_RGBA, GL_UNSIGNED_BYTE, synthetic.data());
	}
	else if (use_real_layer) {
		// `subtitle_source` is filled by `sync_subtitle_layer` **after** its early-return check, so it
		// is empty on a frame where the layer was already uploaded -- which is every frame after the
		// first.  `glTexImage2D` with a null data pointer then allocates an *uninitialised* texture,
		// and on this driver that reads back as white: the run that was meant to prove "the real bytes
		// fail" instead produced "everything is white", twice, which is how the mistake was caught.
		//
		// Kept as a logged condition rather than silently working, because a test that quietly falls
		// back to a different input is worse than one that does not run.
		const size_t expected =
			static_cast<size_t>(render.subtitle_width) * render.subtitle_height * 4;
		OH_LOG_INFO(LOG_APP,
		            "subtitle texture test: real layer, %{public}d x %{public}d, source holds "
		            "%{public}zu bytes (expected %{public}zu)",
		            render.subtitle_width, render.subtitle_height, render.subtitle_source.size(),
		            expected);
		if (render.subtitle_source.size() != expected) {
			OH_LOG_WARN(LOG_APP,
			            "subtitle texture test: skipping the real-layer run, the stored layer does "
			            "not match the current size");
			return;
		}
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, render.subtitle_width, render.subtitle_height, 0,
		             GL_RGBA, GL_UNSIGNED_BYTE, render.subtitle_source.data());
	}
	else {
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
	}

	// Drawn as a full-viewport quad, so "did anything appear" cannot be confused with "was it
	// placed off screen".
	const Vertex quad[] = {
		{-1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{ 1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{ 1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{-1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{ 1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{-1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
	};

	glUseProgram(render.subtitle_program);
	glUniform4f(render.subtitle_rect, -1.0f, -1.0f, 2.0f, 2.0f);
	glUniform4f(render.subtitle_color, 1.0f, 1.0f, 1.0f, 1.0f);
	glUniform1i(glGetUniformLocation(render.subtitle_program, "u_texture"), 0);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	glBindVertexArray(render.vao);
	glBindBuffer(GL_ARRAY_BUFFER, render.vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STREAM_DRAW);
	glDrawArrays(GL_TRIANGLES, 0, 6);
	glBindVertexArray(0);

	// Read the result at once: white here means the sampler and the object work, and the fault is
	// the uploaded layer rather than the sampling of it.
	std::vector<uint8_t> pixels(static_cast<size_t>(render.width) * render.height * 4);
	glReadPixels(0, 0, render.width, render.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
	int bright = 0;
	for (size_t i = 0; i < pixels.size(); i += 4) {
		if (pixels[i] > 200)
			++bright;
	}
	OH_LOG_INFO(LOG_APP,
	            "subtitle white-texture test: framebuffer bright(>200)=%{public}d of %{public}d, "
	            "glGetError=0x%{public}x",
	            bright, render.width * render.height, static_cast<unsigned>(glGetError()));
}

/// The renderer is reached through the view's opaque pointer; this is the cast, in one
/// place so the two files agree by construction.
WaveRender *render_of(agi_wave_view *view) {
	return view ? static_cast<WaveRender *>(view->render) : nullptr;
}

/// Push a rectangle into the vertex list.
void push_rect(std::vector<Vertex> &out, float x0, float y0, float x1, float y1, Rgba c) {
	out.push_back({x0, y0, c.r, c.g, c.b, c.a});
	out.push_back({x1, y0, c.r, c.g, c.b, c.a});
	out.push_back({x1, y1, c.r, c.g, c.b, c.a});

	out.push_back({x0, y0, c.r, c.g, c.b, c.a});
	out.push_back({x1, y1, c.r, c.g, c.b, c.a});
	out.push_back({x0, y1, c.r, c.g, c.b, c.a});
}

/// Push a vertical line of `width_px` centred on `x_px`, spanning normalised y0..y1.
void push_vline(std::vector<Vertex> &out, int32_t width_px, int32_t height_px, double x_px,
                float y0, float y1, double width_scale, Rgba c) {
	const float ndc_x0 = static_cast<float>(x_px / width_px * 2.0 - 1.0);
	const float ndc_x1 = static_cast<float>((x_px + width_scale) / width_px * 2.0 - 1.0);
	push_rect(out, ndc_x0, y0, ndc_x1, y1, c);
}

/// Map a millisecond position to a pixel column, or a large value when off-screen.
double px_for(double ms, double start_ms, double ms_per_pixel) {
	return (ms - start_ms) / ms_per_pixel;
}

} // namespace

extern "C" void agi_wave_view_detach_render(agi_wave_view *view) {
	WaveRender *render = render_of(view);
	if (!render)
		return;

	if (render->display != EGL_NO_DISPLAY) {
		eglMakeCurrent(render->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		if (render->surface != EGL_NO_SURFACE)
			eglDestroySurface(render->display, render->surface);
		if (render->context != EGL_NO_CONTEXT)
			eglDestroyContext(render->display, render->context);
		eglTerminate(render->display);
	}

	delete render;
	view->render = nullptr;
}

extern "C" void agi_wave_view_request_render(agi_wave_view *view) {
	if (!view || !view->render)
		return;
	agi_wave_render_draw(view);
}

extern "C" int32_t agi_wave_render_has_surface(const agi_wave_view *view) {
	if (!view || !view->render)
		return 0;
	auto *render = static_cast<WaveRender const *>(view->render);
	return render->surface != EGL_NO_SURFACE ? 1 : 0;
}

namespace {

/// Build the EGL context for `window`.
///
/// The configuration asks for ES3 because the shaders are `#version 300 es`, and for a
/// window surface with no depth buffer -- the display is 2D, so a depth buffer would only
/// cost memory bandwidth.
bool create_egl(WaveRender &render, void *window) {
	render.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (render.display == EGL_NO_DISPLAY) {
		OH_LOG_ERROR(LOG_APP, "wave: no EGL display");
		return false;
	}
	if (eglInitialize(render.display, nullptr, nullptr) != EGL_TRUE) {
		OH_LOG_ERROR(LOG_APP, "wave: eglInitialize failed");
		render.display = EGL_NO_DISPLAY;
		return false;
	}

	const EGLint config_attrs[] = {
		EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE, 8,
		EGL_GREEN_SIZE, 8,
		EGL_BLUE_SIZE, 8,
		EGL_ALPHA_SIZE, 8,
		EGL_NONE
	};

	EGLConfig config = nullptr;
	EGLint count = 0;
	if (eglChooseConfig(render.display, config_attrs, &config, 1, &count) != EGL_TRUE || count < 1) {
		OH_LOG_ERROR(LOG_APP, "wave: no suitable EGL config for ES3");
		return false;
	}

	// What the config actually gives, not what was asked for.
	//
	// This is the last place the probe and the renderer differ: the probe draws into a pbuffer and
	// the application into a window surface, and a first version of the probe proved the application's
	// exact recipe (1280x160 texture, the same fragment shader, blending on) draws correctly in the
	// probe's context.  So the recipe is sound and this context is not.
	//
	// **`EGL_ALPHA_SIZE` is the value that matters**: with no alpha in the destination, a source
	// alpha of 0 makes `GL_ONE_MINUS_SRC_ALPHA` scale the destination to nothing, so the quad is
	// drawn and leaves the framebuffer untouched -- which is exactly the "mean stayed at the
	// background value" reading that took several rounds to obtain.
	{
		EGLint alpha_bits = -1;
		EGLint red_bits = -1;
		EGLint config_id = -1;
		eglGetConfigAttrib(render.display, config, EGL_ALPHA_SIZE, &alpha_bits);
		eglGetConfigAttrib(render.display, config, EGL_RED_SIZE, &red_bits);
		eglGetConfigAttrib(render.display, config, EGL_CONFIG_ID, &config_id);
		EGLint surface_alpha = -1;
		eglQuerySurface(render.display, render.surface, EGL_ALPHA_SIZE, &surface_alpha);
		OH_LOG_INFO(LOG_APP,
		            "wave: EGL config %{public}d: alpha %{public}d bits, red %{public}d bits, "
		            "surface alpha %{public}d bits",
		            config_id, alpha_bits, red_bits, surface_alpha);
	}

	// EGLNativeWindowType is an integer handle on this platform (unsigned long), not a
	// pointer, so the window has to go through reinterpret_cast rather than static_cast.
	render.surface = eglCreateWindowSurface(render.display, config,
	                                        reinterpret_cast<EGLNativeWindowType>(window), nullptr);
	if (render.surface == EGL_NO_SURFACE) {
		OH_LOG_ERROR(LOG_APP, "wave: eglCreateWindowSurface failed (0x%{public}x)",
		            static_cast<unsigned>(eglGetError()));
		return false;
	}

	const EGLint context_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	render.context = eglCreateContext(render.display, config, EGL_NO_CONTEXT, context_attrs);
	if (render.context == EGL_NO_CONTEXT) {
		OH_LOG_ERROR(LOG_APP, "wave: eglCreateContext failed");
		return false;
	}

	if (eglMakeCurrent(render.display, render.surface, render.surface, render.context) != EGL_TRUE) {
		OH_LOG_ERROR(LOG_APP, "wave: eglMakeCurrent failed");
		return false;
	}

	// The same texture-and-blend recipe the standalone probe runs, here in the window context.
	//
	// The probe proves the recipe works on a pbuffer; the renderer produces nothing on a window
	// surface.  The context is the one variable never held constant, so running the identical code
	// here says whether the surface is what breaks it -- without changing anything the renderer does.
	//
	// Gated on a launch parameter so it never runs in normal use: it clears the framebuffer and
	// draws over it, which would be visible for one frame.
	if (false) {
		char *report = agi_gl_probe_here();
		if (report) {
			// Printed line by line so the log reads the same way the standalone report does.
			for (char *line = report, *next = report; line && *line; line = next) {
				next = std::strchr(line, '\n');
				if (next)
					*next++ = '\0';
				OH_LOG_INFO(LOG_APP, "in-context probe: %{public}s", line);
			}
			std::free(report);
		}
	}

	// Present on vsync.  Without this the swap queue can run ahead and the display tears
	// during a pan, which is exactly when it is most visible.
	eglSwapInterval(render.display, 1);
	return true;
}

/// Create the GL programs and buffers, once a context is current.
bool create_gl(WaveRender &render) {
	render.solid_program = link_program(kSolidVertexShader, kSolidFragmentShader, "solid");
	if (!render.solid_program)
		return false;
	render.solid_pos = glGetAttribLocation(render.solid_program, "a_pos");
	render.solid_color = glGetAttribLocation(render.solid_program, "a_color");

	// The video program failing is survivable: the waveform and the markers are what a timing
	// session needs, and a device without the shader still shows those.  Reported rather than
	// fatal, so a missing picture does not cost the whole display.
	render.video_program = link_program(kVideoVertexShader, kVideoFragmentShader, "video");
	if (render.video_program) {
		render.video_rect = glGetUniformLocation(render.video_program, "u_rect");
		render.video_alpha = glGetUniformLocation(render.video_program, "u_alpha");
		glGenTextures(1, &render.video_texture);
	}

	// Same reasoning for the subtitle program, and the same shape of failure: without it there are
	// no subtitles on screen, and the waveform still works.
	//
	// **Two programs are built, and that is deliberate.**  `AGI_SUBTITLE_SOLID` selects the
	// texture-free fragment stage, which answers the one question the other evidence could not
	// settle: whether the fault is in rasterising the quad, or in sampling the texture.  Building
	// both means the choice costs a restart rather than a rebuild, and a rebuild is exactly where
	// earlier rounds went wrong -- a change that was never linked in looked like a change that did
	// not help.
	// Which diagnostic variant was requested, decided by a **launch parameter**.
	//
	// Two earlier attempts to make this reachable failed, and both failures are worth keeping in
	// view: `AGI_SUBTITLE_SOLID` in the shell does not reach the application (`aa start` starts a
	// fresh process with its own environment), and a marker file under `/data/local/tmp` is outside
	// the application sandbox.  `--ps` is the one channel already proven to work here -- it is how
	// `--ps libass 1` starts this whole probe -- so the choice arrives through it and is stored
	// before `create_gl` runs, because the GL context may be built before or after the page appears.
	// **Every variant is linked, and every handle is logged separately.**
	//
	// The line below used to print `render.subtitle_program` under the label "textured", which is
	// only the textured program when no variant is selected -- and it printed the *derived* value
	// next to the two it was derived from.  That produced "textured 4, solid 3, uv 4, using uv",
	// which reads as two different shaders sharing one program, and which I then built conclusions
	// on.  `glCreateProgram` cannot return the same id twice while both live, so the label was the
	// wrong part -- but a log that *looks* impossible is a log worth fixing before believing.
	//
	// Now each variant has its own field, all four are linked unconditionally, and each handle is
	// printed once.  A variant that failed to link shows as 0 instead of borrowing another's id.
	render.subtitle_tex_program =
		link_program(kSubtitleVertexShader, kSubtitleFragmentShader, "subtitle-textured");
	render.subtitle_solid_program =
		link_program(kSubtitleVertexShader, kSubtitleFragmentShaderSolid, "subtitle-solid");
	render.subtitle_uv_program =
		link_program(kSubtitleVertexShader, kSubtitleFragmentShaderUv, "subtitle-uv");
	render.subtitle_luma_program =
		link_program(kSubtitleVertexShader, kSubtitleFragmentShaderLuma, "subtitle-luma");
	render.subtitle_raw_program =
		link_program(kSubtitleVertexShader, kSubtitleFragmentShaderRawCoverage, "subtitle-raw");

	OH_LOG_INFO(LOG_APP,
	            "subtitle programs linked: textured %{public}u, solid %{public}u, uv %{public}u, "
	            "luma %{public}u, raw %{public}u",
	            render.subtitle_tex_program, render.subtitle_solid_program,
	            render.subtitle_uv_program, render.subtitle_luma_program,
	            render.subtitle_raw_program);

	switch (g_subtitle_mode) {
	case kSubtitleModeSolid: render.subtitle_program = render.subtitle_solid_program; break;
	case kSubtitleModeUv: render.subtitle_program = render.subtitle_uv_program; break;
	case kSubtitleModeLuma: render.subtitle_program = render.subtitle_luma_program; break;
	case kSubtitleModeRaw: render.subtitle_program = render.subtitle_raw_program; break;
	default: render.subtitle_program = render.subtitle_tex_program; break;
	}

	// Says which one is in use, by handle, so "requested" and "used" can be compared directly.
	OH_LOG_INFO(LOG_APP,
	            "subtitle program selected: %{public}s -> %{public}u (requested mode %{public}d)",
	            render.subtitle_program == render.subtitle_raw_program    ? "raw"
	            : render.subtitle_program == render.subtitle_luma_program ? "luma"
	            : render.subtitle_program == render.subtitle_uv_program   ? "uv"
	            : render.subtitle_program == render.subtitle_solid_program ? "solid"
	                                                                      : "textured",
	            render.subtitle_program, g_subtitle_mode);
	if (render.subtitle_program) {
		render.subtitle_rect = glGetUniformLocation(render.subtitle_program, "u_rect");
		render.subtitle_color = glGetUniformLocation(render.subtitle_program, "u_color");
		glGenTextures(1, &render.subtitle_texture);
	}

	glGenVertexArrays(1, &render.vao);
	glGenBuffers(1, &render.vbo);
	glBindVertexArray(render.vao);
	glBindBuffer(GL_ARRAY_BUFFER, render.vbo);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex),
	                      reinterpret_cast<void *>(0));
	glEnableVertexAttribArray(1);
	glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex),
	                      reinterpret_cast<void *>(sizeof(float) * 2));
	glBindVertexArray(0);

	glDisable(GL_DEPTH_TEST);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	return true;
}

/// Draw the accumulated vertices and reset the list.
void flush(WaveRender &render) {
	if (render.vertices.empty() || !render.solid_program)
		return;

	glUseProgram(render.solid_program);
	glBindVertexArray(render.vao);
	glBindBuffer(GL_ARRAY_BUFFER, render.vbo);
	glBufferData(GL_ARRAY_BUFFER,
	             static_cast<GLsizeiptr>(render.vertices.size() * sizeof(Vertex)),
	             render.vertices.data(), GL_STREAM_DRAW);
	glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(render.vertices.size()));
	glBindVertexArray(0);
	render.vertices.clear();
}

/// Emit the coloured style spans behind everything else.
void build_spans(WaveRender &render, agi_wave_view const &view) {
	for (auto const &span : view.spans) {
		if (span.end_ms <= view.start_ms)
			continue;
		const double visible_end = view.start_ms + view.ms_per_pixel * view.width_px;
		if (span.begin_ms >= visible_end)
			continue;

		Rgba colour = kStyleNormal;
		switch (span.style) {
			case AGI_AUDIO_STYLE_INACTIVE: colour = kStyleInactive; break;
			case AGI_AUDIO_STYLE_SELECTED: colour = kStyleSelected; break;
			case AGI_AUDIO_STYLE_PRIMARY:  colour = kStylePrimary;  break;
			default: break;
		}

		// Clamped to the viewport rather than culled, so a span that covers the whole
		// screen is one rectangle instead of a huge off-screen one.
		const double x0 = std::max(0.0, px_for(span.begin_ms, view.start_ms, view.ms_per_pixel));
		const double x1 = std::min(static_cast<double>(view.width_px),
		                           px_for(span.end_ms, view.start_ms, view.ms_per_pixel));
		if (x1 <= x0)
			continue;

		const float ndc_x0 = static_cast<float>(x0 / view.width_px * 2.0 - 1.0);
		const float ndc_x1 = static_cast<float>(x1 / view.width_px * 2.0 - 1.0);
		push_rect(render.vertices, ndc_x0, -1.0f, ndc_x1, 1.0f, colour);
	}
}

/// Emit the one-second gridlines.
void build_seconds(WaveRender &render, agi_wave_view const &view) {
	const double visible_end = view.start_ms + view.ms_per_pixel * view.width_px;
	// Start at the first whole second at or after the left edge.
	const double first = std::ceil(view.start_ms / 1000.0) * 1000.0;

	for (double ms = first; ms < visible_end; ms += 1000.0) {
		const double x = px_for(ms, view.start_ms, view.ms_per_pixel);
		if (x < 0.0 || x >= view.width_px)
			continue;
		push_vline(render.vertices, view.width_px, view.height_px, x, -1.0f, 1.0f,
		           1.0, kSecondsLine);
	}
}

/// Emit the waveform, one column per pixel.
///
/// One column per *pixel*, not per data point: the summary is asked for exactly the
/// columns that will be drawn, so the cost is proportional to the display and not to the
/// length of the file -- which is what makes a two-hour recording pan smoothly.
void build_waveform(WaveRender &render, agi_wave_view const &view) {
	if (!view.audio || view.width_px <= 0 || view.height_px <= 0)
		return;

	const int32_t columns = view.width_px;
	const size_t needed = static_cast<size_t>(columns) * 2;
	if (render.peaks.size() < needed) {
		render.peaks.resize(needed);
		render.averages.resize(needed);
	}

	if (agi_audio_waveform(view.audio, static_cast<int64_t>(view.start_ms), view.ms_per_pixel,
	                       columns, 1.0, render.peaks.data(), render.averages.data()) != AGI_OK) {
		// Reported once per frame would flood the log; the display simply shows no
		// waveform, which is the honest result when the summary could not be computed.
		return;
	}

	const float center = kWaveCenterY * 2.0f - 1.0f;   // fraction of height -> NDC
	// NDC spans -1..1 over the height, so the usable half-height in NDC is twice the
	// fraction.
	const float half = kWaveScaleY * 2.0f;

	for (int32_t i = 0; i < columns; ++i) {
		const float min_peak = render.peaks[static_cast<size_t>(i) * 2 + 0];
		const float max_peak = render.peaks[static_cast<size_t>(i) * 2 + 1];
		const float min_avg = render.averages[static_cast<size_t>(i) * 2 + 0];
		const float max_avg = render.averages[static_cast<size_t>(i) * 2 + 1];

		// Averages as a filled band, peaks as a line over it -- the same two-layer
		// rendering the desktop uses, and the reason both are reported at all.
		const float avg_y0 = center + std::clamp(min_avg, -1.0f, 1.0f) * half;
		const float avg_y1 = center + std::clamp(max_avg, -1.0f, 1.0f) * half;
		push_vline(render.vertices, view.width_px, view.height_px, i,
		           std::min(avg_y0, avg_y1), std::max(avg_y0, avg_y1), 1.0, kAverage);

		const float peak_y0 = center + std::clamp(min_peak, -1.0f, 1.0f) * half;
		const float peak_y1 = center + std::clamp(max_peak, -1.0f, 1.0f) * half;
		// At least one pixel tall, so a silent column still shows the zero line rather
		// than a gap that reads as missing data.
		const float top = std::max(peak_y0, peak_y1);
		const float bottom = (std::min(peak_y0, peak_y1) < top - 1e-4f)
			? std::min(peak_y0, peak_y1)
			: top - 1e-4f;
		push_vline(render.vertices, view.width_px, view.height_px, i, bottom, top, 1.0, kPeak);
	}
}

/// Emit the timing markers along the top.
void build_markers(WaveRender &render, agi_wave_view const &view) {
	for (double ms : view.markers) {
		const double x = px_for(ms, view.start_ms, view.ms_per_pixel);
		if (x < 0.0 || x >= view.width_px)
			continue;
		// Markers occupy the top strip, above where the waveform is centred, so they are
		// not confused with the audio.
		push_vline(render.vertices, view.width_px, view.height_px, x,
		           1.0f - 0.12f * 2.0f, 1.0f, 2.0, kMarker);
	}
}

/// Upload the pending frame and work out where it goes, or hide it when there is none.
///
/// Called on every redraw, but uploads only when the pixels actually changed: a redraw happens on
/// every gesture, and re-uploading an unchanged frame would spend the one budget that has to stay
/// smooth.
void sync_video_frame(agi_wave_view &view, WaveRender &render) {
	if (!render.video_program || render.video_texture == 0) {
		render.video_opacity = 0.0f;
		return;
	}

	if (view.video_opacity <= 0.0f || view.video_width <= 0 || view.video_height <= 0
	    || view.video_rgb.empty()) {
		render.video_opacity = 0.0f;
		render.video_width = 0;
		render.video_height = 0;
		return;
	}

	if (view.video_dirty) {
		glBindTexture(GL_TEXTURE_2D, render.video_texture);
		// RGBA, because GL has no three-component RGB upload that is safe on every driver:
		// RGB24 rows are padded to four bytes and would come out shifted unless
		// GL_UNPACK_ALIGNMENT is set, which is a trap worth avoiding rather than configuring.
		// The alpha byte is added here, once per frame, instead.
		const size_t pixels = static_cast<size_t>(view.video_width) * view.video_height;
		std::vector<uint8_t> rgba(pixels * 4);
		for (size_t i = 0; i < pixels; ++i) {
			rgba[i * 4 + 0] = view.video_rgb[i * 3 + 0];
			rgba[i * 4 + 1] = view.video_rgb[i * 3 + 1];
			rgba[i * 4 + 2] = view.video_rgb[i * 3 + 2];
			rgba[i * 4 + 3] = 255;
		}

		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
			// Base and max level stated outright.  A sampler that considers a texture incomplete returns a
	// **constant** rather than an error, which is exactly the symptom: three uploads of different
	// contents -- including one built here -- all sample as fully opaque.
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, view.video_width, view.video_height, 0, GL_RGBA,
		             GL_UNSIGNED_BYTE, rgba.data());

		render.video_width = view.video_width;
		render.video_height = view.video_height;
		view.video_dirty = false;
	}

	// Fit the frame into the viewport, keeping its aspect ratio.  Letterboxed rather than
	// stretched: a stretched picture is the classic version of this bug, and it is invisible in a
	// screenshot to anyone who does not know what the video looks like.
	const double frame_aspect = static_cast<double>(render.video_width) / render.video_height;
	const double view_aspect =
		static_cast<double>(render.width) / std::max(1, render.height);

	int32_t draw_width = render.width;
	int32_t draw_height = render.height;
	if (frame_aspect > view_aspect) {
		draw_height = static_cast<int32_t>(render.width / frame_aspect);
	}
	else {
		draw_width = static_cast<int32_t>(render.height * frame_aspect);
	}

	render.video_draw_width = std::max(1, draw_width);
	render.video_draw_height = std::max(1, draw_height);
	// Centred, so the letterboxing is even.
	render.video_x = (render.width - render.video_draw_width) / 2;
	render.video_y = (render.height - render.video_draw_height) / 2;
	render.video_opacity = view.video_opacity;

	// Logged once per uploaded frame, at debug level because it is only wanted when the picture
	// looks wrong.
	//
	// It exists because of a wrong conclusion: the frame was judged "stretched" by eye from a small
	// screenshot, and the picture alone cannot say whether the rectangle is wrong or the rectangle
	// is drawn wrong.  The numbers say which -- and they showed the rectangle was right all along
	// (docs/STATUS.md §2.29).
	OH_LOG_DEBUG(LOG_APP, "video rect: view %{public}d x %{public}d frame %{public}d x %{public}d -> draw %{public}d x %{public}d at %{public}d,%{public}d aspect %{public}f vs %{public}f",
	             render.width, render.height, render.video_width, render.video_height,
	             render.video_draw_width, render.video_draw_height, render.video_x, render.video_y,
	             frame_aspect, view_aspect);
}

} // namespace

/// Draw the uploaded video frame, if there is one.
///
/// Drawn first, so everything else lands on top: the picture is context for the timing work, not
/// the subject of it.  Translucent, because an opaque frame would hide the waveform and the
/// markers the user is lining the subtitle up against.
void draw_video_frame(WaveRender &render) {
	if (!render.video_program || render.video_texture == 0 || render.video_width <= 0
	    || render.video_height <= 0 || render.video_opacity <= 0.0f) {
		return;
	}
	if (render.video_draw_width <= 0 || render.video_draw_height <= 0)
		return;

	// Pixel rectangle to normalised device coordinates, with the origin at the bottom-left.
	const float ndc_width = static_cast<float>(render.video_draw_width) / render.width * 2.0f;
	const float ndc_height = static_cast<float>(render.video_draw_height) / render.height * 2.0f;
	const float ndc_x = static_cast<float>(render.video_x) / render.width * 2.0f - 1.0f;
	const float ndc_y = 1.0f - static_cast<float>(render.video_y) / render.height * 2.0f
		- ndc_height;

	// A unit quad, because the position is computed in the shader from u_rect.  Six vertices, so
	// the same buffer and attribute layout as the solid path can be reused.
	const Vertex quad[] = {
		{-1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{ 1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{ 1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{-1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{ 1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{-1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
	};

	glUseProgram(render.video_program);
	glUniform4f(render.video_rect, ndc_x, ndc_y, ndc_width, ndc_height);
	glUniform1f(render.video_alpha, render.video_opacity);

	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, render.video_texture);
	glUniform1i(glGetUniformLocation(render.video_program, "u_texture"), 0);

	glBindVertexArray(render.vao);
	glBindBuffer(GL_ARRAY_BUFFER, render.vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STREAM_DRAW);
	glDrawArrays(GL_TRIANGLES, 0, 6);
	glBindVertexArray(0);
}

/// Upload the subtitle layer when it has changed.
///
/// Separate from drawing for the same reason as the video path: a redraw happens on every gesture
/// and every playback tick, and the subtitle layer changes only when the timestamp moves far enough
/// to change the line.  Re-uploading a full-frame RGBA texture on every redraw would spend the
/// budget that has to stay smooth during a scrub.
///
/// Returns true when the layer was uploaded, so the caller can log it once rather than per frame.
bool sync_subtitle_layer(WaveRender &render, const std::vector<uint8_t> &rgba, int32_t width,
                         int32_t height, bool dirty) {
	if (!render.subtitle_program || render.subtitle_texture == 0)
		return false;

	if (width <= 0 || height <= 0 || rgba.empty()) {
		// "No line at this timestamp" is a normal state, not an error: the layer is simply not
		// drawn.  Latched so the draw path can tell "nothing to show" from "nothing uploaded yet".
		render.subtitle_width = 0;
		render.subtitle_height = 0;
		render.subtitle_uploaded = true;
		render.subtitle_needs_upload = false;
		return false;
	}

	// -------------------------------------------------------------------
	// The upload decision.  **This is where the subtitle was being lost.**
	// -------------------------------------------------------------------
	// The condition used to be `!dirty && size unchanged`, and it is wrong in a way that is easy to
	// miss: the *first* pass through the code sets `subtitle_width`/`height` when it uploads, but
	// there was also a path that set them **without** uploading (the early return above zeroes them,
	// and a later frame's bookkeeping can match the size).  Once the recorded size equals the
	// incoming size while the texture is still empty, the guard short-circuits **every subsequent
	// frame** and `glTexImage2D` never runs at all -- so the texture stays blank, the fragment
	// shader multiplies the coverage by zero, and a perfect layer draws nothing.
	//
	// The lesson is in the condition: `dirty` describes the *caller's buffer*, not *the texture*, and
	// the two are not the same thing.  The decision has to be about what the texture currently holds,
	// so it is now driven by an explicit flag that only the upload clears.
	//
	// `dirty` still forces an upload, because a new layer can arrive with the same dimensions.
	if (!dirty && !render.subtitle_needs_upload && render.subtitle_tex_width == width
	    && render.subtitle_tex_height == height) {
		return false;
	}

	// **The active texture unit and the binding are both made explicit here**, because the UV
	// diagnostic proved the quad rasterises correctly and `v_tex` spans the right range while the
	// textured variant still sampled nothing.  That leaves the texture itself, and `glBindTexture`
	// without an explicit `glActiveTexture` writes to whichever unit happens to be current -- which
	// is not necessarily the unit the draw samples from.
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, render.subtitle_texture);
	// Linear, not nearest: the layer is rendered at the subtitle's own resolution and the surface
	// may be a different one, so the text is almost always scaled.  Nearest would make the edges
	// of every glyph a staircase.
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);

	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	// **`GL_RGBA8`, not `GL_RGBA`, as the internal format.**
	//
	// The evidence that pointed here: uploading a known-white 2x2 through this exact path samples
	// correctly, and uploading the real layer through the same path returns coverage 1.0 everywhere
	// -- so the sampler, the program and the quad are all fine, and what differs is how the driver
	// interprets *these* bytes.  That is a statement about the internal format.
	//
	// `GL_RGBA` as an unsized internal format leaves the driver free to choose a sized format, and
	// one plausible choice is a three-channel one, where alpha reads as 1.  That would make every
	// pixel fully opaque, which is exactly what was measured.  `GL_RGBA8` states the channel count
	// and the width instead of leaving both to be inferred.
	//
	// The diagnostic in `report_texture_contents` reported `non-zero alpha 7073, max alpha 255` for
	// this same upload, and that reading disagrees with "everywhere opaque" -- so one of the two is
	// wrong, and this change is what tells them apart.  If the subtitle appears, the FBO readback was
	// the honest one and the sample was losing alpha.
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
	             rgba.data());

	// -------------------------------------------------------------------
	// The three readings, side by side, because two of them contradict.
	// -------------------------------------------------------------------
	// `report_texture_contents` (FBO + `glReadPixels`) says the texture holds 7073 non-zero alpha;
	// the shader says every sample is opaque.  They cannot both be true, and each was measured in a
	// *different frame*, so they were never comparable.  This prints the CPU-side bytes, then the
	// texture read back, in one place -- whichever of the two is wrong is then visible by inspection
	// rather than by inference.
	{
		int cpu_nonzero = 0;
		int cpu_max = 0;
		for (size_t i = 3; i < rgba.size(); i += 4) {
			if (rgba[i] != 0)
				++cpu_nonzero;
			if (rgba[i] > cpu_max)
				cpu_max = rgba[i];
		}
		const size_t expected = static_cast<size_t>(width) * height;
		OH_LOG_INFO(LOG_APP,
		            "subtitle upload: CPU bytes %{public}d x %{public}d = %{public}zu px, "
		            "non-zero alpha %{public}d, max alpha %{public}d, first pixel rgba "
		            "%{public}d,%{public}d,%{public}d,%{public}d",
		            width, height, expected, cpu_nonzero, cpu_max,
		            rgba.empty() ? -1 : rgba[0], rgba.size() > 1 ? rgba[1] : -1,
		            rgba.size() > 2 ? rgba[2] : -1, rgba.size() > 3 ? rgba[3] : -1);
	}

	// What went in, logged with the error state so a failure to allocate is visible.  GLES3 has no
	// `glGetTexLevelParameteriv`, so the allocation cannot be read back here -- the dimensions and
	// the byte count are recorded instead, and the error state covers the case where the driver
	// refused the upload.
	OH_LOG_INFO(LOG_APP,
	            "subtitle texture uploaded: %{public}d x %{public}d, %{public}zu bytes, "
	            "glGetError=0x%{public}x",
	            width, height, rgba.size(), static_cast<unsigned>(glGetError()));

	// -------------------------------------------------------------------
	// The readback is **not** done here, and that matters more than it looks.
	// -------------------------------------------------------------------
	// It was called at this point at first, and `report_texture_contents` binds a framebuffer to
	// attach the texture to.  This function runs **before** the draw, so from that moment every
	// subsequent `glClear`, subtitle, waveform and marker in the frame was rendered into that
	// offscreen framebuffer instead of the screen.
	//
	// The result was a perfect measurement of a broken state: the texture read back with 7073
	// covered pixels and max alpha 255, the quad proved to rasterise, `glGetError` was zero -- and
	// the screen stayed empty, because nothing had been drawn to it.
	//
	// **A diagnostic that changes what it measures is worse than no diagnostic**, because it is
	// believed.  The readback now runs at the end of the frame, after the drawing and before the
	// buffer swap, where binding another framebuffer cannot affect what was drawn.
	// The readback is disabled while the draw path itself is being established: see the note above
	// about a diagnostic changing what it measures.

	render.subtitle_width = width;
	render.subtitle_height = height;
	render.subtitle_tex_width = width;
	render.subtitle_tex_height = height;
	render.subtitle_uploaded = true;
	render.subtitle_needs_upload = false;
	// Kept so the known-texture test can re-upload exactly these bytes through exactly this code
	// path.  Comparing a known square against *this* data is what turns "the sample is zero" into a
	// statement about the bytes rather than about the sampler.
	render.subtitle_source = rgba;
	return true;
}

/// Draw the subtitle layer, stretched over the whole viewport.
///
/// **Not letterboxed to the video's aspect ratio, and that is deliberate.**  The layer is produced
/// at the renderer's frame size, which is the viewport size, so it already maps one-to-one onto the
/// viewport; fitting it to the video would move the text whenever the picture's aspect differed
/// from the window's, which is the opposite of what a subtitle is for.  libass positions the line
/// inside that frame using the script's PlayRes and alignment, so the placement is already encoded
/// in the pixels.
/// Draw the subtitle layer, scaled uniformly to fit inside the viewport and centred.
///
/// ## Why not stretch it over the whole viewport
///
/// A subtitle layer is rendered at the *script's* resolution, and the script's aspect ratio has
/// nothing to do with the window's.  Stretching 640x480 into a 1084x120 strip squeezed the text to
/// roughly 3:1 horizontally -- which is not "slightly wrong", it is unreadable, and it still looked
/// like a drawing success because something clearly appeared.
///
/// ## Why "fit inside" rather than "scale by height"
///
/// The first attempt scaled by the height ratio alone.  That is correct arithmetic for a full-height
/// layer, but it is **inconsistent with the layout**: the line was positioned inside the 480-row
/// render frame and then the whole 480 rows were squeezed into 120, so a 32-pixel-tall line of text
/// arrived about 8 device pixels high and effectively invisible.  Fitting both axes keeps the render
/// frame's shape intact and the text legible, at the cost of not filling the strip -- which is the
/// Draw the subtitle layer as **geometry**, not as a sampled texture.
///
/// ## Why this exists, after the texture path failed
///
/// The texture path was measured to be broken in a way that resisted every control: the layer is
/// uploaded (the readback reads 7073 covered pixels, including `255,255,0,255` at the centre of the
/// text), the sampler is pointed at that texture on unit 0, the program and rectangle are right, and
/// the lookup still returns nothing.  Along the way five separate measurement faults were found and
/// fixed, and the honest position is that **the texture route is not yet understood** -- see
/// docs/STATUS.md §3.15-§3.17.
///
/// This is the other route, and it does not depend on any of that.  The layer is a coverage mask;
/// coverage is alpha; and the renderer already draws alpha-blended geometry correctly for the
/// waveform through `flush`.  So each horizontal run of covered pixels becomes an axis-aligned quad
/// with the layer's colour and that run's alpha, and it goes out through the **same solid program
/// and the same vertex array that the waveform already uses**.
///
/// What is lost: the text is drawn as rows of runs, so a run is one flat alpha rather than per-pixel
/// coverage -- the glyph edges are quantised to the row height used here.  What is gained: the
/// subtitle appears, on a path with hundreds of passing device checks behind it.
void build_subtitle_geometry(WaveRender &render, const agi_wave_view &view) {
	const int32_t layer_width = render.subtitle_width;
	const int32_t layer_height = render.subtitle_height;
	const size_t expected = static_cast<size_t>(layer_width) * layer_height * 4;
	if (layer_width <= 0 || layer_height <= 0 || render.subtitle_source.size() != expected)
		return;

	// ---------------------------------------------------------------------
	// Fitted into the **picture's** rectangle, uniformly.
	// ---------------------------------------------------------------------
	// This used to map the layer onto the whole view -- `view.width_px / layer_width` -- which is only
	// correct when the picture fills the view.  It does not: the frame is letterboxed into it (see the
	// note in `sync_video_frame`), so on the preview surface the text came out **larger than the frame and
	// outside it**.  Reported from a device as "the subtitle is bigger than the video", which reads as a
	// font-size problem and is really a rectangle problem.
	//
	// Uniform, not per-axis.  The layer is the script's `PlayRes` rendered by libass, so its aspect ratio is
	// the script's, and scaling x and y by different factors changes the shape of every glyph.  The picture
	// is letterboxed for the same reason.
	float dest_x = 0.0f;
	float dest_y = 0.0f;
	float dest_w = static_cast<float>(view.width_px);
	float dest_h = static_cast<float>(view.height_px);
	if (render.video_draw_width > 0 && render.video_draw_height > 0) {
		dest_w = static_cast<float>(render.video_draw_width);
		dest_h = static_cast<float>(render.video_draw_height);
		dest_x = static_cast<float>(render.video_x);
		dest_y = static_cast<float>(render.video_y);
	}

	const float uniform = std::min(dest_w / static_cast<float>(layer_width),
	                               dest_h / static_cast<float>(layer_height));
	const float drawn_w = layer_width * uniform;
	const float drawn_h = layer_height * uniform;
	// Centred inside the picture's rectangle, which is where the script's own centring puts it: libass
	// already positioned the text within the layer, so the layer's box is what gets placed.
	const float origin_x = dest_x + (dest_w - drawn_w) / 2.0f;
	const float origin_y = dest_y + (dest_h - drawn_h) / 2.0f;
	const float scale_x = uniform;
	const float scale_y = uniform;

	// Every other row: the layer is authored at a larger size than the view, so consecutive rows
	// often carry the same coverage, and halving the rows halves the geometry for no visible loss.
	const int32_t row_step = 2;

	for (int32_t y = 0; y < layer_height; y += row_step) {
		int32_t run_start = -1;
		int32_t run_alpha = 0;
		for (int32_t x = 0; x <= layer_width; ++x) {
			int alpha = 0;
			Rgba colour = kStylePrimary;
			if (x < layer_width) {
				const size_t i = (static_cast<size_t>(y) * layer_width + x) * 4;
				alpha = render.subtitle_source[i + 3];
				// The colour is taken as the layer's own, so a styled subtitle keeps its colour.
				colour.r = render.subtitle_source[i + 0] / 255.0f;
				colour.g = render.subtitle_source[i + 1] / 255.0f;
				colour.b = render.subtitle_source[i + 2] / 255.0f;
				colour.a = g_subtitle_geometry_opaque ? 1.0f : (alpha / 255.0f);
			}

			// A run ends when the coverage stops, or when it changes enough to be worth a new quad.
			const bool continues = alpha > 8 && run_start >= 0
			                       && std::abs(alpha - run_alpha) <= 64;
			if (continues) {
				continue;
			}

			if (run_start >= 0) {
				// Close the run that just ended, spanning [run_start, x).
				const float left = origin_x + run_start * scale_x;
				const float right = origin_x + x * scale_x;
				const float top = origin_y + y * scale_y;
				const float bottom = std::min(dest_y + dest_h,
				                              origin_y + (y + row_step) * scale_y);
				if (right > left && bottom > top) {
					Rgba c = colour;
					c.a = run_alpha / 255.0f;
					// `push_rect` takes normalised device coordinates, not pixels, so the run is
					// mapped here -- the same conversion `push_vline` does for the waveform.
					//
					// **The row order is flipped**, and the screenshot is what said so: mapping layer
					// row 0 to NDC y = -1 drew the text upside down ("ssɐqıl woɹɟ olloH").  The layer
					// is authored top-down while NDC y runs bottom-up, so the rows must be mirrored.
					const float ndc_x0 = left / view.width_px * 2.0f - 1.0f;
					const float ndc_x1 = right / view.width_px * 2.0f - 1.0f;
					const float ndc_y_top = 1.0f - top / view.height_px * 2.0f;
					const float ndc_y_bottom = 1.0f - bottom / view.height_px * 2.0f;
					push_rect(render.vertices, ndc_x0, ndc_y_bottom, ndc_x1, ndc_y_top, c);
				}
			}

			if (alpha > 8) {
				run_start = x;
				run_alpha = alpha;
			}
			else {
				run_start = -1;
			}
		}
	}
}

/// right trade, because the point of the layer is to be read.
///
/// `v_tex` spans 0..1 across the quad, so a quad smaller than the viewport samples the whole texture
/// and nothing is cropped.
///
/// The shared vertex shader takes `u_rect`, so this needs no new shader: a centred, uniformly scaled
/// rectangle is just different numbers in the same uniform.
void draw_subtitle_layer(WaveRender &render) {
	// -------------------------------------------------------------------
	// The re-upload that used to sit here has been **removed, and it was a bug**.
	// -------------------------------------------------------------------
	// It was added while testing whether the distance between the upload and the draw mattered, and
	// it uploaded `render.subtitle_source`.  That copy is taken inside `sync_subtitle_layer` **after**
	// the upload decision, so on every frame where the layer was already current the copy belongs to
	// an *older* layer -- while the genuine upload is skipped by design.  Re-uploading it therefore
	// **replaced a correct texture with a stale one every frame**, which is a plausible explanation
	// for a lookup that reads nothing from a texture the readback shows to be full.
	//
	// It is left out rather than kept behind a flag: a debug path that corrupts the thing under test
	// is worse than no debug path.

	// The two guards, reported.  `subtitle_draws` is incremented at the call site, so it proves the
	// *function* ran -- not that it got past these -- and six earlier conclusions rested on that
	// difference without ever checking it.  This one line is what finally showed that every "the
	// draw is running" statement so far had been about a function that returned immediately.
	if (!render.subtitle_program || render.subtitle_texture == 0) {
		OH_LOG_WARN(LOG_APP, "subtitle draw skipped: program %{public}u texture %{public}u",
		            render.subtitle_program, render.subtitle_texture);
		return;
	}
	if (render.subtitle_width <= 0 || render.subtitle_height <= 0) {
		// Not merely reported: named as a failure to keep the layer, because reaching here means the
		// view held a layer that the renderer never took.  Distinguishing "no layer this frame" from
		// "a layer was lost" is the whole point.
		OH_LOG_ERROR(LOG_APP,
		             "subtitle draw skipped: renderer holds no layer (%{public}d x %{public}d) "
		             "although uploaded=%{public}s",
		             render.subtitle_width, render.subtitle_height,
		             render.subtitle_uploaded ? "yes" : "no");
		return;
	}

	// One scale for both axes: the smaller of the two ratios, so the whole layer fits and nothing is
	// distorted.
	const float scale_x =
		static_cast<float>(render.width) / static_cast<float>(render.subtitle_width);
	const float scale_y =
		static_cast<float>(render.height) / static_cast<float>(render.subtitle_height);
	const float scale = scale_x < scale_y ? scale_x : scale_y;

	// As a fraction of the viewport, then converted to normalised device coordinates below.
	const float width_fraction =
		static_cast<float>(render.subtitle_width) * scale / static_cast<float>(render.width);
	const float height_fraction =
		static_cast<float>(render.subtitle_height) * scale / static_cast<float>(render.height);

	const float ndc_width = width_fraction * 2.0f;
	const float ndc_height = height_fraction * 2.0f;
	const float ndc_x = -ndc_width * 0.5f;
	const float ndc_y = -ndc_height * 0.5f;

	const Vertex quad[] = {
		{-1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{ 1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{ 1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{-1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{ 1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
		{-1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
	};

	glUseProgram(render.subtitle_program);
	glUniform4f(render.subtitle_rect, ndc_x, ndc_y, ndc_width, ndc_height);

	// White, so the layer's own colours come through unchanged.  The coverage multiplies it in the
	// fragment shader, where a pixel with no coverage contributes nothing.
	//
	// The temporary `AGI_SUBTITLE_RED` override that used to sit here has been removed: it was added
	// to test whether a `-1` uniform location was silently swallowing the colour, and the sampler
	// report settled that question by printing `color_loc 0`.  Leaving it would be a second way for
	// the colour to change, which is more configurable than this path needs.
	glUniform4f(render.subtitle_color, 1.0f, 1.0f, 1.0f, 1.0f);

	OH_LOG_INFO(LOG_APP,
	            "subtitle draw: program %{public}u rect_loc %{public}d color_loc %{public}d "
	            "tex_loc %{public}d, rect %{public}f %{public}f %{public}f %{public}f",
	            render.subtitle_program, render.subtitle_rect, render.subtitle_color,
	            glGetUniformLocation(render.subtitle_program, "u_texture"), ndc_x, ndc_y, ndc_width,
	            ndc_height);

	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, render.subtitle_texture);
	glUniform1i(glGetUniformLocation(render.subtitle_program, "u_texture"), 0);

	// What the sampler will actually read, asked rather than assumed.
	//
	// Every other fact about this draw is measured -- the texture holds 7073 covered pixels, the
	// quad rasterises, `v_tex` spans 0..1, the program is the textured one -- and the sample still
	// comes back zero.  So the remaining question is what state the *sampler* is in at the moment of
	// the call, which is not the same thing as what was bound a few lines earlier: the video path
	// binds unit 0 too, and GL state is global.
	{
		GLint active_unit = -1;
		GLint bound_tex = -1;
		GLint unit0_tex = -1;
		GLint sampler_value = -1;
		glGetIntegerv(GL_ACTIVE_TEXTURE, &active_unit);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound_tex);
		glActiveTexture(GL_TEXTURE0);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &unit0_tex);
		glActiveTexture(static_cast<GLenum>(active_unit));
		glGetUniformiv(render.subtitle_program,
		               glGetUniformLocation(render.subtitle_program, "u_texture"), &sampler_value);
		OH_LOG_INFO(LOG_APP,
		            "subtitle sampler: active unit 0x%{public}x, bound here %{public}d, unit0 holds "
		            "%{public}d, subtitle texture %{public}u, sampler uniform %{public}d, "
		            "glGetError=0x%{public}x",
		            static_cast<unsigned>(active_unit), bound_tex, unit0_tex,
		            render.subtitle_texture, sampler_value,
		            static_cast<unsigned>(glGetError()));
	}

	// The two handles are compared at the **end of the frame**, not here.
	//
	// A first version of this check called `report_texture_contents` at this point -- in the middle
	// of the draw, before the quad -- which binds a framebuffer and never restores it, sending the
	// subtitle and everything after it to an offscreen target.  That is precisely the mistake
	// documented for this same function earlier in the file, made again in a new caller.
	//
	// The deferred readback at the end of `agi_wave_render_draw` does both jobs: texture contents and
	// handle comparison, after the drawing can no longer be affected.
	render.subtitle_compare_handles = true;

	// Blending on, and the two tests that would silently discard the quad off.
	//
	// **Depth testing is the one that mattered.**  This is a 2D overlay and every vertex carries
	// z = 0, so depth testing can only ever reject it -- and this device's EGL config does carry a
	// depth buffer, so the default depth *function* decides whether the subtitle survives.  It is
	// disabled explicitly rather than assumed off, because "that state is already off" is not
	// something a drawing API promises, and the symptom of getting it wrong is a correct layer, a
	// correct rectangle, no GL error, and nothing on screen.
	//
	// Culling is off for the same class of reason: the quad's winding is an implementation detail of
	// the vertex order, and a flipped one would be culled rather than drawn.
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	// Logged because the geometry cannot be checked from the pixels alone: a squeezed line, a line
	// scaled into invisibility and a line drawn at the wrong place all look "wrong" in a screenshot,
	// and these numbers say which.  The two attempts above were distinguished by exactly this line.
	OH_LOG_DEBUG(LOG_APP,
	             "subtitle draw: layer %{public}d x %{public}d into view %{public}d x %{public}d -> "
	             "scale %{public}f, drawn %{public}f x %{public}f of the viewport",
	             render.subtitle_width, render.subtitle_height, render.width, render.height, scale,
	             width_fraction, height_fraction);

	glBindVertexArray(render.vao);
	glBindBuffer(GL_ARRAY_BUFFER, render.vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STREAM_DRAW);
	glDrawArrays(GL_TRIANGLES, 0, 6);
	glBindVertexArray(0);
}

/// Draw one frame of the whole view.
extern "C" agi_status agi_wave_render_draw(agi_wave_view *view) {
	WaveRender *render = render_of(view);
	if (!render || render->surface == EGL_NO_SURFACE) {
		fail(AGI_ERR_IO, "agi_wave_render_draw: no surface");
		return AGI_ERR_IO;
	}

	std::lock_guard<std::mutex> lock(render->mutex);
	++render->frame_index;

	if (eglMakeCurrent(render->display, render->surface, render->surface, render->context) != EGL_TRUE) {
		fail(AGI_ERR_IO, "agi_wave_render_draw: eglMakeCurrent failed");
		return AGI_ERR_IO;
	}

	glViewport(0, 0, render->width, render->height);
	glClearColor(kBackground.r, kBackground.g, kBackground.b, kBackground.a);
	glClear(GL_COLOR_BUFFER_BIT);

	// The picture first, then everything the timing session reads from: drawn this way round so
	// the waveform and the markers are never obscured by the frame.
	sync_video_frame(*view, *render);
	draw_video_frame(*render);

	// The subtitle layer next: over the picture, under the waveform.  A subtitle is read against
	// the frame it belongs to, so it must be above the video -- but the waveform and the markers are
	// what the user is *working* with, and drawing the text over them would put the one thing being
	// timed on top of the tool doing the timing.
	if (sync_subtitle_layer(*render, view->subtitle_rgba, view->subtitle_width,
	                        view->subtitle_height, view->subtitle_dirty)) {
		view->subtitle_dirty = false;
		OH_LOG_DEBUG(LOG_APP, "subtitle layer uploaded: %{public}d x %{public}d",
		             render->subtitle_width, render->subtitle_height);
	}
	// Both sides of the same frame, printed together.  The last remaining contradiction was that
	// the renderer reported 1280x160 at the end of a frame in which the draw had read 0x0 from the
	// same field -- which is only possible if the two reads are in different frames, or if the view
	// and the renderer disagree.  This line says which, and it costs one line.
	OH_LOG_INFO(LOG_APP,
	            "frame %{public}lld subtitle: view %{public}d x %{public}d (dirty %{public}s) -> "
	            "renderer %{public}d x %{public}d",
	            static_cast<long long>(render->frame_index), view->subtitle_width,
	            view->subtitle_height, view->subtitle_dirty ? "yes" : "no",
	            render->subtitle_width, render->subtitle_height);
	// The two routes are exclusive on purpose: with both drawn in one frame the readback below could
	// not say which of them produced what, and that ambiguity has already cost this work many rounds.
	if (!g_subtitle_geometry)
		draw_subtitle_layer(*render);
	// -------------------------------------------------------------------
	// The in-context probe, placed so that it bisects the frame.
	// -------------------------------------------------------------------
	// It comes after the video path and before the subtitle, which is exactly the boundary that is
	// left: the recipe is proven correct in this context, with this state, when nothing has been
	// drawn yet, and it produces nothing on frame 7.  Running it here answers the question the
	// previous rounds could not -- **does the video path's state break it, or is it something the
	// subtitle draw itself does?**
	//
	// It clears to its own colour (25,25,25) and draws over the framebuffer, so it must never run in
	// normal use and the frame it ruins has to be identifiable from the report itself.
	// -------------------------------------------------------------------
	// **Triggered by a condition, not by a frame number.**
	// -------------------------------------------------------------------
	// An earlier version ran this when `frame_index == g_probe_frame`, which assumed frames grow
	// continuously.  They do not: this renderer draws on demand, so frames 1-6 come from startup and
	// the next frame only arrives after the libass probe submits a layer about a minute later.  That
	// made `probeframe 7` **unreachable**, and an unreachable sample prints nothing -- which is
	// indistinguishable from "the probe ran and found zero".  Two rounds went into reading that
	// blank.
	//
	// The condition is the thing actually wanted: the subtitle texture must exist, because otherwise
	// the measurement is of texture 0.  `probe_done` keeps it to one frame, since it clears the
	// framebuffer and would otherwise become part of what it is measuring.
	// -------------------------------------------------------------------
	// The predicate, printed rather than inferred, and printed **unconditionally**.
	// -------------------------------------------------------------------
	// The probe produced no output for three rounds, and "no output" is exactly the ambiguity this
	// objective forbids: it cannot be told apart from "the probe ran and measured zero".  The first
	// attempt at fixing that printed the predicate *inside* the `g_probe_frame >= 0` test -- so when
	// the frame was never armed, it printed nothing either, which is the same defect one level up.
	//
	// Printing it unconditionally costs one line per frame and answers every question at once:
	// whether the frame was armed at all, what the texture looks like, and whether it already ran.
	OH_LOG_INFO(LOG_APP,
	            "probe-watch: frame %{public}lld, armed=%{public}lld, texture %{public}u at "
	            "%{public}d x %{public}d, done=%{public}s",
	            static_cast<long long>(render->frame_index), static_cast<long long>(g_probe_frame),
	            render->subtitle_texture, render->subtitle_tex_width, render->subtitle_tex_height,
	            render->probe_done ? "yes" : "no");
	// -------------------------------------------------------------------
	// The video probe has its **own** gate, and no frame gate at all.
	// -------------------------------------------------------------------
	// Two separate problems, found one after the other by the automated display-probe step:
	//
	//   1. it sat inside the subtitle's block, so a run whose subtitle arrived late measured no video
	//      at all -- reported as "the video probe never ran", which is what that step is for;
	//   2. once separated it still required `--ps probeframe`, which the step does not pass.
	//
	// The second is the more interesting one.  `probeframe` exists because the **subtitle** probe
	// draws over the framebuffer and can therefore only run once, on a chosen frame.  This probe only
	// reads, leaves nothing behind, and runs exactly once by its own flag.  Requiring the frame number
	// was inherited from the neighbour it used to share a block with, not a requirement of its own.
	//
	// So it runs on the first frame that has a video frame, always.  **A diagnostic that needs no
	// argument is one that cannot be left un-armed.**
	if (!render->video_probe_done && render->video_width > 0
	    && render->video_height > 0 && render->video_opacity > 0.0f) {
		render->video_probe_done = true;
		std::vector<uint8_t> video_pixels(static_cast<size_t>(render->width) * render->height * 4);
		glFinish();
		glReadPixels(0, 0, render->width, render->height, GL_RGBA, GL_UNSIGNED_BYTE,
		             video_pixels.data());
		glFinish();

		// Only inside the rectangle the frame was fitted into, so the waveform's own colours and the
		// panel's gridlines cannot be mistaken for the picture.
		const int32_t left = render->video_x;
		const int32_t top = render->video_y;
		const int32_t right = std::min(render->width, left + render->video_draw_width);
		const int32_t bottom = std::min(render->height, top + render->video_draw_height);

		// A coarse histogram: five bits per channel, which is enough to tell a picture from a flat
		// fill and small enough to stay a fixed-size array.
		bool seen[32 * 32 * 32] = {};
		int distinct = 0;
		int sampled = 0;
		for (int32_t y = top; y < bottom; ++y) {
			for (int32_t x = left; x < right; ++x) {
				const size_t i = (static_cast<size_t>(y) * render->width + x) * 4;
				const int key = ((video_pixels[i + 0] >> 3) << 10)
				                | ((video_pixels[i + 1] >> 3) << 5) | (video_pixels[i + 2] >> 3);
				++sampled;
				if (!seen[key]) {
					seen[key] = true;
					++distinct;
				}
			}
		}
		OH_LOG_INFO(LOG_APP,
		            "video probe: frame %{public}d x %{public}d drawn %{public}d x %{public}d at "
		            "%{public}d,%{public}d, %{public}d pixels sampled, %{public}d distinct colours "
		            "-> %{public}s",
		            render->video_width, render->video_height, render->video_draw_width,
		            render->video_draw_height, left, top, sampled, distinct,
		            distinct > 16 ? "a picture is on screen"
		                          : "THE RECTANGLE IS A FLAT FILL -- the texture read nothing");
	}

	if (g_probe_frame >= 0 && !render->probe_done && render->subtitle_texture != 0
	    && render->subtitle_tex_width > 0 && render->subtitle_tex_height > 0) {
		render->probe_done = true;

		// **Only the guard-protected probe runs here**, and that is deliberate.
		//
		// `agi_gl_probe_here` was called at this point too, and it **stopped the application**:
		// rendering halted at frame 6 and the subtitle layer never arrived, in two separate runs.
		// It creates and destroys an EGL context on the same display, which is survivable during
		// `attachWaveSurface` -- where no window context exists yet -- but not in the middle of a
		// frame, with the renderer's context current.
		//
		// So the in-frame probe is the one that only borrows objects and touches no global state.
		const float ndc_w = 2.0f * (static_cast<float>(render->subtitle_width)
		                            / static_cast<float>(render->width));
		const float ndc_h = 2.0f * (static_cast<float>(render->subtitle_height)
		                            / static_cast<float>(render->height));

		// The control runs first: no draw at all, so the clear colour and the readback are checked
		// before anything is attributed to a draw.
		//
		// **The texture is read back immediately before the draws**, in this same frame, because the
		// two readings that were never comparable are "the texture holds 7073 covered pixels" and
		// "the lookup returns opaque everywhere".  They were taken in different frames, so whichever
		// is wrong was never visible.  Here they are taken a few lines apart on the same object.
		if (render->subtitle_texture != 0 && render->subtitle_tex_width > 0) {
			report_texture_contents(render->subtitle_texture, render->subtitle_tex_width,
			                        render->subtitle_tex_height);
		}

		const float rects[2][4] = {{-ndc_w * 0.5f, -ndc_h * 0.5f, ndc_w, ndc_h},
		                           {-1.0f, -1.0f, 2.0f, 2.0f}};
		const char *labels[2] = {"renderer-rect", "full-viewport"};

		// **The coordinate field, before any sampling.**  A lookup that returns a constant is
		// consistent with two opposite situations -- the texture is empty where it is read, or the
		// coordinates never move -- and they need opposite fixes.  Writing `v_tex` out as colour
		// cannot fail because of the texture, so it answers that directly.
		{
			char *uv = agi_gl_probe_uv(render->vao, render->vbo, -1.0f, -1.0f, 2.0f, 2.0f,
			                           "renderer vao, full viewport");
			if (uv) {
				for (char *line = uv, *next = uv; line && *line; line = next) {
					next = std::strchr(line, '\n');
					if (next)
						*next++ = '\0';
					OH_LOG_INFO(LOG_APP, "uv-probe: %{public}s", line);
				}
				std::free(uv);
			}
		}

		// The single-object swap, first, because it is the one that isolates the texture: the probe's
		// own program and vertex array -- both proven to work -- reading the **renderer's** texture.
		// If this draws, the renderer's texture is fine and the fault is its program or its vertex
		// array; if it does not, the texture is the object that differs, and the readback that says
		// it holds 7073 covered pixels is measuring something the sampler does not see.
		{
			char *report = agi_gl_probe_texture(render->subtitle_texture,
			                                    render->subtitle_tex_width,
			                                    render->subtitle_tex_height, "renderer texture");
			if (report) {
				for (char *line = report, *next = report; line && *line; line = next) {
					next = std::strchr(line, '\n');
					if (next)
						*next++ = '\0';
					OH_LOG_INFO(LOG_APP, "swap-texture: %{public}s", line);
				}
				std::free(report);
			}
		}

		// **The hand-off**, the decisive one: the renderer's own bytes, in a brand new texture,
		// sampled by the probe's program and VAO.  Only the object differs from the failing case,
		// so the outcome names the culprit.
		//
		// The original is sampled **before and after** the copy, and that ordering is the second
		// half of the experiment.  If it also reads zero afterwards, the readback itself emptied
		// it -- a statement about the readback rather than about the texture, and the explanation
		// for why bytes that count 7073 non-zero alphas in memory sample to nothing.
		{
			char *before = agi_gl_probe_texture(render->subtitle_texture,
			                                    render->subtitle_tex_width,
			                                    render->subtitle_tex_height, "original, before copy");
			if (before) {
				for (char *line = before, *next = before; line && *line; line = next) {
					next = std::strchr(line, '\n');
					if (next)
						*next++ = '\0';
					OH_LOG_INFO(LOG_APP, "copy-order: %{public}s", line);
				}
				std::free(before);
			}
		}
		sample_copied_bytes(render->subtitle_texture, render->subtitle_tex_width,
		                    render->subtitle_tex_height);
		{
			char *after = agi_gl_probe_texture(render->subtitle_texture,
			                                   render->subtitle_tex_width,
			                                   render->subtitle_tex_height, "original, after copy");
			if (after) {
				for (char *line = after, *next = after; line && *line; line = next) {
					next = std::strchr(line, '\n');
					if (next)
						*next++ = '\0';
					OH_LOG_INFO(LOG_APP, "copy-order: %{public}s", line);
				}
				std::free(after);
			}
		}

		// The control for that swap, and the one that separates the last two candidates.
		//
		// "The texture is the object that differs" still leaves two explanations: **this texture
		// object** cannot be sampled, or **this size** (1280x160) cannot.  A texture of exactly the
		// same size, holding an opaque white rectangle in the middle and nothing else, tells them
		// apart -- and it is created and uploaded right here, so nothing about the renderer's upload
		// path is involved.
		// -------------------------------------------------------------------
		// The shape pair, with the areas made equal on purpose.
		// -------------------------------------------------------------------
		// The previous round compared a centred square (25% of the area) with a band lower down
		// (~11%) and very nearly concluded "position is the variable".  Those two differ in **both**
		// position and area, so the comparison could not separate them -- the fourth time in this
		// work that an instrument difference was about to be read as a property of the subject.
		//
		// Both rectangles here are 40% x 40% = 16% of the area and differ in nothing but where they
		// sit: one centred, one over the band the text occupies.  Equal areas also mean equal numbers
		// of covered pixels reaching the 64x64 sample, so anti-aliasing and sampling cannot favour one.
		//
		// If the centred one samples and the low one does not, position is real.  If both sample, the
		// earlier "shape effect" was an artifact of unequal areas and that hypothesis is dead.
		{
			const int32_t wide = render->subtitle_tex_width;
			const int32_t tall = render->subtitle_tex_height;
			const struct {
				const char *label;
				int32_t left, top, right, bottom;
			} shapes[] = {
				{"centred 40x40 (16%)", wide * 30 / 100, tall * 30 / 100, wide * 70 / 100, tall * 70 / 100},
				// -------------------------------------------------------------------
				// The instrument check, and it must be read before anything else.
				// -------------------------------------------------------------------
				// Width, left edge and top edge are fixed; only the covered height changes.  The
				// number of covered pixels therefore changes by a factor of two between neighbours
				// and by eight from first to last, so **the four `bright` values must differ and
				// must increase**.  A previous run returned `338` for four of these with areas
				// differing by four times, which is arithmetically impossible and meant the readback
				// was describing an older frame -- so every quantitative comparison through this
				// probe was invalid until `glFinish` was added.
				//
				// If these four are not four different ascending numbers, the probe is still
				// untrustworthy and no other line in this report may be used.
				{"h=8 rows", wide * 30 / 100, tall * 40 / 100, wide * 70 / 100, tall * 40 / 100 + 8},
				{"h=16 rows", wide * 30 / 100, tall * 40 / 100, wide * 70 / 100, tall * 40 / 100 + 16},
				{"h=32 rows", wide * 30 / 100, tall * 40 / 100, wide * 70 / 100, tall * 40 / 100 + 32},
				{"h=64 rows", wide * 30 / 100, tall * 40 / 100, wide * 70 / 100, tall * 40 / 100 + 64},
			};

			for (const auto &s : shapes) {
				std::vector<uint8_t> grid(static_cast<size_t>(wide) * tall * 4, 0);
				for (int32_t y = s.top; y < s.bottom; ++y) {
					for (int32_t x = s.left; x < s.right; ++x) {
						const size_t i = (static_cast<size_t>(y) * wide + x) * 4;
						grid[i + 0] = 255;
						grid[i + 1] = 255;
						grid[i + 2] = 255;
						grid[i + 3] = 255;
					}
				}
				GLuint control = 0;
				glGenTextures(1, &control);
				glActiveTexture(GL_TEXTURE0);
				glBindTexture(GL_TEXTURE_2D, control);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
				glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
				glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, wide, tall, 0, GL_RGBA, GL_UNSIGNED_BYTE,
				             grid.data());
				char *report = agi_gl_probe_texture(control, wide, tall, s.label);
				if (report) {
					for (char *line = report, *next = report; line && *line; line = next) {
						next = std::strchr(line, '\n');
						if (next)
							*next++ = '\0';
						OH_LOG_INFO(LOG_APP, "shape-pair: %{public}s", line);
					}
					std::free(report);
				}
				glDeleteTextures(1, &control);
			}

			// -------------------------------------------------------------------
			// The one that matches the real layer's **shape**, not just its area.
			// -------------------------------------------------------------------
			// Both shapes above are solid rectangles, and both sample.  The real layer is not solid:
			// it is glyph coverage -- many small opaque strokes with transparency between them,
			// concentrated in the same band.  A grid of fine white lines over that band has the same
			// character and roughly the same coverage, so if it also samples, the difference is in
			// the value of the bytes; if it does not, the granularity of the coverage is what the
			// sampler is failing on, and the solid rectangles could never have shown that.
			{
				std::vector<uint8_t> grid(static_cast<size_t>(wide) * tall * 4, 0);
				int covered = 0;
				for (int32_t y = tall * 40 / 100; y < tall * 80 / 100; ++y) {
					for (int32_t x = wide * 30 / 100; x < wide * 70 / 100; ++x) {
						// A fine grid: three pixels on, five off, in both directions.
						if (((x % 8) < 3) && ((y % 8) < 3)) {
							const size_t i = (static_cast<size_t>(y) * wide + x) * 4;
							grid[i + 0] = 255;
							grid[i + 1] = 255;
							grid[i + 2] = 255;
							grid[i + 3] = 255;
							++covered;
						}
					}
				}
				GLuint control = 0;
				glGenTextures(1, &control);
				glActiveTexture(GL_TEXTURE0);
				glBindTexture(GL_TEXTURE_2D, control);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
				glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
				glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, wide, tall, 0, GL_RGBA, GL_UNSIGNED_BYTE,
				             grid.data());
				OH_LOG_INFO(LOG_APP, "shape-pair: grid covers %{public}d pixels", covered);
				char *report = agi_gl_probe_texture(control, wide, tall, "fine grid, same band");
				if (report) {
					for (char *line = report, *next = report; line && *line; line = next) {
						next = std::strchr(line, '\n');
						if (next)
							*next++ = '\0';
						OH_LOG_INFO(LOG_APP, "shape-pair: %{public}s", line);
					}
					std::free(report);
				}
				glDeleteTextures(1, &control);
			}
		}

		{
			const int32_t wide = render->subtitle_tex_width;
			const int32_t tall = render->subtitle_tex_height;
			std::vector<uint8_t> known(static_cast<size_t>(wide) * tall * 4, 0);
			for (int32_t y = tall / 4; y < tall * 3 / 4; ++y) {
				for (int32_t x = wide / 4; x < wide * 3 / 4; ++x) {
					const size_t i = (static_cast<size_t>(y) * wide + x) * 4;
					known[i + 0] = 255;
					known[i + 1] = 255;
					known[i + 2] = 255;
					known[i + 3] = 255;
				}
			}
			GLuint control = 0;
			glGenTextures(1, &control);
			glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, control);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
			glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, wide, tall, 0, GL_RGBA, GL_UNSIGNED_BYTE,
			             known.data());
			char *report = agi_gl_probe_texture(control, wide, tall, "same size, known content");
			if (report) {
				for (char *line = report, *next = report; line && *line; line = next) {
					next = std::strchr(line, '\n');
					if (next)
						*next++ = '\0';
					OH_LOG_INFO(LOG_APP, "swap-texture: %{public}s", line);
				}
				std::free(report);
			}
			glDeleteTextures(1, &control);
		}
		// The last control, and it varies **one** thing from the previous one: the shape of the
		// covered region, set to the band the real layer's text occupies (measured earlier at
		// roughly x 32%..68%, y 55%..85% of a 1280x160 layer).
		//
		// The previous control put a rectangle across the middle and sampled correctly; the real
		// layer does not.  If this one also samples correctly, then the failing texture differs only
		// in its contents -- and since the bytes read back from it contain 7073 non-zero alphas, the
		// difference is in how those particular bytes reach the sampler, not in their presence.
		{
			const int32_t wide = render->subtitle_tex_width;
			const int32_t tall = render->subtitle_tex_height;
			std::vector<uint8_t> band(static_cast<size_t>(wide) * tall * 4, 0);
			const int32_t left = wide * 32 / 100;
			const int32_t right = wide * 68 / 100;
			const int32_t top = tall * 55 / 100;
			const int32_t bottom = tall * 85 / 100;
			for (int32_t y = top; y < bottom; ++y) {
				for (int32_t x = left; x < right; ++x) {
					const size_t i = (static_cast<size_t>(y) * wide + x) * 4;
					band[i + 0] = 255;
					band[i + 1] = 255;
					band[i + 2] = 255;
					band[i + 3] = 255;
				}
			}
			GLuint shape = 0;
			glGenTextures(1, &shape);
			glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, shape);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
			glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, wide, tall, 0, GL_RGBA, GL_UNSIGNED_BYTE,
			             band.data());
			char *report = agi_gl_probe_texture(shape, wide, tall, "text-band shape, known content");
			if (report) {
				for (char *line = report, *next = report; line && *line; line = next) {
					next = std::strchr(line, '\n');
					if (next)
						*next++ = '\0';
					OH_LOG_INFO(LOG_APP, "swap-texture: %{public}s", line);
				}
				std::free(report);
			}
			glDeleteTextures(1, &shape);
		}

		for (int variant = 0; variant < 3; ++variant) {
			const bool control = variant == 0;
			const int index = control ? 0 : variant - 1;
			char *report = agi_gl_probe_with_renderer(
				render->subtitle_program, render->subtitle_texture, render->vao, render->vbo,
				render->subtitle_tex_width, render->subtitle_tex_height, rects[index][0],
				rects[index][1], rects[index][2], rects[index][3], control ? 1 : 0);
			if (report) {
				for (char *line = report, *next = report; line && *line; line = next) {
					next = std::strchr(line, '\n');
					if (next)
						*next++ = '\0';
					OH_LOG_INFO(LOG_APP, "renderer-objects [%{public}s]: %{public}s",
					            control ? "control" : labels[index], line);
				}
				std::free(report);
			}
		}
	}

	++render->subtitle_draws;
	// -------------------------------------------------------------------
	// The subtitle as geometry, measured on its own.
	// -------------------------------------------------------------------
	// It is drawn **after** the waveform here, and drawn alone: the texture path is skipped for this
	// frame so that whatever the readback below reports can only come from these runs.  Sharing a
	// frame with the other path would leave the same ambiguity that has cost this work many rounds.
	//
	// `flush` sends it through the solid program and the vertex array the waveform already uses, so
	// a failure here would be a failure of code with hundreds of passing device checks behind it.
	if (g_subtitle_geometry) {
		// Report what the geometry builder actually produced, before anything is drawn.
		//
		// The texture route produced a long sequence of measurements without ever establishing
		// whether the drawing code had anything to draw.  That mistake is not repeated here: the
		// number of runs, the vertices they produced and the source size are printed, so a zero
		// readback can be attributed to "nothing was built" or "it was built and did not appear"
		// rather than guessed at.
		const size_t before = render->vertices.size();
		build_subtitle_geometry(*render, *view);
		const size_t produced = render->vertices.size() - before;
		OH_LOG_INFO(LOG_APP,
		            "subtitle geometry: source %{public}zu bytes for %{public}d x %{public}d, "
		            "built %{public}zu vertices (%{public}zu quads)",
		            render->subtitle_source.size(), render->subtitle_width,
		            render->subtitle_height, produced, produced / 6);
		flush(*render);
	}

	// -----------------------------------------------------------------------
	// What the framebuffer actually holds, read at the **end of the frame**.
	// -----------------------------------------------------------------------
	// Three earlier attempts read it immediately after the subtitle draw and every one reported
	// zero -- because at that moment the layer had not been submitted yet, so the subtitle branch had
	// nothing to draw.  The numbers were real and answered a question nobody had asked.
	//
	// Read here instead, and only on a frame where the subtitle really was uploaded, so that a zero
	// means "the subtitle was drawn and produced nothing" rather than "there was no subtitle yet".
	// This is the difference between a measurement and a measurement of the right thing.
	if (render->subtitle_uploaded && render->subtitle_width > 0 && render->subtitle_height > 0) {
		std::vector<uint8_t> pixels(static_cast<size_t>(render->width) * render->height * 4);
		glReadPixels(0, 0, render->width, render->height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());

		int bright_all = 0;
		int max_value = 0;
		// `mean` and a darkness count separate "the quad was not drawn" (the background stays at
		// about 27) from "the quad was drawn and its value is zero" (the region goes black).
		// A bright-pixel count alone cannot tell those apart, because both are 0 -- and that
		// ambiguity is exactly what the previous rounds kept tripping over.
		long long total = 0;
		int dark_count = 0;
		for (int y = 0; y < render->height; ++y) {
			for (int x = 0; x < render->width; ++x) {
				const int value = pixels[(static_cast<size_t>(y) * render->width + x) * 4 + 0];
				if (value > max_value)
					max_value = value;
				if (value > 200)
					++bright_all;
				total += value;
				if (value < 10)
					++dark_count;
			}
		}
		const long long samples = static_cast<long long>(render->width) * render->height;
		const int mean_value = samples > 0 ? static_cast<int>(total / samples) : 0;
		OH_LOG_INFO(LOG_APP,
		            "frame %{public}lld: framebuffer (subtitle %{public}d x %{public}d, drawn "
		            "%{public}d times): bright(>200)=%{public}d, max=%{public}d, mean=%{public}d, "
		            "dark(<10)=%{public}d, glGetError=0x%{public}x",
		            static_cast<long long>(render->frame_index), render->subtitle_width,
		            render->subtitle_height, render->subtitle_draws, bright_all, max_value, mean_value,
		            dark_count, static_cast<unsigned>(glGetError()));
	}

	// Three runs of the same code, differing only in the bytes uploaded.  The first two bracket the
	// problem but cannot separate its causes -- a 2x2 white square and the real 1280x160 layer differ
	// in **both** size and content.  The third fills a layer of the real size with a white rectangle
	// and transparent surroundings, both controlled here, so it says which of the two matters.
	if (g_subtitle_mode == kSubtitleModeWhiteTexture) {
		test_known_texture(*render, false);
		test_known_texture(*render, true);
		test_known_texture(*render, false, true);
	}

	// Back to front: spans, gridlines, waveform, markers, cursor.  Each is appended to one
	// vertex list and the whole list is one draw call, so the layering costs nothing.
	build_spans(*render, *view);
	flush(*render);

	build_waveform(*render, *view);
	flush(*render);

	build_seconds(*render, *view);
	build_markers(*render, *view);
	flush(*render);

	if (view->cursor_ms >= 0.0) {
		const double x = px_for(view->cursor_ms, view->start_ms, view->ms_per_pixel);
		if (x >= 0.0 && x < view->width_px)
			push_vline(render->vertices, view->width_px, view->height_px, x,
			           -1.0f, 1.0f, 2.0, kCursor);
		flush(*render);
	}


	if (render->subtitle_pending_readback) {
		// **After everything is drawn, before the swap.**  This is the whole point: the readback
		// binds a framebuffer to attach the texture to, and doing that in the middle of the frame
		report_texture_contents(render->subtitle_texture, render->subtitle_tex_width,
		                        render->subtitle_tex_height);
		render->subtitle_pending_readback = false;
	}

	if (render->subtitle_compare_handles) {
		if (render->subtitle_texture != 0) {
			report_texture_contents(render->subtitle_texture, render->subtitle_tex_width,
			                        render->subtitle_tex_height);
			GLint bound_now = 0;
			glActiveTexture(GL_TEXTURE0);
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound_now);
			if (static_cast<GLuint>(bound_now) != render->subtitle_texture) {
				OH_LOG_ERROR(LOG_APP,
				             "subtitle texture mismatch: unit 0 holds %{public}d but every "
				             "measurement used %{public}u",
				             bound_now, render->subtitle_texture);
			}
		}
		render->subtitle_compare_handles = false;
	}

	if (eglSwapBuffers(render->display, render->surface) != EGL_TRUE) {
		fail(AGI_ERR_IO, "agi_wave_render_draw: eglSwapBuffers failed");
		return AGI_ERR_IO;
	}
	return AGI_OK;
}

// ---------------------------------------------------------------------------
// Surface lifecycle
// ---------------------------------------------------------------------------
// Reached through OH_ArkUI_SurfaceHolder rather than through a native XComponent, and that
// is a deliberate choice rather than a preference.
//
// The older route needs the OH_NativeXComponent behind the ArkTS XComponent, which on this
// API version is not reachable: XComponentController exposes only getXComponentSurfaceId,
// getXComponentContext and the surface rect -- there is no native-component property, and
// the documented `__NATIVE_XCOMPONENT_OBJ__` lookup that older samples use does not exist
// here.  The first version of this file tried it and failed on device with
// "could not reach the native XComponent".
//
// The SurfaceHolder route hands over the surface directly, which is also all the renderer
// actually needs: a window to build an EGL surface from.  It has the useful side effect that
// no global XComponent lookup is required at all.

namespace {

/// Create the renderer state on first use.
///
/// On demand rather than in agi_wave_view_create, because a view exists for most of its life
/// with no surface at all (and, in the CLI build, for all of it).
WaveRender &ensure_render(agi_wave_view *view) {
	if (!view->render)
		view->render = new WaveRender();
	return *static_cast<WaveRender *>(view->render);
}

/// Build the EGL surface, the GL objects and the initial viewport.
///
/// Shared by "created", "changed" and "attach" because all three end up needing the same
/// work, and duplicating it is how the copies drift apart.
///
/// `width`/`height` may be 0 when the caller does not know the size -- the created callback
/// carries no dimensions -- in which case the view's own viewport is used, because ArkTS
/// sets it from the layout.  That ordering matters: the layout callback can fire before the
/// surface exists, so the view may already hold the right size and overriding it with a
/// guess would draw at the wrong scale.
void bring_up_surface(agi_wave_view *view, void *window, int32_t width, int32_t height) {
	if (!view || !window) {
		return;
	}

	int32_t use_width = width;
	int32_t use_height = height;
	if (use_width <= 0 || use_height <= 0) {
		use_width = view->width_px;
		use_height = view->height_px;
	}
	if (use_width <= 0 || use_height <= 0) {
		// Nothing knows the size yet.  Leaving the surface unbuilt is right: a renderer with
		// no viewport would draw a single pixel column, and a later resize brings it up.
		OH_LOG_INFO(LOG_APP, "wave: surface has no size yet; waiting for layout");
		return;
	}

	WaveRender &render = ensure_render(view);

	// A second "created" without an intervening "destroyed" would otherwise leak the first
	// context and its shaders.
	if (render.surface != EGL_NO_SURFACE) {
		agi_wave_view_detach_render(view);
		ensure_render(view);
	}
	WaveRender &target = *static_cast<WaveRender *>(view->render);

	target.window = window;
	target.width = use_width;
	target.height = use_height;

	if (!create_egl(target, window)) {
		OH_LOG_ERROR(LOG_APP, "wave: EGL setup failed; the display will stay blank");
		return;
	}
	if (!create_gl(target)) {
		OH_LOG_ERROR(LOG_APP, "wave: GL setup failed; the display will stay blank");
		return;
	}

	agi_wave_view_set_range(view, agi_wave_view_start_ms(view),
	                        agi_wave_view_ms_per_pixel(view), target.width, target.height);

	OH_LOG_INFO(LOG_APP, "wave: surface %{public}dx%{public}d ready",
	            target.width, target.height);
	agi_wave_render_draw(view);
}

void on_surface_created(OH_ArkUI_SurfaceHolder *holder) {
	agi_wave_view *view = static_cast<agi_wave_view *>(OH_ArkUI_SurfaceHolder_GetUserData(holder));
	if (!view) {
		OH_LOG_ERROR(LOG_APP, "wave: surface created for an unknown holder");
		return;
	}

	// The window comes from the holder; there is no component to ask, which is the trade
	// for not needing the native XComponent at all.
	auto *window = OH_ArkUI_XComponent_GetNativeWindow(holder);
	if (!window) {
		OH_LOG_ERROR(LOG_APP, "wave: the holder reported no native window");
		return;
	}

	// The created callback carries no dimensions, so the size is taken from the window's
	// buffer geometry -- which is already in physical pixels, the space GL works in.
	int32_t width = 0;
	int32_t height = 0;
	if (OH_NativeWindow_NativeWindowHandleOpt(reinterpret_cast<OHNativeWindow *>(window),
	                                          GET_BUFFER_GEOMETRY, &width, &height) != 0) {
		width = 0;
		height = 0;
	}

	OH_LOG_INFO(LOG_APP, "wave: surface created, window geometry %{public}dx%{public}d",
	            width, height);
	bring_up_surface(view, window, width, height);
}

void on_surface_changed(OH_ArkUI_SurfaceHolder *holder, uint64_t width, uint64_t height) {
	agi_wave_view *view = static_cast<agi_wave_view *>(OH_ArkUI_SurfaceHolder_GetUserData(holder));
	if (!view)
		return;

	// A resize re-creates the EGL surface, because the old one is sized for the old window:
	// keeping it would letterbox the waveform after a rotation.
	auto *window = view->render
		? static_cast<WaveRender *>(view->render)->window
		: nullptr;
	if (!window)
		window = OH_ArkUI_XComponent_GetNativeWindow(holder);
	if (!window)
		return;

	bring_up_surface(view, window, static_cast<int32_t>(width), static_cast<int32_t>(height));
}

void on_surface_destroyed(OH_ArkUI_SurfaceHolder *holder) {
	agi_wave_view *view = static_cast<agi_wave_view *>(OH_ArkUI_SurfaceHolder_GetUserData(holder));
	if (!view)
		return;

	// Tear the GL objects down but keep the view: the zoom and scroll the user chose should
	// survive a rotation or a trip to the background.
	agi_wave_view_detach_render(view);
	OH_LOG_INFO(LOG_APP, "wave: surface destroyed");
}

} // namespace

extern "C" agi_status agi_wave_view_attach_surface(agi_wave_view *view, uint64_t surface_id) {
	clear_error();
	if (!view) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_attach_surface: no view");
		return AGI_ERR_INVALID_ARG;
	}
	if (surface_id == 0) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_attach_surface: surface id is zero");
		return AGI_ERR_INVALID_ARG;
	}

	// Already up: the caller retries on a timer, so this has to be idempotent rather than
	// rebuilding the context on every tick.
	auto *existing = view->render ? static_cast<WaveRender *>(view->render) : nullptr;
	if (existing && existing->surface != EGL_NO_SURFACE && existing->surface_id == surface_id) {
		return AGI_OK;
	}

	OHNativeWindow *native_window = nullptr;
	if (OH_NativeWindow_CreateNativeWindowFromSurfaceId(surface_id, &native_window) != 0 ||
	    !native_window) {
		// The normal state before the surface exists.  Reported as IO rather than internal
		// because the caller is expected to retry, not to treat it as a bug.
		fail(AGI_ERR_IO, "agi_wave_view_attach_surface: the surface is not ready yet");
		return AGI_ERR_IO;
	}
	void *window = native_window;

	// The layout size wins, and the buffer geometry is only the fallback.
	//
	// That ordering is counter-intuitive -- the buffer geometry is the surface's own answer --
	// but measured on the emulator it is *transposed*: a 1084x120 vp strip reported
	// 228x2060, i.e. its width equalled the strip's height.  Using it drew the waveform into
	// a tall thin column with the wrong aspect ratio.  The layout callbacks report the
	// geometry the user actually sees, so they lead.
	int32_t buffer_width = 0;
	int32_t buffer_height = 0;
	const bool have_geometry =
		OH_NativeWindow_NativeWindowHandleOpt(native_window, GET_BUFFER_GEOMETRY, &buffer_width,
	                                          &buffer_height) == 0;

	WaveRender &render = ensure_render(view);
	render.surface_id = surface_id;

	if (!create_egl(render, window)) {
		OH_LOG_ERROR(LOG_APP, "wave: EGL setup failed for the surface window");
		fail(AGI_ERR_IO, "agi_wave_view_attach_surface: EGL setup failed");
		return AGI_ERR_IO;
	}
	if (!create_gl(render)) {
		OH_LOG_ERROR(LOG_APP, "wave: GL setup failed for the surface window");
		fail(AGI_ERR_IO, "agi_wave_view_attach_surface: GL setup failed");
		return AGI_ERR_IO;
	}

	// A view that has been laid out reports more than the 1x1 placeholder; anything at or
	// below that means layout has not run and the buffer geometry, transposed or not, is
	// still a better guess than one pixel.
	const bool laid_out = view->width_px > 1 && view->height_px > 1;
	const int32_t use_width = laid_out ? view->width_px
	                                   : (have_geometry && buffer_width > 0 ? buffer_width : 1);
	const int32_t use_height = laid_out ? view->height_px
	                                    : (have_geometry && buffer_height > 0 ? buffer_height : 1);
	render.width = use_width;
	render.height = use_height;

	if (use_width > 0 && use_height > 0) {
		agi_wave_view_set_range(view, agi_wave_view_start_ms(view),
		                        agi_wave_view_ms_per_pixel(view), use_width, use_height);
	}

	OH_LOG_INFO(LOG_APP,
	            "wave: surface %{public}dx%{public}d (view %{public}dx%{public}d, "
	            "buffer %{public}dx%{public}d)",
	            use_width, use_height, view->width_px, view->height_px, buffer_width,
	            buffer_height);
	agi_wave_render_draw(view);
	return AGI_OK;
}

extern "C" agi_status agi_wave_view_attach_xcomponent(agi_wave_view *view, void *surface_holder) {
	clear_error();
	if (!view || !surface_holder) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_attach_xcomponent: null argument");
		return AGI_ERR_INVALID_ARG;
	}

	auto *holder = static_cast<OH_ArkUI_SurfaceHolder *>(surface_holder);

	// The view is the callback's route back to itself.  Stored on the holder rather than in
	// a global registry so two displays cannot fight over one surface, and so nothing needs
	// cleaning up if the caller attaches twice.
	if (OH_ArkUI_SurfaceHolder_SetUserData(holder, view) != 0) {
		fail(AGI_ERR_INTERNAL, "agi_wave_view_attach_xcomponent: SetUserData failed");
		return AGI_ERR_INTERNAL;
	}

	// Both the callback object and the callbacks it holds must outlive the registration, so
	// they are function-local statics: the framework keeps the pointers.
	static OH_ArkUI_SurfaceCallback *callbacks = nullptr;
	if (!callbacks) {
		callbacks = OH_ArkUI_SurfaceCallback_Create();
		if (!callbacks) {
			fail(AGI_ERR_INTERNAL, "agi_wave_view_attach_xcomponent: no callback object");
			return AGI_ERR_INTERNAL;
		}
		OH_ArkUI_SurfaceCallback_SetSurfaceCreatedEvent(callbacks, on_surface_created);
		OH_ArkUI_SurfaceCallback_SetSurfaceChangedEvent(callbacks, on_surface_changed);
		OH_ArkUI_SurfaceCallback_SetSurfaceDestroyedEvent(callbacks, on_surface_destroyed);
	}

	if (OH_ArkUI_SurfaceHolder_AddSurfaceCallback(holder, callbacks) != 0) {
		fail(AGI_ERR_INTERNAL, "agi_wave_view_attach_xcomponent: AddSurfaceCallback failed");
		return AGI_ERR_INTERNAL;
	}

	// ArkTS attaches from `onLoad`, which fires *after* the surface exists -- so the
	// "created" callback has already been missed and waiting for the next one would leave
	// the display blank until a rotation.  The holder's window is available immediately, so
	// the surface is brought up here as well; bringing it up twice is harmless because
	// bring_up_surface tears down any previous context first.
	auto *window = OH_ArkUI_XComponent_GetNativeWindow(holder);
	if (window) {
		int32_t width = view->width_px;
		int32_t height = view->height_px;
		if (width <= 0 || height <= 0) {
			int32_t buffer_width = 0;
			int32_t buffer_height = 0;
			if (OH_NativeWindow_NativeWindowHandleOpt(
			        reinterpret_cast<OHNativeWindow *>(window), GET_BUFFER_GEOMETRY,
			        &buffer_width, &buffer_height) == 0) {
				width = buffer_width;
				height = buffer_height;
			}
		}
		bring_up_surface(view, window, width, height);
	} else {
		// Normal when ArkTS attaches before the surface exists; the created callback will
		// bring it up instead.
		OH_LOG_INFO(LOG_APP, "wave: holder attached, waiting for its surface");
	}

	OH_LOG_INFO(LOG_APP, "wave: surface holder attached");
	return AGI_OK;
}

