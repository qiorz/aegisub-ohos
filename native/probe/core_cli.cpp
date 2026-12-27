// Aegisub on OHOS -- end-to-end check of the subtitle core on a device.
//
// This is the functional counterpart to native/probe/probe_main.cpp: instead of
// checking platform primitives, it drives the real Aegisub pipeline through the
// same C API the NAPI module uses:
//
//   agi_doc_new / agi_doc_load / agi_doc_load_file
//   agi_doc_line_list / agi_doc_style_list / agi_doc_info_list
//   agi_doc_line_set_text / set_times / insert / remove
//   agi_doc_shift_times / scale_times / sort / strip_tags / merge_identical
//   agi_doc_character_count / agi_doc_serialize / agi_doc_save_file
//
// Run it on a device with:
//   hdc file send aegisub_cli /data/local/tmp/
//   hdc shell /data/local/tmp/aegisub_cli /data/local/tmp/sample.ass
//
// It exercises real ASS text (including override tags and CJK) and exits non-zero
// on the first failed expectation, so it can be scripted.

#include "agi_core_c_api.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const char *what) {
	++checks;
	std::printf("%s %s\n", condition ? "[ ok ]" : "[FAIL]", what);
	if (!condition) ++failures;
}

/// A script that covers the interesting paths: script info, two styles, comments,
/// override tags, CJK text, and lines with and without a style override.
constexpr const char *kSample =
	"[Script Info]\n"
	"Title: OHOS core test\n"
	"ScriptType: v4.00+\n"
	"PlayResX: 1280\n"
	"PlayResY: 720\n"
	"WrapStyle: 0\n"
	"\n"
	"[V4+ Styles]\n"
	"Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
	"BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
	"BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
	"Style: Default,Arial,48,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,"
	"0,0,0,0,100,100,0,0,1,2,2,2,10,10,10,1\n"
	"Style: Title,Arial,72,&H00FF0000,&H000000FF,&H00000000,&H00000000,"
	"-1,0,0,0,100,100,0,0,1,3,2,8,10,10,20,1\n"
	"\n"
	"[Events]\n"
	"Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
	"Dialogue: 0,0:00:01.00,0:00:03.50,Default,,0,0,0,,Hello, world!\n"
	"Dialogue: 0,0:00:03.50,0:00:06.00,Default,,0,0,0,,{\\i1}italic{\\i0} and {\\b1}bold{\\b0}\n"
	"Dialogue: 0,0:00:06.00,0:00:09.00,Title,,0,0,0,,Aegisub on OHOS\n"
	"Comment: 0,0:00:09.00,0:00:10.00,Default,,0,0,0,,this line is commented\n"
	"Dialogue: 0,0:00:10.00,0:00:12.00,Default,,0,0,0,,"
	"\xE4\xB8\xAD\xE6\x96\x87\xE5\xAD\x97\xE5\xB9\x95\n";

void print_style_names(const agi_doc *doc) {
	const int32_t count = agi_doc_style_count(doc);
	std::printf("      styles (%d):", count);
	for (int32_t i = 0; i < count; ++i)
		std::printf(" %s", agi_doc_style_name(doc, i) ? agi_doc_style_name(doc, i) : "?");
	std::printf("\n");
}

} // namespace

/// Everything lives in `run` so that main() can catch and report, instead of the
/// process dying with "terminating due to uncaught exception" and hiding both the
/// type and the message -- which is exactly what happened the first time this ran
/// on a device.
static int run(const char *path, const char *audio_dir, const char *font_path, bool enable_libass);

/// Phase-1 editing checks (selection, clipboard, find/replace, styles) live in
/// probe/phase1_checks.cpp so that the two sets of checks stay readable.
/// Returns the number of failures.
int run_phase1_checks();

/// Syntax-highlighting checks live in probe/highlight_checks.cpp.
/// Returns the number of failures.
int run_highlight_checks();

/// Audio decoding and waveform checks live in probe/audio_checks.cpp.
/// Returns the number of failures.
int run_audio_checks(const char *fixture_dir);

/// Playback checks live in probe/playback_checks.cpp.  Kept separate from the audio
/// checks because playback needs only OHAudio, while decoding needs the ArkTS runtime --
/// so this suite runs in the CLI and that one cannot.
/// Returns the number of failures.
int run_playback_checks(const char *fixture_dir);

/// Audio timing controller checks live in probe/timing_checks.cpp.
/// Returns the number of failures.
int run_timing_checks();

/// Waveform viewport checks live in probe/wave_checks.cpp.  The coordinate transforms and
/// gesture classification need no GL, which is why the view is a separate translation unit
/// from the renderer -- so this suite runs where the renderer cannot.
/// Returns the number of failures.
int run_wave_checks(const char *fixture_dir);

/// Print every `[Script Info]` entry of the loaded script.
///
/// A diagnostic rather than a check: when the UI cannot find a property, the first question
/// is whether the core holds it at all, and that is faster to answer here than through the
/// app's log.
void dump_script_info(agi_doc *doc);

/// Audio-file resolution checks: reading the script's `Audio File` property and turning it
/// into candidate paths.  Returns the number of failures.
int run_audio_file_checks();

/// Spectrum derivation checks: a known frequency must land in a known bin.
///
/// These matter more than most, because a wrong FFT still *looks* like a spectrum.  The picture
/// cannot be the evidence, so the checks use inputs whose answers are known exactly.
int run_spectrum_checks();

/// FreeType checks: can a system font be loaded and a glyph rasterised?
///
/// The bottom of the subtitle-preview stack, verified before the rest of it is attempted.  The
/// font path is a separate argument because the fonts live in a system directory the check
/// cannot assume.
int run_freetype_checks(const char *font_path);

/// HarfBuzz checks: shaping, verified through properties only correct shaping has.
///
/// Reuses the same font argument as FreeType, because shaping needs a font and there is no reason
/// to make the caller supply it twice.
int run_harfbuzz_checks(const char *font_path);

/// FriBidi checks: the bidirectional algorithm over the port-generated lookup tables.
///
/// Takes no font, because bidi is a property of the text and of the Unicode data rather than of any
/// typeface -- so these stay meaningful even where no font is available.
int run_fribidi_checks();

/// libass checks: the whole text chain at once, asked whether a line renders.
///
/// Takes the font *directory* rather than a font file, because discovering fonts is part of what is
/// being tested: the port replaces fontconfig with a directory walk, and that walk is the port's
/// own code rather than libass's.
int run_libass_checks(const char *font_dir);
int run_change_checks();


int main(int argc, char **argv) {
	// Line buffering only, so that when a crash truncates the process the last
	// line printed is the one that was executing.  This matters because the
	// device gives no debugger and libc++abi's "terminating due to uncaught
	// exception" message does not carry the call site.
	std::setvbuf(stdout, nullptr, _IOLBF, 0);

	const char *path = argc > 1 ? argv[1] : nullptr;
	// Optional second argument: the directory holding the generated audio
	// fixtures.  Without it the audio checks report themselves as skipped.
	const char *audio_dir = argc > 2 ? argv[2] : nullptr;
	// Optional third argument: a font file to load.  Separate from the audio fixtures because it
	// comes from a different place (the system font directory) and the checks report themselves
	// as skipped without it.
	const char *font_path = argc > 3 ? argv[3] : nullptr;
	// A fifth argument opts into the libass section, which is skipped by default.  See the note at
	// the call site: it crashes rather than failing, so it must not run by default.
	bool enable_libass = false;
	for (int i = 1; i < argc; ++i) {
		if (std::strcmp(argv[i], "--libass") == 0)
			enable_libass = true;
	}
	try {
		return run(path, audio_dir, font_path, enable_libass);
	}
	catch (std::exception const &e) {
		std::printf("\nUNCAUGHT EXCEPTION: %s\n", e.what());
		return 2;
	}
	catch (...) {
		std::printf("\nUNCAUGHT NON-STD EXCEPTION\n");
		return 2;
	}
}

static int run(const char *path, const char *audio_dir, const char *font_path, bool enable_libass) {

	std::printf("Aegisub on OHOS -- subtitle core end-to-end check\n");
	std::printf("core version: %s\n\n", agi_version());

	// -----------------------------------------------------------------------
	// 1. Parse a script held in memory.
	// -----------------------------------------------------------------------
	agi_doc *doc = agi_doc_load(kSample, std::strlen(kSample), "sample.ass");
	check(doc != nullptr, "agi_doc_load parses an in-memory ASS script");
	if (!doc) {
		std::printf("      last error: %s\n", agi_last_error());
		return 1;
	}

	check(agi_doc_line_count(doc) == 5, "5 dialogue lines parsed (including the comment)");
	check(agi_doc_style_count(doc) == 2, "2 styles parsed");
	print_style_names(doc);
	// Dumped here, while the document is definitely alive: the property list is what the UI
	// reads to find `Audio File`, so seeing it once per run is worth the four lines.
	dump_script_info(doc);

	int32_t width = 0, height = 0;
	agi_doc_resolution(doc, &width, &height);
	check(width == 1280 && height == 720, "PlayResX/PlayResY read as 1280x720");

	check(std::strcmp(agi_doc_script_type(doc), "v4.00+") == 0, "ScriptType read as v4.00+");
	check(agi_doc_style_find(doc, "Title") == 1, "style lookup by name finds Title at index 1");
	check(agi_doc_style_find(doc, "Nope") == -1, "unknown style reports -1");

	// -----------------------------------------------------------------------
	// 2. Inspect lines and their timing.
	// -----------------------------------------------------------------------
	agi_line *lines = agi_doc_line_list(doc);
	check(lines != nullptr, "agi_doc_line_list allocates a line array");
	if (lines) {
		// Print the parsed values as well as asserting them: when a check fails on
		// a device there is no debugger available, so the actual numbers have to
		// be in the log.
		for (int32_t i = 0; i < agi_doc_line_count(doc); ++i) {
			std::printf("      line %d: %s..%s style=%s comment=%d text=\"%s\"\n", i,
			            "", "", lines[i].style, lines[i].comment, lines[i].text);
		}
		std::printf("      line 0 start_ms=%lld end_ms=%lld\n",
		            static_cast<long long>(lines[0].start_ms),
		            static_cast<long long>(lines[0].end_ms));

		check(lines[0].start_ms == 1000 && lines[0].end_ms == 3500,
		      "line 0 times are 1000..3500 ms");
		check(std::strcmp(lines[0].style, "Default") == 0, "line 0 uses style Default");
		check(std::strcmp(lines[2].style, "Title") == 0, "line 2 uses style Title");
		check(lines[3].comment == 1, "line 3 is flagged as a comment");
		check(lines[0].comment == 0, "line 0 is not a comment");
		check(std::strstr(lines[1].text, "\\i1") != nullptr,
		      "line 1 keeps its override tags in the raw text");
		agi_doc_free_lines(lines);
	}

	// -----------------------------------------------------------------------
	// 3. Character counting (uses the port's grapheme segmentation).
	// -----------------------------------------------------------------------
	{
		// Line 0 raw text "Hello, world!" is 13 characters; the comment line is
		// excluded from the document total by the core.
		const int32_t line0 = agi_doc_line_character_count(doc, 0);
		check(line0 == 13, "line 0 character count is 13");

		// CJK counts per code point: the last line is 4 characters.
		const int32_t cjk = agi_doc_line_character_count(doc, 4);
		check(cjk == 4, "CJK line character count is 4");

		const int32_t total = agi_doc_character_count(doc);
		std::printf("      document character count: %d\n", total);
		check(total > 0, "document character count is positive");
	}

	// -----------------------------------------------------------------------
	// 4. Editing through the C API.
	// -----------------------------------------------------------------------
	check(agi_doc_line_set_text(doc, 0, "Changed text") == AGI_OK, "set line 0 text");
	check(std::strcmp(agi_doc_line_text(doc, 0), "Changed text") == 0, "line 0 text was updated");

	check(agi_doc_line_set_times(doc, 0, 500, 2500) == AGI_OK, "set line 0 times");
	check(agi_doc_line_set_times(doc, 0, 2500, 500) != AGI_OK,
	      "reversed times are rejected");
	check(agi_doc_line_set_style(doc, 0, "Title") == AGI_OK, "set line 0 style to Title");
	check(agi_doc_line_set_style(doc, 0, "Missing") != AGI_OK, "unknown style is rejected");

	check(agi_doc_is_modified(doc) != 0, "the document reports itself modified");

	const int32_t inserted = agi_doc_line_insert(doc, 1);
	check(inserted == 1, "insert a line at index 1");
	check(agi_doc_line_count(doc) == 6, "line count grew to 6");
	check(agi_doc_line_remove(doc, 1) == AGI_OK, "remove the inserted line");
	check(agi_doc_line_count(doc) == 5, "line count back to 5");

	check(agi_doc_shift_times(doc, 1000) == AGI_OK, "shift all times by +1000 ms");
	{
		agi_line probe = {};
		check(agi_doc_line_get(doc, 0, &probe) == AGI_OK, "read back line 0");
		check(probe.start_ms == 1500 && probe.end_ms == 3500,
		      "line 0 shifted from 500..2500 to 1500..3500");
	}

	check(agi_doc_scale_times(doc, 2.0) == AGI_OK, "scale times by 2.0");
	check(agi_doc_scale_times(doc, -1.0) != AGI_OK, "a negative scale factor is rejected");

	check(agi_doc_strip_tags(doc) == AGI_OK, "strip override tags");
	{
		const char *text = agi_doc_line_text(doc, 1);
		check(text && std::strstr(text, "\\i1") == nullptr, "line 1 no longer has override tags");
	}

	check(agi_doc_sort(doc) == AGI_OK, "sort lines by start time");
	check(agi_doc_merge_identical(doc) == AGI_OK, "merge identical lines");
	check(agi_doc_recombine_overlaps(doc) == AGI_OK, "recombine overlapping lines");

	// -----------------------------------------------------------------------
	// 5. Serialize and reload (round trip).
	// -----------------------------------------------------------------------
	char *text = agi_doc_serialize(doc, "roundtrip.ass");
	check(text != nullptr, "agi_doc_serialize produces text");
	if (text) {
		check(std::strstr(text, "[Script Info]") != nullptr, "output has a [Script Info] section");
		check(std::strstr(text, "[V4+ Styles]") != nullptr, "output has a [V4+ Styles] section");
		check(std::strstr(text, "[Events]") != nullptr, "output has an [Events] section");
		check(std::strstr(text, "Format: Layer, Start, End") != nullptr,
		      "output has the event Format line");

		agi_doc *again = agi_doc_load(text, std::strlen(text), "roundtrip.ass");
		check(again != nullptr, "the serialized script parses back");
		if (again) {
			check(agi_doc_line_count(again) == agi_doc_line_count(doc),
			      "round trip preserves the line count");
			check(agi_doc_style_count(again) == 2, "round trip preserves the styles");
			std::printf("      freeing the reparsed document...\n");
			agi_doc_free(again);
			std::printf("      reparsed document freed\n");
		}
		std::printf("      freeing the serialized text...\n");
		agi_string_free(text);
		std::printf("      serialized text freed\n");
	}

	std::printf("      freeing the original document...\n");
	agi_doc_free(doc);
	std::printf("      original document freed\n");
	std::printf("      entering the file I/O section\n");

	// -----------------------------------------------------------------------
	// 6. File I/O and encoding detection, when a path was supplied.
	// -----------------------------------------------------------------------
	if (path) {
		std::printf("\n-- file I/O --\n");
		agi_doc *from_file = agi_doc_load_file(path);
		check(from_file != nullptr, "agi_doc_load_file reads the file from disk");
		if (from_file) {
			std::printf("      parsed %d lines, %d styles\n",
			            agi_doc_line_count(from_file), agi_doc_style_count(from_file));
			check(agi_doc_line_count(from_file) > 0, "the file produced at least one line");

			// Save to the app's own temp location, then read it back.
			const std::string out = std::string(path) + ".out.ass";
			check(agi_doc_save_file(from_file, out.c_str()) == AGI_OK, "agi_doc_save_file writes");

			agi_doc *reloaded = agi_doc_load_file(out.c_str());
			check(reloaded != nullptr, "the saved file loads again");
			if (reloaded) {
				check(agi_doc_line_count(reloaded) == agi_doc_line_count(from_file),
				      "saved file round trip preserves the line count");
				agi_doc_free(reloaded);
			}

			// Export to SRT proves the non-ASS writer path works too.
			//
			// The non-ASS writers are file oriented, so the core routes them
			// through a temporary file.  Failures are reported as nullptr plus
			// agi_last_error(), not as an exception across the ABI.
			char *srt = agi_doc_serialize(from_file, "out.srt");
			check(srt != nullptr, "serialize to SRT succeeds");
			if (srt) {
				check(std::strstr(srt, "-->") != nullptr, "SRT output contains a timing arrow");
				agi_string_free(srt);
			}
			else {
				std::printf("      SRT export failed: %s\n", agi_last_error());
			}

			agi_doc_free(from_file);
		}
		else {
			std::printf("      last error: %s\n", agi_last_error());
		}
	}
	else {
		std::printf("\n(no file path given; skipping the file I/O checks)\n");
	}

	// -----------------------------------------------------------------------
	// 7. Phase-1 editing operations.
	// -----------------------------------------------------------------------
	failures += run_phase1_checks();

	// -----------------------------------------------------------------------
	// 8. Syntax highlighting.
	// -----------------------------------------------------------------------
	failures += run_highlight_checks();

	// -----------------------------------------------------------------------
	// 9. Audio decoding and waveform summarisation.
	// -----------------------------------------------------------------------
	failures += run_audio_checks(audio_dir);

	// -----------------------------------------------------------------------
	// 10. Playback through the platform renderer.
	//
	// Separate from the audio checks above because the two have different platform
	// requirements: decoding needs the OHOS media stack (and therefore the ArkTS
	// runtime, so it only runs inside the application), while playback needs only
	// OHAudio, which a shell program can load.
	// -----------------------------------------------------------------------
	failures += run_playback_checks(audio_dir);

	// -----------------------------------------------------------------------
	// 11. The audio timing controller (touch interaction model).
	// -----------------------------------------------------------------------
	failures += run_timing_checks();

	// -----------------------------------------------------------------------
	// 12. The waveform viewport and its gestures.
	// -----------------------------------------------------------------------
	failures += run_wave_checks(audio_dir);

	// -----------------------------------------------------------------------
	// 13. The script's Audio File property, and resolving it to a path.
	// -----------------------------------------------------------------------
	// No document is dumped here: the one loaded above is freed partway through the
	// numbered sections, and reading it afterwards would print garbage entry counts rather
	// than fail -- which is exactly the kind of mistake this suite exists to catch, so it is
	// not repeated in the suite itself.
	failures += run_audio_file_checks();

	// -----------------------------------------------------------------------
	// 14. The spectrum derivation.
	// -----------------------------------------------------------------------
	// After the audio sections, because it is the one part of the audio display whose correctness
	// cannot be judged by looking at it.
	failures += run_spectrum_checks();

	// -----------------------------------------------------------------------
	// 15. FreeType, the bottom of the subtitle-preview stack.
	// -----------------------------------------------------------------------
	failures += run_freetype_checks(font_path);

	// -----------------------------------------------------------------------
	// 16. HarfBuzz: turning characters into positioned glyphs.
	// -----------------------------------------------------------------------
	failures += run_harfbuzz_checks(font_path);

	// -----------------------------------------------------------------------
	// 17. FriBidi: text direction, reordering, mirroring and joining.
	// -----------------------------------------------------------------------
	// These run whatever the font situation is, because none of them needs a font: bidi is a
	// property of the text and of the Unicode data.
	failures += run_fribidi_checks();

	// -----------------------------------------------------------------------
	// 18. libass: the entire text chain, rendering a real subtitle line.
	// -----------------------------------------------------------------------
	// Last, because it depends on everything above it: a failure here is a failure of the chain,
	// and by this point the earlier sections have already said which link is weak.
	//
	// **Off by default, and run explicitly with `--libass`.**  This section currently crashes the
	// process rather than failing a check (see docs/STATUS.md §3.6), and a crash takes every check
	// after it with it -- so leaving it in the default run would make the whole suite unusable while
	// the fault is being found.  A section that cannot fail gracefully must not be able to stop the
	// others from reporting; the switch keeps the section runnable and the rest of the suite honest.
	// Runs by default now.  It was opt-in while it crashed, because a crash takes every check after
	// it with it -- see docs/STATUS.md §3.6.
	failures += run_libass_checks("/system/fonts");

	// ---------------------------------------------------------------------
	// 19. The document change record, which the incremental front end is built on.
	// ---------------------------------------------------------------------
	// After the edits above, so it runs against a document that has been through real use rather
	// than one built only for it.
	failures += run_change_checks();


	std::printf("\n%s: %d checks, %d failure%s\n",
	            failures == 0 ? "CORE CHECK PASSED" : "CORE CHECK FAILED",
	            checks, failures, failures == 1 ? "" : "s");
	return failures == 0 ? 0 : 1;
}
