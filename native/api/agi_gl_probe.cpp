// Aegisub on OHOS -- a minimal GL texture test, standing entirely on its own.
//
// ## Why this exists
//
// The subtitle layer has been chased inside the application for many rounds, and every observable
// input now measures correct:
//
//   * the CPU bytes hold 7073 non-zero alpha with a fully transparent first pixel;
//   * `report_texture_contents` reads the same 7073 back out of the texture through an FBO;
//   * the quad rasterises and `v_tex` spans 0..1 (the UV variant draws a correct gradient);
//   * the sampler points at unit 0, unit 0 holds that texture, and `glGetError` is zero.
//
// ...and `texture(u_texture, v_tex)` still returns a constant.  At that point the remaining
// explanations are either about the driver or about some state the application sets that this code
// does not know about -- and neither can be settled from inside the renderer, because the renderer
// is the thing under suspicion.
//
// So this file builds the smallest possible version of the same operation: an EGL context, one
// texture holding a checkerboard, one program that samples it, one quad, and a readback.  It shares
// no code with the waveform renderer and includes no libass.
//
// The result is a clean split:
//   * checkerboard appears -> the driver is fine, and something in the application's GL state is
//     responsible (so the search moves there, with a working reference to compare against);
//   * a constant appears  -> the driver (or this device's GLES implementation) does not sample the
//     way every other measurement says it should, which is a different problem with a different
//     answer.
//
// It runs in the application process on purpose: that is where the failing sampler lives, and a
// result from anywhere else would not be about the same implementation.

#include "agi_gl_probe.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

const char *kVertex = R"glsl(#version 300 es
layout(location = 0) in vec2 a_pos;
out vec2 v_tex;
void main() {
	v_tex = (a_pos + 1.0) * 0.5;
	gl_Position = vec4(a_pos, 0.0, 1.0);
}
)glsl";

/// The whole shader: sample and write.  No uniform, no branch, no multiply -- so a constant result
/// cannot be blamed on anything this code does after the lookup.
const char *kFragment = R"glsl(#version 300 es
precision mediump float;
uniform sampler2D u_texture;
in vec2 v_tex;
out vec4 o_color;
void main() {
	o_color = texture(u_texture, v_tex);
}
)glsl";

/// Write the texture coordinates out as colour, ignoring the texture entirely.
///
/// This answers a question none of the sampling measurements can: **what part of the texture is the
/// quad actually reading?**  A lookup that returns a constant is consistent with two very different
/// situations -- the texture holds nothing where it is being read, or the coordinates never move --
/// and they need opposite fixes.  Here `v_tex` is written straight to the framebuffer, so the result
/// is a picture of the coordinate field: a gradient means the coordinates span the texture, and a
/// single flat colour means they do not, whatever the texture holds.
const char *kUvProbeFragment = R"glsl(#version 300 es
precision mediump float;
in vec2 v_tex;
out vec4 o_color;
void main() {
	o_color = vec4(v_tex.x, v_tex.y, 0.0, 1.0);
}
)glsl";

GLuint compile(GLenum type, const char *source, std::string &log) {
	GLuint shader = glCreateShader(type);
	glShaderSource(shader, 1, &source, nullptr);
	glCompileShader(shader);
	GLint ok = GL_FALSE;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
	if (ok != GL_TRUE) {
		char message[512] = {};
		glGetShaderInfoLog(shader, sizeof(message) - 1, nullptr, message);
		log = message;
		glDeleteShader(shader);
		return 0;
	}
	return shader;
}

GLuint link(const char *vertex, const char *fragment, std::string &log) {
	GLuint vs = compile(GL_VERTEX_SHADER, vertex, log);
	if (!vs)
		return 0;
	GLuint fs = compile(GL_FRAGMENT_SHADER, fragment, log);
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
		char message[512] = {};
		glGetProgramInfoLog(program, sizeof(message) - 1, nullptr, message);
		log = message;
		glDeleteProgram(program);
		return 0;
	}
	return program;
}

} // namespace

/// The application's vertex stage, copied: position to normalised device coordinates, texture
/// coordinates derived from it.  Copied rather than shared, so that a change here cannot silently
/// change what is being compared.
const char *kSubtitleLikeVertex = R"glsl(#version 300 es
layout(location = 0) in vec2 a_pos;
uniform vec4 u_rect;
out vec2 v_tex;
void main() {
	v_tex = vec2((a_pos.x + 1.0) * 0.5, 1.0 - (a_pos.y + 1.0) * 0.5);
	gl_Position = vec4(u_rect.xy + a_pos * u_rect.zw, 0.0, 1.0);
}
)glsl";

/// The application's fragment stage, copied: coverage from the alpha channel multiplied into the
/// colour, which is what makes a fully transparent layer contribute nothing.
const char *kSubtitleLikeFragment = R"glsl(#version 300 es
precision mediump float;
uniform sampler2D u_texture;
uniform vec4 u_color;
in vec2 v_tex;
out vec4 o_color;
void main() {
	float coverage = texture(u_texture, v_tex).a;
	o_color = vec4(u_color.rgb, u_color.a * coverage);
}
)glsl";

char *agi_gl_probe_report(void) {
	std::string report;

	// --- an EGL context of our own, on a pbuffer -----------------------------
	// A pbuffer rather than the window's surface: this must not disturb what is on screen, and it
	// must be able to run regardless of whether the XComponent has come up.
	EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
#define PROBE_FAIL(message)                          \
	do {                                             \
		std::string text = message;                  \
		char *out = static_cast<char *>(std::malloc(text.size() + 1)); \
		if (out) {                                   \
			std::memcpy(out, text.c_str(), text.size() + 1); \
		}                                            \
		return out;                                  \
	} while (false)

	if (display == EGL_NO_DISPLAY)
		PROBE_FAIL("FAIL: no EGL display\n");
	if (eglInitialize(display, nullptr, nullptr) != EGL_TRUE)
		PROBE_FAIL("FAIL: eglInitialize\n");

	const EGLint config_attributes[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
	                                    EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
	                                    EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
	                                    EGL_ALPHA_SIZE, 8, EGL_NONE};
	EGLConfig config = nullptr;
	EGLint config_count = 0;
	if (eglChooseConfig(display, config_attributes, &config, 1, &config_count) != EGL_TRUE
	    || config_count == 0) {
		PROBE_FAIL("FAIL: no EGL config with an alpha channel\n");
	}

	const EGLint surface_attributes[] = {EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE};
	EGLSurface surface = eglCreatePbufferSurface(display, config, surface_attributes);
	if (surface == EGL_NO_SURFACE)
		PROBE_FAIL("FAIL: eglCreatePbufferSurface\n");

	const EGLint context_attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
	EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
	if (context == EGL_NO_CONTEXT)
		PROBE_FAIL("FAIL: eglCreateContext\n");
	if (eglMakeCurrent(display, surface, surface, context) != EGL_TRUE)
		PROBE_FAIL("FAIL: eglMakeCurrent\n");

	report += "context: OK\n";
	report += "GL_VERSION:  " + std::string(reinterpret_cast<const char *>(glGetString(GL_VERSION)))
	          + "\n";
	report += "GL_RENDERER: " + std::string(reinterpret_cast<const char *>(glGetString(GL_RENDERER)))
	          + "\n";

	// --- a checkerboard whose every pixel is known ---------------------------
	// 8x8, alternating opaque red and fully transparent.  If the lookup works, the readback must
	// contain both -- a constant of either would be visible immediately, and no text or alpha
	// convention is involved.
	const int size = 8;
	std::vector<uint8_t> checker(static_cast<size_t>(size) * size * 4, 0);
	for (int y = 0; y < size; ++y) {
		for (int x = 0; x < size; ++x) {
			const size_t i = (static_cast<size_t>(y) * size + x) * 4;
			const bool on = ((x + y) % 2) == 0;
			checker[i + 0] = on ? 255 : 0;
			checker[i + 1] = 0;
			checker[i + 2] = 0;
			checker[i + 3] = on ? 255 : 0;
		}
	}

	GLuint texture = 0;
	glGenTextures(1, &texture);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE,
	             checker.data());
	report += "upload glGetError=0x" + std::to_string(glGetError()) + "\n";

	// Read the texture straight back, through an FBO -- the same trick the renderer uses, here as a
	// control: if this says the checkerboard is present and the shader says otherwise, the two
	// disagree inside one context with no application code involved.
	{
		GLuint fbo = 0;
		glGenFramebuffers(1, &fbo);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
		report += "fbo complete: "
		          + std::string(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE
		                            ? "yes"
		                            : "NO")
		          + "\n";
		std::vector<uint8_t> back(static_cast<size_t>(size) * size * 4, 0);
		glReadPixels(0, 0, size, size, GL_RGBA, GL_UNSIGNED_BYTE, back.data());
		int alpha_nonzero = 0;
		int alpha_max = 0;
		for (size_t i = 3; i < back.size(); i += 4) {
			if (back[i] != 0)
				++alpha_nonzero;
			if (back[i] > alpha_max)
				alpha_max = back[i];
		}
		report += "texture readback: non-zero alpha " + std::to_string(alpha_nonzero)
		          + " of " + std::to_string(size * size) + ", max alpha "
		          + std::to_string(alpha_max) + "\n";
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		glDeleteFramebuffers(1, &fbo);
	}

	// --- sample it, and read the framebuffer ---------------------------------
	std::string log;
	GLuint program = link(kVertex, kFragment, log);
	if (!program) {
		report += "FAIL: link: " + log + "\n";
		char *out = static_cast<char *>(std::malloc(report.size() + 1));
		if (out)
			std::memcpy(out, report.c_str(), report.size() + 1);
		return out;
	}

	const float quad[] = {-1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f,
	                      -1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f};
	GLuint vao = 0;
	GLuint vbo = 0;
	glGenVertexArrays(1, &vao);
	glGenBuffers(1, &vbo);
	glBindVertexArray(vao);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 2, nullptr);

	glViewport(0, 0, 64, 64);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glDisable(GL_BLEND);
	glDisable(GL_DEPTH_TEST);
	glUseProgram(program);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glUniform1i(glGetUniformLocation(program, "u_texture"), 0);
	glDrawArrays(GL_TRIANGLES, 0, 6);

	std::vector<uint8_t> pixels(64 * 64 * 4, 0);
	glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());

	int red = 0;
	int non_red = 0;
	std::string first_text;
	for (int i = 0; i < 64 * 64; ++i) {
		const int r = pixels[i * 4 + 0];
		if (r > 200)
			++red;
		else
			++non_red;
	}
	// A line of the readback, so a constant is visible as a constant.
	char line[200];
	std::snprintf(line, sizeof(line), "first 16 pixels (r,g,b,a): ");
	first_text = line;
	for (int i = 0; i < 16; ++i) {
		std::snprintf(line, sizeof(line), "%d,%d,%d,%d ", pixels[i * 4 + 0], pixels[i * 4 + 1],
		              pixels[i * 4 + 2], pixels[i * 4 + 3]);
		first_text += line;
	}
	report += "sample: red>200 = " + std::to_string(red) + ", else = " + std::to_string(non_red)
	          + " of 4096\n";
	report += std::string("sample: ") + first_text + "\n";
	report += "VERDICT: "
	          + std::string(red > 0 && non_red > 0
	                            ? "the driver samples a texture correctly here"
	                            : "THE LOOKUP RETURNED A CONSTANT with no application code involved")
	          + "\n";

	// -------------------------------------------------------------------
	// Second run: the application's exact recipe, in this context.
	// -------------------------------------------------------------------
	// The first run proves the driver samples a plain texture.  This one adds the three things the
	// application does that the first run does not -- a 1280x160 texture rather than 8x8, the
	// application's own fragment shader (`.a` multiplied into `u_color`), and alpha blending enabled
	// -- over a layer that is opaque only in a central rectangle.
	//
	// The point is the split.  If this also comes out right, the recipe is sound and the fault is
	// something the renderer sets outside it; if this fails, the recipe itself is the problem, and
	// its three ingredients can then be removed one at a time until it works.
	{
		const int32_t wide = 1280;
		const int32_t tall = 160;
		std::vector<uint8_t> layer(static_cast<size_t>(wide) * tall * 4, 0);
		for (int32_t y = 40; y < 120; ++y) {
			for (int32_t x = 320; x < 960; ++x) {
				const size_t i = (static_cast<size_t>(y) * wide + x) * 4;
				layer[i + 0] = 255;
				layer[i + 1] = 255;
				layer[i + 2] = 255;
				layer[i + 3] = 255;
			}
		}

		GLuint layer_texture = 0;
		glGenTextures(1, &layer_texture);
		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, layer_texture);
		// The application's own parameters, including linear filtering and the explicit levels.
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
		glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, wide, tall, 0, GL_RGBA, GL_UNSIGNED_BYTE,
		             layer.data());
		report += "recipe upload glGetError=0x" + std::to_string(glGetError()) + "\n";

		std::string layer_log;
		GLuint layer_program = link(kSubtitleLikeVertex, kSubtitleLikeFragment, layer_log);
		if (!layer_program) {
			report += "recipe: FAIL to link: " + layer_log + "\n";
		}
		else {
			glViewport(0, 0, 64, 64);
			glClearColor(0.1f, 0.1f, 0.1f, 1.0f);
			glClear(GL_COLOR_BUFFER_BIT);
			// The application's blend state: this is what turns a zero-coverage sample into no
			// visible change at all.
			glDisable(GL_DEPTH_TEST);
			glDisable(GL_CULL_FACE);
			glEnable(GL_BLEND);
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

			// -------------------------------------------------------------------
			// The renderer's prefix: blending has already been running for a while.
			// -------------------------------------------------------------------
			// The recipe alone works (previous run), so what is left is the *history* it runs after.
			// In the application, the subtitle is drawn after the video path and after several
			// hundred blended primitives, and `GL_ONE_MINUS_SRC_ALPHA` multiplies the destination
			// alpha every time.  A destination alpha that has decayed to 0 makes any source with
			// alpha 0 leave the colour buffer untouched -- which is precisely the "the quad was
			// drawn and nothing changed" reading the renderer produced.
			//
			// A translucent full-viewport quad, drawn repeatedly, is the smallest thing that
			// reproduces that history without involving the video path.
			{
				const float cover[] = {-1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f,
				                       -1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f};
				GLuint cover_vao = 0;
				GLuint cover_vbo = 0;
				glGenVertexArrays(1, &cover_vao);
				glGenBuffers(1, &cover_vbo);
				glBindVertexArray(cover_vao);
				glBindBuffer(GL_ARRAY_BUFFER, cover_vbo);
				glBufferData(GL_ARRAY_BUFFER, sizeof(cover), cover, GL_STATIC_DRAW);
				glEnableVertexAttribArray(0);
				glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 2, nullptr);
				// The application's own "solid" program shades with per-vertex colour and blends;
				// 32 repetitions at half alpha is enough for destination alpha to decay from 255
				// to about 1 in exact arithmetic, without needing hundreds of draws.
				for (int i = 0; i < 32; ++i) {
					glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
					// Reuse the layer program with `u_color` at half alpha and a 1x1 opaque
					// texture region: any blend that reduces destination alpha will do.
					glUniform4f(glGetUniformLocation(layer_program, "u_color"), 0.1f, 0.1f, 0.1f,
					            0.5f);
					glDrawArrays(GL_TRIANGLES, 0, 6);
				}
				glUniform4f(glGetUniformLocation(layer_program, "u_color"), 1.0f, 1.0f, 1.0f, 1.0f);
				glDeleteBuffers(1, &cover_vbo);
				glDeleteVertexArrays(1, &cover_vao);
			}

			glUseProgram(layer_program);
			glUniform4f(glGetUniformLocation(layer_program, "u_rect"), -1.0f, -1.0f, 2.0f, 2.0f);
			glUniform4f(glGetUniformLocation(layer_program, "u_color"), 1.0f, 1.0f, 1.0f, 1.0f);
			glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, layer_texture);
			glUniform1i(glGetUniformLocation(layer_program, "u_texture"), 0);

			const float full_quad[] = {-1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f,
			                           -1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f};
			GLuint layer_vao = 0;
			GLuint layer_vbo = 0;
			glGenVertexArrays(1, &layer_vao);
			glGenBuffers(1, &layer_vbo);
			glBindVertexArray(layer_vao);
			glBindBuffer(GL_ARRAY_BUFFER, layer_vbo);
			glBufferData(GL_ARRAY_BUFFER, sizeof(full_quad), full_quad, GL_STATIC_DRAW);
			glEnableVertexAttribArray(0);
			glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 2, nullptr);
			glDrawArrays(GL_TRIANGLES, 0, 6);
			glBindVertexArray(0);

			std::vector<uint8_t> out(64 * 64 * 4, 0);
			glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
			int bright = 0;
			int dark = 0;
			long long total = 0;
			for (int i = 0; i < 64 * 64; ++i) {
				const int v = out[i * 4 + 0];
				if (v > 200)
					++bright;
				if (v < 40)
					++dark;
				total += v;
			}
			const int mean = static_cast<int>(total / (64 * 64));
			report += "recipe: bright=" + std::to_string(bright) + ", dark=" + std::to_string(dark)
			          + ", mean=" + std::to_string(mean) + " of 4096\n";
			// The white rectangle covers a quarter of the layer's area, so a working recipe gives
			// roughly 1024 bright and the rest at the clear colour.  The two counts together are
			// what matters: a constant result leaves every pixel at one value, so one of them is
			// zero -- exactly the ambiguity the renderer's own readback could not resolve.
			report += "recipe VERDICT: "
			          + std::string(bright > 0 && dark > 0
			                            ? "the application's recipe works in this context"
			                            : "THE RECIPE ITSELF FAILS with no renderer state involved")
			          + "\n";

			glDeleteProgram(layer_program);
			glDeleteBuffers(1, &layer_vbo);
			glDeleteVertexArrays(1, &layer_vao);
		}
		glDeleteTextures(1, &layer_texture);
	}

	// -------------------------------------------------------------------
	// Handing the display back, which is not optional.
	// -------------------------------------------------------------------
	// This function makes a context current on the display the application is also using.  A
	// refactor of this file dropped the following four calls, and the result was that the
	// application **exited immediately after the probe ran**: the probe returned, leaving the
	// display with no current context, and the renderer's own `eglSwapBuffers` then failed.
	//
	// The lesson is in the symptom rather than the fix: a diagnostic that changes global state must
	// restore it on **every** exit path, and the one that was missing was the ordinary, successful
	// one -- the failure paths still returned early, so only the happy path leaked.
	eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglDestroyContext(display, context);
	eglDestroySurface(display, surface);
	eglTerminate(display);

	char *out = static_cast<char *>(std::malloc(report.size() + 1));
	if (out)
		std::memcpy(out, report.c_str(), report.size() + 1);
	return out;
}

/// Run the same two tests against **whatever context is already current**.
///
/// The whole point is the context.  The standalone probe builds its own on a pbuffer and both tests
/// pass there, so the recipe is sound; the renderer draws into a window surface and the same recipe
/// produces nothing.  The one variable never held constant is therefore the context itself, and this
/// entry point is what varies it: called with the renderer's context current, it runs the identical
/// code and reports whether the recipe survives the change of surface.
///
/// It deliberately does not create a context or a surface -- it uses what the caller has made
/// current, so that nothing about the setup differs except what is being tested.
/// Set by the ArkTS side through the launch parameter, read here because the renderer has no access
/// to that state.
static bool g_probe_here_requested = false;

extern "C" void agi_gl_probe_set_requested(int32_t on) {
	g_probe_here_requested = on != 0;
}

extern "C" int32_t agi_gl_probe_requested(void) {
	return g_probe_here_requested ? 1 : 0;
}

char *agi_gl_probe_here(void) {
	std::string report;

	const char *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
	const char *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
	report += "in-context GL_VERSION:  " + std::string(version ? version : "(null)") + "\n";
	report += "in-context GL_RENDERER: " + std::string(renderer ? renderer : "(null)") + "\n";

	// A viewport and a clear colour of this code's own choosing, so a failure cannot be blamed on
	// whatever the renderer had set.
	GLint previous_viewport[4] = {};
	glGetIntegerv(GL_VIEWPORT, previous_viewport);
	glViewport(0, 0, 64, 64);
	glClearColor(0.1f, 0.1f, 0.1f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	// The layer, identical to the standalone probe's second test.
	const int32_t wide = 1280;
	const int32_t tall = 160;
	std::vector<uint8_t> layer(static_cast<size_t>(wide) * tall * 4, 0);
	for (int32_t y = 40; y < 120; ++y) {
		for (int32_t x = 320; x < 960; ++x) {
			const size_t i = (static_cast<size_t>(y) * wide + x) * 4;
			layer[i + 0] = 255;
			layer[i + 1] = 255;
			layer[i + 2] = 255;
			layer[i + 3] = 255;
		}
	}

	GLuint texture = 0;
	glGenTextures(1, &texture);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, wide, tall, 0, GL_RGBA, GL_UNSIGNED_BYTE,
	             layer.data());
	report += "in-context upload glGetError=0x" + std::to_string(glGetError()) + "\n";

	std::string log;
	GLuint program = link(kSubtitleLikeVertex, kSubtitleLikeFragment, log);
	if (!program) {
		report += "in-context FAIL to link: " + log + "\n";
		glViewport(previous_viewport[0], previous_viewport[1], previous_viewport[2],
		           previous_viewport[3]);
		char *failed = static_cast<char *>(std::malloc(report.size() + 1));
		if (failed)
			std::memcpy(failed, report.c_str(), report.size() + 1);
		return failed;
	}

	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glUseProgram(program);
	glUniform4f(glGetUniformLocation(program, "u_rect"), -1.0f, -1.0f, 2.0f, 2.0f);
	glUniform4f(glGetUniformLocation(program, "u_color"), 1.0f, 1.0f, 1.0f, 1.0f);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glUniform1i(glGetUniformLocation(program, "u_texture"), 0);

	const float quad[] = {-1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f,
	                      -1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f};
	GLuint vao = 0;
	GLuint vbo = 0;
	glGenVertexArrays(1, &vao);
	glGenBuffers(1, &vbo);
	glBindVertexArray(vao);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STREAM_DRAW);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 2, nullptr);
	glDrawArrays(GL_TRIANGLES, 0, 6);
	glBindVertexArray(0);

	std::vector<uint8_t> pixels(64 * 64 * 4, 0);
	glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
	int bright = 0;
	int dark = 0;
	for (int i = 0; i < 64 * 64; ++i) {
		const int v = pixels[i * 4 + 0];
		if (v > 200)
			++bright;
		if (v < 40)
			++dark;
	}
	// The pixel at the centre, where the white rectangle is, and one at a corner, where the layer is
	// transparent -- printed so a constant result shows which way it is constant.
	const size_t centre = (32 * 64 + 32) * 4;
	const size_t corner = 0;
	report += "in-context bright=" + std::to_string(bright) + ", dark=" + std::to_string(dark)
	          + " of 4096\n";
	report += "in-context centre rgba " + std::to_string(pixels[centre + 0]) + ","
	          + std::to_string(pixels[centre + 1]) + "," + std::to_string(pixels[centre + 2]) + ","
	          + std::to_string(pixels[centre + 3]) + "; corner rgba "
	          + std::to_string(pixels[corner + 0]) + "," + std::to_string(pixels[corner + 1]) + ","
	          + std::to_string(pixels[corner + 2]) + "," + std::to_string(pixels[corner + 3])
	          + "\n";
	report += "in-context VERDICT: "
	          + std::string(bright > 0 && dark > 0
	                            ? "the recipe works in the renderer's own context too"
	                            : "THE RECIPE FAILS IN THE WINDOW CONTEXT -- the surface is the variable")
	          + "\n";

	glDeleteProgram(program);
	glDeleteBuffers(1, &vbo);
	glDeleteVertexArrays(1, &vao);
	glDeleteTextures(1, &texture);
	glViewport(previous_viewport[0], previous_viewport[1], previous_viewport[2],
	           previous_viewport[3]);

	char *out = static_cast<char *>(std::malloc(report.size() + 1));
	if (out)
		std::memcpy(out, report.c_str(), report.size() + 1);
	return out;
}

// Sample an **external** texture with the probe's own program and vertex array.
//
// This is the first of the three single-object swaps.  The probe is proven to draw its own
// 1280x160 layer correctly, and the renderer is proven not to draw its own texture correctly, with
// identical geometry, rectangle and blend state in the same frame and the same context.  Holding
// the program and the vertex array fixed at the probe's -- which work -- and varying only the
// texture says whether the texture is the object that differs.
//
// `label` names the source in the report so a run that samples several textures can be read without
// guessing which line belongs to which.
/// Draw the coordinate field instead of sampling, and report what it looks like.
///
/// The companion to `agi_gl_probe_texture`: same geometry, same rectangle, same vertex shader -- but
/// a fragment stage that writes `v_tex` out as colour.  It cannot fail because of the texture, so it
/// separates "the lookup read an empty region" from "the coordinates are degenerate".
///
/// The report gives the corners and the spread, because a coordinate field is easy to judge from its
/// extremes: a working one runs from about 0 to about 1 across the quad.
char *agi_gl_probe_uv(uint32_t vao, uint32_t vbo, float rect_x, float rect_y, float rect_width,
                      float rect_height, const char *label) {
	std::string report;

	if (vao == 0 || vbo == 0) {
		report += "probe-uv [" + std::string(label ? label : "?")
		          + "] NOT READY: no vertex array (vao " + std::to_string(vao) + ", vbo "
		          + std::to_string(vbo) + "), so there is no coordinate field to read\n";
		char *out = static_cast<char *>(std::malloc(report.size() + 1));
		if (out)
			std::memcpy(out, report.c_str(), report.size() + 1);
		return out;
	}

	std::string log;
	GLuint program = link(kSubtitleLikeVertex, kUvProbeFragment, log);
	if (!program) {
		report += "probe-uv FAIL to link: " + log + "\n";
		char *out = static_cast<char *>(std::malloc(report.size() + 1));
		if (out)
			std::memcpy(out, report.c_str(), report.size() + 1);
		return out;
	}

	GLint previous_viewport[4] = {};
	glGetIntegerv(GL_VIEWPORT, previous_viewport);
	glViewport(0, 0, 64, 64);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_BLEND);
	glUseProgram(program);
	glUniform4f(glGetUniformLocation(program, "u_rect"), rect_x, rect_y, rect_width, rect_height);

	// The geometry is uploaded here rather than taken from the caller's buffer, so this measures the
	// coordinate field produced by the vertex shader for this rectangle and nothing else.
	//
	// **The vertex array is created here too**, and that is the discriminating half of the test.
	// With the caller's array the corners all came back `0,0` -- the positions were constant, so the
	// coordinates were constant, so every sample read one texel of the layer.  That texel is fully
	// transparent, which is why the lookup "returned nothing" while the readback showed 7073 covered
	// pixels: the two were never looking at the same place.
	//
	// Building the array here with the same layout says whether the fault is the caller's array or
	// this drawing code.  `own_array` picks which one is used; everything else stays identical.
	const float quad[] = {-1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f,
	                      -1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f};

	// --- first measurement: the caller's vertex array ------------------------
	glBindVertexArray(vao);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STREAM_DRAW);
	glDrawArrays(GL_TRIANGLES, 0, 6);
	glBindVertexArray(0);

	glFinish();
	std::vector<uint8_t> pixels(64 * 64 * 4, 0);
	glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
	glFinish();

	// --- second measurement: an array built here, same layout ----------------
	std::vector<uint8_t> own_pixels(64 * 64 * 4, 0);
	{
		GLuint own_vao = 0;
		GLuint own_vbo = 0;
		glGenVertexArrays(1, &own_vao);
		glGenBuffers(1, &own_vbo);
		glBindVertexArray(own_vao);
		glBindBuffer(GL_ARRAY_BUFFER, own_vbo);
		glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STREAM_DRAW);
		glEnableVertexAttribArray(0);
		glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 2, nullptr);

		glClear(GL_COLOR_BUFFER_BIT);
		glDrawArrays(GL_TRIANGLES, 0, 6);
		glBindVertexArray(0);

		glFinish();
		glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, own_pixels.data());
		glFinish();
		glDeleteBuffers(1, &own_vbo);
		glDeleteVertexArrays(1, &own_vao);
	}

	// The four corners, plus how far the coordinates actually travel.  A field that works runs from
	// about 0 to about 1; a degenerate one has spread 0 and identical corners.
	const size_t bottom_left = (0 * 64 + 0) * 4;
	const size_t bottom_right = (0 * 64 + 63) * 4;
	const size_t top_left = (63 * 64 + 0) * 4;
	const size_t top_right = (63 * 64 + 63) * 4;
	int min_x = 255, max_x = 0, min_y = 255, max_y = 0;
	for (int i = 0; i < 64 * 64; ++i) {
		const int u = pixels[i * 4 + 0];
		const int v = pixels[i * 4 + 1];
		if (u < min_x) min_x = u;
		if (u > max_x) max_x = u;
		if (v < min_y) min_y = v;
		if (v > max_y) max_y = v;
	}

	int own_min_x = 255, own_max_x = 0, own_min_y = 255, own_max_y = 0;
	for (int i = 0; i < 64 * 64; ++i) {
		const int u = own_pixels[i * 4 + 0];
		const int v = own_pixels[i * 4 + 1];
		if (u < own_min_x) own_min_x = u;
		if (u > own_max_x) own_max_x = u;
		if (v < own_min_y) own_min_y = v;
		if (v > own_max_y) own_max_y = v;
	}

	report += "probe-uv [" + std::string(label ? label : "?") + "] caller's array: bl "
	          + std::to_string(pixels[bottom_left + 0]) + "," + std::to_string(pixels[bottom_left + 1])
	          + " br " + std::to_string(pixels[bottom_right + 0]) + ","
	          + std::to_string(pixels[bottom_right + 1]) + " tl "
	          + std::to_string(pixels[top_left + 0]) + "," + std::to_string(pixels[top_left + 1])
	          + " tr " + std::to_string(pixels[top_right + 0]) + ","
	          + std::to_string(pixels[top_right + 1]) + "; u spans " + std::to_string(min_x) + ".."
	          + std::to_string(max_x) + ", v spans " + std::to_string(min_y) + ".."
	          + std::to_string(max_y) + "\n";
	report += "probe-uv [" + std::string(label ? label : "?") + "] array built here: u spans "
	          + std::to_string(own_min_x) + ".." + std::to_string(own_max_x) + ", v spans "
	          + std::to_string(own_min_y) + ".." + std::to_string(own_max_y) + "\n";
	// The comparison is the finding, so it is stated rather than left to the reader.
	report += "probe-uv VERDICT: "
	          + std::string((max_x - min_x) > 100
	                            ? "the caller's vertex array produces a full coordinate field"
	                            : (own_max_x - own_min_x) > 100
	                                  ? "THE CALLER'S VERTEX ARRAY IS DEGENERATE -- an array built "
	                                    "here with the same layout spans the texture, so the fault is "
	                                    "in that array, not in this drawing code"
	                                  : "even an array built here stays constant, so the fault is in "
	                                    "this drawing code rather than in the caller's array")
	          + "\n";

	glDeleteProgram(program);
	glViewport(previous_viewport[0], previous_viewport[1], previous_viewport[2],
	           previous_viewport[3]);
	char *out = static_cast<char *>(std::malloc(report.size() + 1));
	if (out)
		std::memcpy(out, report.c_str(), report.size() + 1);
	return out;
}

char *agi_gl_probe_texture(uint32_t texture, int32_t texture_width, int32_t texture_height,
                           const char *label) {
	std::string report;

	if (texture == 0 || texture_width <= 0 || texture_height <= 0) {
		report += "probe-texture [" + std::string(label ? label : "?")
		          + "] NOT READY: texture " + std::to_string(texture) + " at "
		          + std::to_string(texture_width) + " x " + std::to_string(texture_height) + "\n";
		char *out = static_cast<char *>(std::malloc(report.size() + 1));
		if (out)
			std::memcpy(out, report.c_str(), report.size() + 1);
		return out;
	}

	std::string log;
	GLuint program = link(kSubtitleLikeVertex, kSubtitleLikeFragment, log);
	if (!program) {
		report += "probe-texture FAIL to link: " + log + "\n";
		char *out = static_cast<char *>(std::malloc(report.size() + 1));
		if (out)
			std::memcpy(out, report.c_str(), report.size() + 1);
		return out;
	}

	GLint previous_viewport[4] = {};
	glGetIntegerv(GL_VIEWPORT, previous_viewport);
	glViewport(0, 0, 64, 64);
	glClearColor(0.1f, 0.1f, 0.1f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glUseProgram(program);
	glUniform4f(glGetUniformLocation(program, "u_rect"), -1.0f, -1.0f, 2.0f, 2.0f);
	glUniform4f(glGetUniformLocation(program, "u_color"), 1.0f, 1.0f, 1.0f, 1.0f);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glUniform1i(glGetUniformLocation(program, "u_texture"), 0);

	const float quad[] = {-1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f,
	                      -1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f};
	GLuint vao = 0;
	GLuint vbo = 0;
	glGenVertexArrays(1, &vao);
	glGenBuffers(1, &vbo);
	glBindVertexArray(vao);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STREAM_DRAW);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 2, nullptr);
	glDrawArrays(GL_TRIANGLES, 0, 6);
	glBindVertexArray(0);

	// -------------------------------------------------------------------
	// `glFinish` around the read, because the read was returning a stale frame.
	// -------------------------------------------------------------------
	// Four controls whose covered areas differed by a factor of four all reported the **identical**
	// `bright=338, dark=3758, mean=43`.  Equal values for four different drawings is arithmetically
	// impossible, so this readback was not describing the draw just issued -- and every quantitative
	// comparison made through this function was therefore invalid.
	//
	// A readback that describes a previous frame is the worst kind of instrument fault, because it
	// looks like a stable measurement.  The sync is explicit rather than left to the driver.
	glFinish();
	std::vector<uint8_t> pixels(64 * 64 * 4, 0);
	glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
	glFinish();
	int bright = 0;
	int dark = 0;
	long long total = 0;
	for (int i = 0; i < 64 * 64; ++i) {
		const int v = pixels[i * 4 + 0];
		if (v > 200)
			++bright;
		if (v < 40)
			++dark;
		total += v;
	}
	report += "probe-texture [" + std::string(label ? label : "?") + "] texture "
	          + std::to_string(texture) + " (" + std::to_string(texture_width) + " x "
	          + std::to_string(texture_height) + "): bright=" + std::to_string(bright)
	          + ", dark=" + std::to_string(dark)
	          + ", mean=" + std::to_string(static_cast<int>(total / (64 * 64))) + "\n";
	// Both outcomes are named, so a zero here is a measurement rather than a silence.
	report += "probe-texture VERDICT: "
	          + std::string(bright > 0 && dark > 0
	                            ? "the probe samples THIS texture correctly"
	                            : "the probe's own shader and VAO also read nothing from THIS texture")
	          + "\n";

	glDeleteProgram(program);
	glDeleteBuffers(1, &vbo);
	glDeleteVertexArrays(1, &vao);
	glViewport(previous_viewport[0], previous_viewport[1], previous_viewport[2],
	           previous_viewport[3]);
	char *out = static_cast<char *>(std::malloc(report.size() + 1));
	if (out)
		std::memcpy(out, report.c_str(), report.size() + 1);
	return out;
}

// Draw with the renderer's own program, texture and vertex array.
//
// The four are all of the drawing state that could still differ, so this takes them as arguments
// rather than reading them out of the renderer: the caller owns those objects and therefore decides
// what is being compared.  `clear_only` skips the draw and is the control -- it establishes that the
// clear colour and the readback agree before any difference is attributed to a draw.
char *agi_gl_probe_with_renderer(uint32_t program, uint32_t texture, uint32_t vao, uint32_t vbo,
                                 int32_t texture_width, int32_t texture_height, float rect_x,
                                 float rect_y, float rect_width, float rect_height,
                                 int32_t clear_only) {
	std::string report;

	// -------------------------------------------------------------------
	// The readiness gate, which this function did without and should not have.
	// -------------------------------------------------------------------
	// A previous version drew with whatever handle it was given and reported a number.  On frames
	// 1-6 the renderer has no subtitle texture yet, so `texture` was 0, sampling texture 0 returned
	// white, and the report read `bright=4096, centre 255,255,255,255` -- which looked like "the
	// lookup returns opaque everywhere" and contradicted the texture readback by a wide margin.  It
	// was undefined behaviour wearing the shape of a finding.
	//
	// A handle being non-zero does not mean it names an initialised object, so the gate takes the
	// dimensions as well.  Refusing to measure is the point: the whole objective requires that a
	// reader can tell "broken" from "not tested", and this is that distinction inside a diagnostic.
	if (program == 0 || vao == 0 || vbo == 0) {
		report += "with-renderer NOT READY: no program or vertex array on this frame (program "
		          + std::to_string(program) + ", vao " + std::to_string(vao) + ", vbo "
		          + std::to_string(vbo) + ")\n";
		char *out = static_cast<char *>(std::malloc(report.size() + 1));
		if (out)
			std::memcpy(out, report.c_str(), report.size() + 1);
		return out;
	}

	// The texture is checked by its declared size rather than by asking the driver, because GLES3
	// has no `glGetTexLevelParameteriv` -- a fact already recorded next to the renderer's upload and
	// forgotten again here.  A handle of 0 or a size of 0 both mean nothing was ever uploaded.
	if (texture == 0 || texture_width == 0 || texture_height == 0) {
		report += "with-renderer NOT READY: texture handle " + std::to_string(texture) + " at "
		          + std::to_string(texture_width) + " x " + std::to_string(texture_height)
		          + ", so a draw would sample an undefined texture\n";
		char *out = static_cast<char *>(std::malloc(report.size() + 1));
		if (out)
			std::memcpy(out, report.c_str(), report.size() + 1);
		return out;
	}
	report += "with-renderer: texture " + std::to_string(texture) + " is "
	          + std::to_string(texture_width) + " x " + std::to_string(texture_height) + "\n";

	GLint previous_viewport[4] = {};
	glGetIntegerv(GL_VIEWPORT, previous_viewport);
	glViewport(0, 0, 64, 64);
	glClearColor(0.1f, 0.1f, 0.1f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glUseProgram(program);
	glUniform4f(glGetUniformLocation(program, "u_rect"), rect_x, rect_y, rect_width, rect_height);
	glUniform4f(glGetUniformLocation(program, "u_color"), 1.0f, 1.0f, 1.0f, 1.0f);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glUniform1i(glGetUniformLocation(program, "u_texture"), 0);

	if (!clear_only) {
		// -------------------------------------------------------------------
		// The geometry **and its vertex array** are built here.
		// -------------------------------------------------------------------
		// The caller's array was measured to be degenerate: drawing through it gives a constant
		// `v_tex`, so the quad samples one texel of the layer -- and that texel is transparent, which
		// is why the lookup appeared to "return nothing" while the readback showed 7073 covered
		// pixels.  An array built here, with the same layout and the same buffer, spans the texture.
		//
		// So this draws the renderer's **program and texture** through an array that works.  If the
		// quad now appears, the whole failure is that one object, and the fix is to stop using it.
		const float quad[] = {
			-1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f,
			 1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f,
			 1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f,
			-1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f,
			 1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f,
			-1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f,
		};
		GLuint own_vao = 0;
		GLuint own_vbo = 0;
		glGenVertexArrays(1, &own_vao);
		glGenBuffers(1, &own_vbo);
		glBindVertexArray(own_vao);
		glBindBuffer(GL_ARRAY_BUFFER, own_vbo);
		glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STREAM_DRAW);
		glEnableVertexAttribArray(0);
		glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 2, nullptr);
		glDrawArrays(GL_TRIANGLES, 0, 6);
		glBindVertexArray(0);
		glDeleteBuffers(1, &own_vbo);
		glDeleteVertexArrays(1, &own_vao);
	}

	std::vector<uint8_t> pixels(64 * 64 * 4, 0);
	glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
	int bright = 0;
	int dark = 0;
	long long total = 0;
	for (int i = 0; i < 64 * 64; ++i) {
		const int v = pixels[i * 4 + 0];
		if (v > 200)
			++bright;
		if (v < 40)
			++dark;
		total += v;
	}
	const size_t centre = (32 * 64 + 32) * 4;
	report += "with-renderer (program " + std::to_string(program) + ", texture "
	          + std::to_string(texture) + ", vao " + std::to_string(vao)
	          + (clear_only ? ", NO DRAW" : "") + "): bright=" + std::to_string(bright)
	          + ", dark=" + std::to_string(dark)
	          + ", mean=" + std::to_string(static_cast<int>(total / (64 * 64))) + ", centre rgba "
	          + std::to_string(pixels[centre + 0]) + "," + std::to_string(pixels[centre + 1]) + ","
	          + std::to_string(pixels[centre + 2]) + "," + std::to_string(pixels[centre + 3]) + "\n";
	// The verdict names both outcomes explicitly, so a zero is never read as "untested".
	const char *verdict = clear_only
	                          ? "control: no draw, so the clear colour is what is measured"
	                          : (bright > 0 && dark > 0
	                                 ? "the renderer's own objects draw correctly here"
	                                 : "THE RENDERER'S OWN OBJECTS DREW NOTHING");
	report += std::string("with-renderer VERDICT: ") + verdict + "\n";

	glViewport(previous_viewport[0], previous_viewport[1], previous_viewport[2],
	           previous_viewport[3]);
	char *out = static_cast<char *>(std::malloc(report.size() + 1));
	if (out)
		std::memcpy(out, report.c_str(), report.size() + 1);
	return out;
}
