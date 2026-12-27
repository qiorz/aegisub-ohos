// FreeType on OHOS: can it load a system font and rasterise a glyph?
//
// ## Why this exists before anything else in P3
//
// Subtitle preview needs text rendering, and Aegisub gets that from **libass**, which needs
// FreeType, HarfBuzz and FriBidi, and (on Linux) fontconfig for finding fonts.  Cross-compiling
// five C libraries is work; the thing that could make all of it pointless is if the very bottom
// of that stack -- FreeType rasterising a glyph on this platform -- does not work.
//
// So this file proves the bottom first, and it is deliberately small.  If it passes, everything
// above it is work rather than risk.  If it fails, four libraries were never going to help.
//
// ## What is asserted, and why not "it did not crash"
//
// "FreeType initialised" is not evidence that text can be drawn -- it is evidence that a struct
// was allocated.  The assertions are therefore about **pixels**:
//
//   * a glyph is found for a character that must exist in a Latin font;
//   * its bitmap is non-empty and its dimensions are plausible for the size requested;
//   * the coverage histogram has both fully-covered and uncovered pixels, because an all-zero or
//     all-255 bitmap means the rasteriser produced a box rather than a letter;
//   * two different characters produce *different* bitmaps.  A stub that returned the same
//     buffer for every glyph would satisfy every check above;
//   * a larger size produces a larger bitmap, which is the one property that ties the output to
//     the requested size at all.
//
// The last two are the ones that would catch a plausible-looking fake, and they are the reason
// this is worth writing rather than eyeballing a rendered letter.

#include "../api/agi_core_c_api.h"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, std::string const &what) {
	std::printf("[ %s ] %s\n", ok ? "ok" : "FAIL", what.c_str());
	if (!ok)
		++failures;
}

void note(std::string const &text) {
	std::printf("      %s\n", text.c_str());
}

/// A rasterised glyph: the coverage bitmap plus the metrics that place it.
struct Glyph {
	int width = 0;
	int height = 0;
	int left = 0;
	int top = 0;
	int advance = 0;
	std::vector<uint8_t> coverage;

	/// How many pixels are partially covered but not fully.
	///
	/// This is the number that separates "a letter" from "a solid box": a box is all 255 and
	/// nothing else, an empty bitmap is all 0, and only real glyph shapes have both ends plus
	/// everything in between.
	int partial_pixels() const {
		int count = 0;
		for (uint8_t value : coverage) {
			if (value > 0 && value < 255)
				++count;
		}
		return count;
	}

	int covered_pixels() const {
		int count = 0;
		for (uint8_t value : coverage) {
			if (value > 0)
				++count;
		}
		return count;
	}
};

/// Rasterise one character at a pixel size, with no hinting tricks beyond the defaults.
///
/// Returns false when the glyph has no outline at all, which is a legitimate answer for a space
/// and a failure for a letter -- so the caller decides, rather than this function guessing.
bool rasterise(FT_Face face, unsigned long codepoint, int pixel_size, Glyph &out) {
	if (FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(pixel_size)) != 0)
		return false;
	if (FT_Load_Char(face, codepoint, FT_LOAD_RENDER) != 0)
		return false;

	const FT_GlyphSlot slot = face->glyph;
	const FT_Bitmap &bitmap = slot->bitmap;

	out.width = static_cast<int>(bitmap.width);
	out.height = static_cast<int>(bitmap.rows);
	out.left = slot->bitmap_left;
	out.top = slot->bitmap_top;
	out.advance = static_cast<int>(slot->advance.x >> 6);
	out.coverage.assign(static_cast<size_t>(out.width) * out.height, 0);

	// The pitch is not necessarily the width: FreeType pads rows.  Copying `width * height` bytes
	// straight out would shear the glyph, and a sheared glyph still looks like a glyph, so this is
	// exactly the kind of mistake that survives a visual check.
	for (int row = 0; row < out.height; ++row) {
		const uint8_t *source = bitmap.buffer + static_cast<size_t>(row) * bitmap.pitch;
		uint8_t *destination = out.coverage.data() + static_cast<size_t>(row) * out.width;
		for (int column = 0; column < out.width; ++column)
			destination[column] = source[column];
	}
	return true;
}

} // namespace

/// Run the FreeType checks.  `font_path` may be empty, in which case the later sections are
/// reported as skipped rather than as passing.
int run_freetype_checks(const char *font_path) {
	std::printf("\n-- freetype --\n");

	FT_Library library = nullptr;
	const FT_Error initialised = FT_Init_FreeType(&library);
	check(initialised == 0 && library != nullptr, "FreeType initialises on this platform");
	if (initialised != 0 || !library) {
		note("FT_Init_FreeType returned " + std::to_string(initialised));
		std::printf("      freetype checks: %d failed\n", failures);
		return failures;
	}

	// Reported, not asserted: the version is not this port's business, but a silently different
	// major version would explain a lot if the checks below start failing.
	{
		FT_Int major = 0, minor = 0, patch = 0;
		FT_Library_Version(library, &major, &minor, &patch);
		note("FreeType " + std::to_string(major) + "." + std::to_string(minor) + "."
		     + std::to_string(patch));
	}

	if (!font_path || !*font_path) {
		note("font loading: skipped (no font path given)");
		FT_Done_FreeType(library);
		std::printf("      freetype checks: %d failed\n", failures);
		return failures;
	}

	// -----------------------------------------------------------------------
	// 1. A real font file loads
	// -----------------------------------------------------------------------
	FT_Face face = nullptr;
	const FT_Error opened = FT_New_Face(library, font_path, 0, &face);
	if (opened != 0 || !face) {
		// A hard failure, not a skip: a path was given and it did not work, which is the answer
		// the caller needs.  Errors are reported by number because FreeType has no message
		// accessor -- 0x02 is "unknown file format", 0x01 is "cannot open resource".
		check(false, "a given font file loads");
		note("FT_New_Face(\"" + std::string(font_path) + "\") returned "
		     + std::to_string(opened));
		FT_Done_FreeType(library);
		std::printf("      freetype checks: %d failed\n", failures);
		return failures;
	}

	check(true, "a given font file loads");
	check(face->num_glyphs > 0, "the font reports at least one glyph");
	note("family \"" + std::string(face->family_name ? face->family_name : "?")
	     + "\", " + std::to_string(face->num_glyphs) + " glyphs, "
	     + std::to_string(face->num_faces) + " face(s)");
	check(FT_IS_SCALABLE(face), "the font is scalable, so pixel sizes mean something");

	// -----------------------------------------------------------------------
	// 2. A letter rasterises into a bitmap with actual shape in it
	// -----------------------------------------------------------------------
	const int size = 48;
	Glyph a;
	{
		const bool ok = rasterise(face, 'A', size, a);
		check(ok, "a letter rasterises");
		if (ok) {
			note("'A' at " + std::to_string(size) + " px: " + std::to_string(a.width) + "x"
			     + std::to_string(a.height) + ", advance " + std::to_string(a.advance)
			     + ", covered " + std::to_string(a.covered_pixels())
			     + ", partial " + std::to_string(a.partial_pixels()));

			check(a.width > 0 && a.height > 0, "the glyph bitmap has area");
			check(a.covered_pixels() > 0, "the glyph covers some pixels");

			// A letter at 48 px must be a substantial fraction of the em, and must not exceed it.
			// Bounds rather than an exact number, because the exact shape is the font's business.
			check(a.height >= size / 4 && a.height <= size * 2,
			      "the glyph height is plausible for the size requested");
			check(a.advance > 0, "the glyph has a positive advance");

			// The two checks that a plausible-looking fake would fail.  A stub returning a solid
			// box passes "has area" and "covers pixels"; it cannot pass these.
			check(a.partial_pixels() > 0,
			      "the glyph has partially covered pixels, so it is a shape and not a box");
			const int total = a.width * a.height;
			check(a.covered_pixels() < total,
			      "the glyph does not fill its whole bitmap, so it is not a solid rectangle");
		}
	}

	// -----------------------------------------------------------------------
	// 3. Different characters produce different bitmaps
	// -----------------------------------------------------------------------
	{
		Glyph b;
		const bool ok = rasterise(face, 'B', size, b) && a.width > 0;
		check(ok, "a second letter rasterises");
		if (ok) {
			const bool same_size = (a.width == b.width && a.height == b.height);
			bool identical = false;
			if (same_size)
				identical = (a.coverage == b.coverage);

			// 'A' and 'B' could coincidentally share dimensions, but they must not share pixels.
			// This is the check that a stub returning one cached buffer for every glyph fails.
			check(!identical, "'A' and 'B' are different pictures, not one cached bitmap");
			note("'B' at " + std::to_string(size) + " px: " + std::to_string(b.width) + "x"
			     + std::to_string(b.height));
		}
	}

	// -----------------------------------------------------------------------
	// 4. The size request actually changes the output
	// -----------------------------------------------------------------------
	{
		Glyph small;
		Glyph large;
		const bool ok = rasterise(face, 'A', 12, small) && rasterise(face, 'A', 96, large);
		check(ok, "the same letter rasterises at two sizes");
		if (ok) {
			note("'A' at 12 px: " + std::to_string(small.width) + "x"
			     + std::to_string(small.height) + ", at 96 px: "
			     + std::to_string(large.width) + "x" + std::to_string(large.height));

			// The one property that ties the output to the requested size at all.  Without it,
			// "rasterises" would be satisfied by any fixed-size output.
			check(large.height > small.height,
			      "a larger size produces a larger bitmap");
			check(large.covered_pixels() > small.covered_pixels(),
			      "and covers more pixels, so the shape scales rather than being clipped");
		}
	}

	// -----------------------------------------------------------------------
	// 5. A character the font does not have is reported, not faked
	// -----------------------------------------------------------------------
	{
		// A private-use codepoint.  FreeType must either fail the load or return the .notdef box;
		// what it must not do is silently return the previous glyph, which would make every
		// missing character render as whatever came before it.
		Glyph missing;
		const bool loaded = rasterise(face, 0xE000, size, missing);
		const bool has_index = FT_Get_Char_Index(face, 0xE000) != 0;

		check(!has_index, "a private-use codepoint has no glyph in this font");
		if (loaded && a.width > 0) {
			// If it loaded, it must be the .notdef box (index 0) rather than 'A' again.
			bool identical_to_a = (missing.width == a.width && missing.height == a.height
			                       && missing.coverage == a.coverage);
			check(!identical_to_a,
			      "a missing character does not silently render as the previous one");
		}
	}

	FT_Done_Face(face);
	FT_Done_FreeType(library);

	std::printf("      freetype checks: %d failed\n", failures);
	return failures;
}
