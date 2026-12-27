// Aegisub on OHOS -- a standalone GL texture test.
//
// See the implementation for why this exists: the application's own sampler returns a constant no
// matter what texture it is given, and every other measurement of that texture agrees it holds
// data.  A test that shares no code with the renderer is the only way to say whether the fault is
// the driver or the application's state.

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Run the test and return a report.  The caller owns the returned string and frees it.
///
/// The report always names a VERDICT, so a caller reads one line rather than interpreting numbers:
/// a constant result here means no application code is involved in it.
char *agi_gl_probe_report(void);

/// Run the same recipe against **whatever GL context is already current**.
///
/// The standalone report builds its own pbuffer context and passes; the renderer draws into a window
/// surface and produces nothing.  The context is the one variable never held constant, so this runs
/// the identical code in the caller's context -- no context or surface of its own -- and reports
/// whether the recipe survives the change of surface.
char *agi_gl_probe_here(void);

/// Whether the in-context probe was asked for, from the launch parameter.  The renderer has no
/// access to the ArkTS side's request state, so the flag is read where it is set.
int32_t agi_gl_probe_requested(void);

/// Arm or disarm the in-context probe.
void agi_gl_probe_set_requested(int32_t on);

/// Sample an external texture with **the probe's own program and vertex array**.
///
/// This is the single-object swap that isolates the texture.  The probe draws its own layer
/// correctly and the renderer does not draw its own texture correctly, with identical geometry,
/// rectangle and blend state in the same frame and context -- so holding the program and the vertex
/// array at the probe's says whether the texture is the object that differs.
char *agi_gl_probe_texture(uint32_t texture, int32_t texture_width, int32_t texture_height,
                           const char *label);

/// Write the texture coordinates out as colour, ignoring the texture.
///
/// Separates "the lookup read an empty region" from "the coordinates are degenerate", which a
/// sampling measurement cannot tell apart because both produce a constant.
char *agi_gl_probe_uv(uint32_t vao, uint32_t vbo, float rect_x, float rect_y, float rect_width,
                      float rect_height, const char *label);

/// Draw with **the renderer's own objects** instead of the probe's, and report the result.
///
/// This is the last comparison left.  Bisecting established that the driver, the recipe, the
/// renderer's context and the video path are all sound, so the difference is now entirely between
/// two sets of objects drawn on the same frame in the same context: the probe draws a textured quad
/// and it appears, the renderer draws a textured quad and it does not.
///
/// Passing the renderer's program, texture, vertex array and rectangle into the same measurement is
/// what turns "something differs" into "this differs": whichever of them makes the measurement fail
/// is the answer.
///
/// Everything arrives as an argument rather than being read out of the renderer, so the caller --
/// which owns those objects -- decides what is compared.  `clear_only` skips the draw, giving a
/// control that establishes the clear colour and the readback agree before any difference is
/// attributed to a draw.
char *agi_gl_probe_with_renderer(uint32_t program, uint32_t texture, uint32_t vao, uint32_t vbo,
                                 int32_t texture_width, int32_t texture_height, float rect_x,
                                 float rect_y, float rect_width, float rect_height,
                                 int32_t clear_only);

#ifdef __cplusplus
}
#endif
