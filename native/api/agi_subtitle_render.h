// Aegisub on OHOS -- the subtitle renderer the NAPI module drives.
//
// A plain C interface, because its only caller is the NAPI module and its only implementation needs
// libass: keeping the boundary narrow means that file's translation unit is the only one that has
// to know libass exists.
//
// The three calls have different lifetimes on purpose:
//
//   * `agi_subtitle_render_frame` does the work, and is cheap after the first call because the
//     renderer is kept and the track is only rebuilt when the script text changes;
//   * `agi_subtitle_layer_data` returns a pointer into the layer the last call produced, so the
//     caller can hand it to the display without a copy through JS;
//   * the layer stays valid until the next `..._frame` call, which is the same contract as the
//     video frame's buffer.

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Render `script` at `at_ms` into a layer of `width` by `height`, flattened for display.
///
/// Returns the number of libass images composited, 0 when there is nothing on screen at that
/// timestamp (which is the common case while scrubbing, not an error), or -1 on failure.  Query
/// `agi_last_error()` for the reason.
///
/// The frame size is the layer size: libass positions the line inside that frame using the script's
/// PlayRes and the style's alignment, so the placement is already encoded in the pixels.
int32_t agi_subtitle_render_frame(const char *script, int64_t at_ms, int32_t width, int32_t height);

/// The layer produced by the last successful `agi_subtitle_render_frame`, or null if there is none.
///
/// Valid until the next render call.  `width` and `height` are written with its geometry, and set
/// to 0 when null is returned.
const uint8_t *agi_subtitle_layer_data(int32_t *width, int32_t *height);

/// The family name of the font in use, or null while none has been chosen.
///
/// Reported because a wrong family silently renders with a substituted font, which looks plausible;
/// the name is the only way to tell from outside which font actually served the line.
const char *agi_subtitle_font_family(void);

/// Newline-separated names, with the actual fallback first.
const char *agi_subtitle_font_names(void);

/// List private copies, add from a borrowed read-only fd, or remove a known slot.
const char *agi_subtitle_font_store(const char *base, const char *action, int32_t value);

/// Non-zero once a renderer exists, which is only after the first successful render.
int32_t agi_subtitle_render_available(void);

/// Measure the last rendered layer, so its contents can be reported without shipping the pixels
/// back through the language boundary.
///
/// **This exists because the interesting question is not "did the call succeed" but "do the pixels
/// say there is text".**  A layer of the right size full of zeroes would pass every structural
/// check and show nothing, so the measurement counts covered pixels and reports the bounding box --
/// the same three facts the shell-program checks assert, available here without a copy.
///
/// Every output pointer may be null.  Returns the number of pixels with non-zero coverage, or 0 when
/// there is no layer.
int32_t agi_subtitle_layer_measure(int32_t *covered, int32_t *min_x, int32_t *min_y, int32_t *max_x,
                                   int32_t *max_y);

/// Write the last layer's coverage to `path` as a PGM, for looking at.
///
/// A debugging aid, and it earns its place: the measurement proves text *exists* but cannot tell
/// white-on-transparent from black-on-transparent, and a black layer would satisfy every count while
/// drawing nothing.  Pictures of the layer and of the screen answer different questions.
///
/// Returns 1 when written, 0 when there is no layer or the file cannot be opened.
int32_t agi_subtitle_layer_dump(const char *path);

/// Where to look for font files.  Defaults to `/system/fonts`.
///
/// Changing it discards the chosen font, so the next render picks a new one.
void agi_subtitle_render_set_font_dir(const char *dir);

#ifdef __cplusplus
}
#endif
