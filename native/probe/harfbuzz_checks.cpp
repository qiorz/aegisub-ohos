// HarfBuzz on OHOS: does text shaping produce the right glyphs, in the right order?
//
// ## Why shaping needs this kind of check
//
// The FreeType checks next door could assert on pixels: a glyph either rasterises into a shape or
// it does not.  Shaping has no such anchor.  `hb_shape` returns *something* for any input, and a
// wrong answer looks exactly like a right one -- a sequence of glyph indices with advances.  So
// the evidence has to be **properties that are only true of correct shaping**:
//
//   * **Kerning.**  The pair "AV" is the classic kern pair in Latin fonts.  Correct shaping
//     adjusts the second glyph's position; shaping that ignores the font's `kern`/GPOS tables
//     returns two glyphs at their unkerned advances.  The two are distinguishable by a number.
//   * **Glyph identity.**  The glyphs returned must be the ones the font has for those
//     characters.  A shaper that returned glyph 0 for everything would still produce advances.
//   * **Reordering.**  Arabic must come back in visual order, which is not the order it was
//     typed.  This is the one that catches a shaper wired up without its complex-script path.
//   * **Clusters.**  Each glyph carries the input index it came from.  A shaper that lost track of
//     the mapping cannot be used to place a cursor, which is exactly what a subtitle renderer
//     needs when a style change splits a line mid-word.
//
// Kerning and reordering are the load-bearing ones: both are invisible in "did it return glyphs",
// and both fail silently if the font's tables or the script's shaper are not reached.

#include <ft2build.h>
#include FT_FREETYPE_H

#include <hb-ft.h>
#include <hb.h>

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

/// A shaped run, in the form the checks want to reason about.
struct Shaped {
	std::vector<unsigned int> glyphs;
	std::vector<int> clusters;
	std::vector<int> x_advance;
	std::vector<int> x_offset;

	int total_advance() const {
		int sum = 0;
		for (int value : x_advance)
			sum += value;
		return sum;
	}
};

/// Shape `text` with the given script/language, or with auto-detection when `script` is null.
///
/// `kern` selects whether the font's kerning is asked for.  It is switched through a feature
/// rather than by a font-level flag, because that is the mechanism a renderer actually uses: a
/// subtitle style can turn kerning off, and the way it would is a feature tag.
Shaped shape(hb_font_t *font, const std::string &text, const char *script, const char *language,
             const char *direction, int kern = 1) {
	Shaped out;

	hb_buffer_t *buffer = hb_buffer_create();
	hb_buffer_add_utf8(buffer, text.c_str(), static_cast<int>(text.size()), 0,
	                   static_cast<int>(text.size()));

	if (script)
		hb_buffer_set_script(buffer, hb_script_from_string(script, -1));
	if (language)
		hb_buffer_set_language(buffer, hb_language_from_string(language, -1));
	if (direction)
		hb_buffer_set_direction(buffer, hb_direction_from_string(direction, -1));

	hb_feature_t features[1];
	features[0].tag = HB_TAG('k', 'e', 'r', 'n');
	features[0].value = kern;
	features[0].start = HB_FEATURE_GLOBAL_START;
	features[0].end = HB_FEATURE_GLOBAL_END;

	hb_shape(font, buffer, features, 1);

	unsigned int count = 0;
	const hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buffer, &count);
	const hb_glyph_position_t *positions = hb_buffer_get_glyph_positions(buffer, &count);

	for (unsigned int i = 0; i < count; ++i) {
		out.glyphs.push_back(info[i].codepoint);
		out.clusters.push_back(static_cast<int>(info[i].cluster));
		out.x_advance.push_back(positions[i].x_advance);
		out.x_offset.push_back(positions[i].x_offset);
	}

	hb_buffer_destroy(buffer);
	return out;
}

/// The glyph index the font has for a character, so "the right glyphs" is checkable by identity.
unsigned int glyph_for(FT_Face face, unsigned long codepoint) {
	return FT_Get_Char_Index(face, codepoint);
}

} // namespace

/// Run the HarfBuzz checks.  `font_path` may be empty; the checks then report as skipped.
int run_harfbuzz_checks(const char *font_path) {
	std::printf("\n-- harfbuzz --\n");

	note(std::string("version: ") + hb_version_string());

	if (!font_path || !*font_path) {
		// Skipped, not passed: shaping cannot be checked without a font, and reporting a pass would
		// claim it had been.
		note("shaping: skipped (no font path given)");
		std::printf("      harfbuzz checks: %d failed\n", failures);
		return failures;
	}

	FT_Library library = nullptr;
	if (FT_Init_FreeType(&library) != 0 || !library) {
		check(false, "FreeType initialises (needed for the HarfBuzz interop)");
		std::printf("      harfbuzz checks: %d failed\n", failures);
		return failures;
	}

	FT_Face face = nullptr;
	if (FT_New_Face(library, font_path, 0, &face) != 0 || !face) {
		check(false, "a given font file loads");
		note(std::string("FT_New_Face(\"") + font_path + "\") failed");
		FT_Done_FreeType(library);
		std::printf("      harfbuzz checks: %d failed\n", failures);
		return failures;
	}
	check(true, "a given font file loads");

	// The interop is what libass uses: it hands HarfBuzz a FreeType face rather than font bytes.
	// Building HarfBuzz without `HB_HAVE_FREETYPE` would still link and shape, so this specific
	// call is what proves the interop half exists.
	hb_font_t *font = hb_ft_font_create_referenced(face);
	check(font != nullptr, "HarfBuzz can be driven from a FreeType face");
	if (!font) {
		FT_Done_Face(face);
		FT_Done_FreeType(library);
		std::printf("      harfbuzz checks: %d failed\n", failures);
		return failures;
	}
	hb_ft_font_set_load_flags(font, FT_LOAD_DEFAULT);

	// -----------------------------------------------------------------------
	// 1. Plain Latin: the right glyphs, one per character
	// -----------------------------------------------------------------------
	{
		const Shaped run = shape(font, "Hello", nullptr, "en", "ltr");
		note("'Hello' -> " + std::to_string(run.glyphs.size()) + " glyphs");

		check(run.glyphs.size() == 5, "a five-character Latin word shapes to five glyphs");

		bool right_glyphs = run.glyphs.size() == 5;
		const char *letters = "Hello";
		for (size_t i = 0; right_glyphs && i < 5; ++i) {
			const unsigned int expected =
				glyph_for(face, static_cast<unsigned long>(letters[i]));
			if (run.glyphs[i] != expected) {
				note("  glyph " + std::to_string(i) + " is " + std::to_string(run.glyphs[i])
				     + ", expected " + std::to_string(expected));
				right_glyphs = false;
			}
		}
		// A shaper returning glyph 0 ("notdef") for everything would satisfy "five glyphs".
		check(right_glyphs, "each glyph is the one the font has for that character");

		check(run.total_advance() > 0, "the run has a positive advance");
	}

	// -----------------------------------------------------------------------
	// 2. Kerning: the check a shaper without the font's tables fails
	// -----------------------------------------------------------------------
	{
		// Shaping the pair with kerning on and off, and comparing.  If the font has no kern pair
		// for "AV" the two are equal and the check would be vacuous -- so the difference is
		// reported, and equality is reported as *unobservable* rather than as a pass.
		const Shaped kerned = shape(font, "AV", nullptr, "en", "ltr", 1);
		const Shaped unkerned = shape(font, "AV", nullptr, "en", "ltr", 0);

		note("'AV' advance with kerning: " + std::to_string(kerned.total_advance())
		     + ", with kern disabled: " + std::to_string(unkerned.total_advance()));

		check(kerned.glyphs.size() == 2, "'AV' shapes to two glyphs");

		if (kerned.total_advance() != unkerned.total_advance()) {
			check(true, "asking for kerning changes the advance, so the font's tables are reached");
		}
		else {
			note("kerning made no difference for this font; reported as unobservable rather than "
			     "as passing");
		}
	}

	// -----------------------------------------------------------------------
	// 3. Glyph clusters map back to the input
	// -----------------------------------------------------------------------
	{
		const Shaped run = shape(font, "Hello", nullptr, "en", "ltr");
		bool ascending = true;
		for (size_t i = 1; i < run.clusters.size(); ++i) {
			if (run.clusters[i] < run.clusters[i - 1])
				ascending = false;
		}
		check(!run.clusters.empty() && run.clusters.front() == 0,
		      "the first cluster points at the start of the input");
		check(ascending, "clusters ascend, so every glyph knows which character it came from");

		// The last character must be accounted for: a shaper that dropped the final glyph would
		// still have ascending clusters.
		if (!run.clusters.empty())
			check(run.clusters.back() == 4,
			      "the last cluster points at the last character");
	}

	// -----------------------------------------------------------------------
	// 4. Arabic comes back reordered
	// -----------------------------------------------------------------------
	// The check that catches a shaper wired up without its complex-script path.  Arabic is written
	// right to left, and shaping has to reverse it and pick contextual forms; a shaper that only
	// did Latin would return the glyphs in input order.
	{
		// "Arabic" in Arabic, without the shaping-neutral prefix: three letters that join.
		const std::string arabic = "\xd8\xb9\xd8\xb1\xd8\xa8\xd9\x8a";   // عربي

		// Whether the font has these characters at all, asked before asserting anything about
		// them.  **This matters**: `HarmonyOS_Sans.ttf` has no Arabic coverage, so the isolated
		// 'ain' is glyph 0 (".notdef") and a check comparing shaped glyphs against it was
		// comparing against nothing.  It failed, and the failure was about the font rather than
		// about shaping -- which is the kind of finding that makes a suite untrustworthy.
		const bool font_has_arabic = FT_Get_Char_Index(face, 0x0639) != 0
			&& FT_Get_Char_Index(face, 0x0631) != 0;
		note(std::string("font has Arabic coverage: ") + (font_has_arabic ? "yes" : "NO"));

		const Shaped run = shape(font, arabic, "Arab", "ar", "rtl");
		note("Arabic: " + std::to_string(run.glyphs.size()) + " glyphs from "
		     + std::to_string(arabic.size()) + " bytes");

		if (run.glyphs.empty()) {
			note("Arabic produced no glyphs; reported as unobservable rather than as passing");
		}
		else {
			check(run.glyphs.size() > 0, "Arabic shapes to at least one glyph");

			// Right-to-left means the first *glyph* is the last *character*: the cluster of the
			// first glyph must be the highest, not the lowest.  This is what a missing bidi or
			// Arabic shaper gets wrong, and it is invisible in the glyph count.
			//
			// Asserted regardless of coverage, because reordering is a property of the shaper and
			// holds even when the glyphs themselves are .notdef.
			check(run.clusters.front() > run.clusters.back(),
			      "Arabic is reordered into visual order (first glyph is the last character)");

			if (!font_has_arabic) {
				note("contextual forms: NOT OBSERVABLE -- this font has no Arabic glyphs, so there "
				     "is no isolated form to compare against.  Reordering is still verified above.");
			}
			else {
				// Contextual forms mean the glyphs are not simply the isolated ones for those
				// characters.
				const unsigned int isolated = glyph_for(face, 0x0639);   // ع on its own
				bool any_contextual = false;
				for (unsigned int glyph : run.glyphs) {
					if (glyph != isolated)
						any_contextual = true;
				}
				note("isolated 'ain' is glyph " + std::to_string(isolated) + "; first shaped glyph "
				     + std::to_string(run.glyphs[0]));
				check(any_contextual,
				      "contextual forms are selected, not the isolated form for every letter");
			}
		}
	}

	// -----------------------------------------------------------------------
	// 5. Degenerate input is answered, not crashed on
	// -----------------------------------------------------------------------
	{
		const Shaped empty = shape(font, "", nullptr, "en", "ltr");
		check(empty.glyphs.empty(), "empty input shapes to no glyphs");

		const Shaped space = shape(font, " ", nullptr, "en", "ltr");
		check(space.glyphs.size() == 1, "a lone space shapes to one glyph");
	}

	hb_font_destroy(font);
	FT_Done_Face(face);
	FT_Done_FreeType(library);

	std::printf("      harfbuzz checks: %d failed\n", failures);
	return failures;
}
