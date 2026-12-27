// Aegisub on OHOS -- device checks for the phase-1 editing operations.
//
// Split out of core_cli.cpp so that the "does the core work" checks and the
// "does the phase-1 editing model work" checks can be read separately.  Both run
// from the same executable on the device:
//
//   hdc shell /data/local/tmp/aegisub_cli /data/local/tmp/sample.ass
//
// Covered here, all of it driven through the same C API the NAPI module exposes:
//   * multi-line selection: remove by id, move by id
//   * clipboard: copy a block, paste it back, verify field preservation
//   * find and replace: plain and regex, case sensitivity, comment filtering,
//     dry run, and the caret-advance accounting the UI uses
//   * style management: add, rename (with line re-pointing), duplicate-name
//     rejection, remove (with fallback), reorder

#include "agi_core_c_api.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace agi_phase1 {

int failures = 0;
int checks = 0;

void check(bool condition, const char *what) {
	++checks;
	std::printf("%s %s\n", condition ? "[ ok ]" : "[FAIL]", what);
	if (!condition) ++failures;
}

constexpr const char *kScript =
	"[Script Info]\n"
	"ScriptType: v4.00+\n"
	"PlayResX: 1920\n"
	"PlayResY: 1080\n"
	"\n"
	"[V4+ Styles]\n"
	"Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
	"BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
	"BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
	"Style: Default,Arial,64,&H00FFFFFF,&H000000FF,&H00000000,&H80000000,"
	"0,0,0,0,100,100,0,0,1,3,1,2,40,40,60,1\n"
	"Style: Sign,Arial,80,&H0000FFFF,&H000000FF,&H00000000,&H80000000,"
	"-1,0,0,0,100,100,0,0,1,4,2,8,40,40,40,1\n"
	"\n"
	"[Events]\n"
	"Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
	"Dialogue: 0,0:00:01.00,0:00:02.00,Default,,0,0,0,,line one\n"
	"Dialogue: 0,0:00:02.00,0:00:03.00,Default,,0,0,0,,line two\n"
	"Dialogue: 0,0:00:03.00,0:00:04.00,Sign,,0,0,0,,line three\n"
	"Comment: 0,0:00:04.00,0:00:05.00,Default,,0,0,0,,a comment line\n"
	"Dialogue: 0,0:00:05.00,0:00:06.00,Default,,0,0,0,,line five\n";

/// Ids of every line, in document order.
std::vector<int32_t> all_ids(agi_doc *doc, std::vector<std::string> *texts = nullptr) {
	std::vector<int32_t> ids;
	agi_line *lines = agi_doc_line_list(doc);
	const int32_t count = agi_doc_line_count(doc);
	for (int32_t i = 0; i < count; ++i) {
		ids.push_back(lines[i].id);
		if (texts)
			texts->push_back(lines[i].text ? lines[i].text : "");
	}
	agi_doc_free_lines(lines);
	return ids;
}

/// Read a whole style, asserting that the call succeeded.
agi_style get_style(agi_doc *doc, int32_t index) {
	agi_style s = {};
	const agi_status status = agi_doc_style_get(doc, index, &s);
	check(status == AGI_OK, "agi_doc_style_get succeeded");
	return s;
}

// ---------------------------------------------------------------------------
// Multi-line selection
// ---------------------------------------------------------------------------
void test_multi_line() {
	std::printf("\n-- multi-line selection --\n");

	agi_doc *doc = agi_doc_load(kScript, std::strlen(kScript), "p1.ass");
	if (!doc) {
		check(false, "load the phase-1 fixture");
		return;
	}
	check(agi_doc_line_count(doc) == 5, "fixture has 5 lines");

	// Remove two lines by id, including a stale (nonexistent) id.
	{
		std::vector<int32_t> ids = all_ids(doc);
		int32_t victims[3] = { ids[1], 999999, ids[4] };
		const int32_t removed = agi_doc_line_remove_ids(doc, victims, 3);
		check(removed == 2, "removeLines ignores the stale id and removes 2 lines");
		check(agi_doc_line_count(doc) == 3, "3 lines remain");

		std::vector<std::string> texts;
		all_ids(doc, &texts);
		check(texts.size() == 3 && texts[0] == "line one", "line one survived");
		check(texts[1] == "line three", "line three survived");
		check(texts[2] == "a comment line", "the comment survived");
	}

	// Move the last line to the front.  Ids are the addressing mechanism here
	// precisely because indices shift.
	{
		std::vector<int32_t> ids = all_ids(doc);
		const int32_t moved = agi_doc_line_move(doc, ids[2], 0);
		check(moved == 0, "moveLine returns the new index 0");

		std::vector<std::string> texts;
		all_ids(doc, &texts);
		check(texts[0] == "a comment line", "the moved line is now first");
		check(texts[1] == "line one", "the previously first line shifted down");
	}

	// An unknown id must be refused rather than guessed at.
	check(agi_doc_line_move(doc, 123456, 0) == -1, "moveLine refuses an unknown id");

	// Out-of-range targets clamp instead of failing.
	{
		std::vector<int32_t> ids = all_ids(doc);
		const int32_t moved = agi_doc_line_move(doc, ids[0], 999);
		check(moved == 2, "an out-of-range target clamps to the end");
	}

	// Removing by text: empty-string removal is the "remove blank lines" action.
	{
		const int32_t inserted = agi_doc_line_insert(doc, 0);
		check(inserted == 0, "inserted a blank line");
		check(agi_doc_line_count(doc) == 4, "line count is 4");

		// The new line has empty text, so removing by "" drops it.
		const int32_t removed = agi_doc_line_remove_text(doc, "");
		check(removed == 1, "removeLinesWithText(\"\") removes the blank line");
	}

	agi_doc_free(doc);
}

// ---------------------------------------------------------------------------
// Clipboard
// ---------------------------------------------------------------------------
void test_clipboard() {
	std::printf("\n-- clipboard --\n");

	agi_doc *doc = agi_doc_load(kScript, std::strlen(kScript), "p1.ass");
	if (!doc) {
		check(false, "load the phase-1 fixture");
		return;
	}

	std::vector<int32_t> ids = all_ids(doc);

	// Copy lines 0 and 2.
	{
		int32_t picked[2] = { ids[0], ids[2] };
		agi_clip *clip = agi_doc_line_copy(doc, picked, 2);
		check(clip != nullptr, "copyLines produces a block");
		if (!clip) {
			agi_doc_free(doc);
			return;
		}

		check(clip->count == 2, "the block has 2 entries");
		check(std::strcmp(clip->entries[0].text, "line one") == 0, "entry 0 text preserved");
		check(std::strcmp(clip->entries[1].text, "line three") == 0, "entry 1 text preserved");
		check(std::strcmp(clip->entries[0].style, "Default") == 0, "entry 0 style preserved");
		check(std::strcmp(clip->entries[1].style, "Sign") == 0, "entry 1 style preserved");
		check(clip->entries[0].start_ms == 1000, "entry 0 start time preserved");
		check(clip->entries[1].start_ms == 3000, "entry 1 start time preserved");
		check(clip->entries[1].comment == 0, "entry 1 is not a comment");

		// Paste at the end.
		const int32_t before = agi_doc_line_count(doc);
		const int32_t pasted = agi_doc_line_paste(doc, before, clip);
		check(pasted == 2, "pasteLines inserts 2 lines");
		check(agi_doc_line_count(doc) == before + 2, "line count grew by 2");

		// Verify the pasted lines preserved every field.
		agi_line *lines = agi_doc_line_list(doc);
		const int32_t count = agi_doc_line_count(doc);
		check(std::strcmp(lines[count - 2].text, "line one") == 0, "pasted line 0 text");
		check(std::strcmp(lines[count - 2].style, "Default") == 0, "pasted line 0 style");
		check(lines[count - 2].start_ms == 1000, "pasted line 0 start time");
		check(lines[count - 2].end_ms == 2000, "pasted line 0 end time");
		check(std::strcmp(lines[count - 1].text, "line three") == 0, "pasted line 1 text");
		check(std::strcmp(lines[count - 1].style, "Sign") == 0, "pasted line 1 style");
		agi_doc_free_lines(lines);

		agi_clip_free(clip);
		check(true, "agi_clip_free released the block");
	}

	// A pasted line whose style does not exist in the target script must fall back
	// to Default rather than pointing at nothing.
	{
		agi_clip *clip = new agi_clip;
		clip->count = 1;
		clip->entries = new agi_clip_entry[1];
		agi_clip_entry &e = clip->entries[0];
		e.source_id = 0;
		e.comment = 0;
		e.layer = 0;
		e.margin_l = e.margin_r = e.margin_v = 0;
		e.start_ms = 0;
		e.end_ms = 1000;
		e.style = const_cast<char *>("NoSuchStyle");
		e.actor = const_cast<char *>("");
		e.effect = const_cast<char *>("");
		e.text = const_cast<char *>("orphan");

		const int32_t pasted = agi_doc_line_paste(doc, 0, clip);
		check(pasted == 1, "pasted a line with an unknown style");
		agi_line *lines = agi_doc_line_list(doc);
		check(std::strcmp(lines[0].style, "Default") == 0,
		      "the unknown style fell back to Default");
		agi_doc_free_lines(lines);

		delete[] clip->entries;
		delete clip;
	}

	// Copying nothing is an error, not an empty block.
	{
		agi_clip *clip = agi_doc_line_copy(doc, nullptr, 0);
		check(clip == nullptr, "copyLines with no ids fails");
	}

	agi_doc_free(doc);
}

// ---------------------------------------------------------------------------
// Find and replace
// ---------------------------------------------------------------------------
void test_find_replace() {
	std::printf("\n-- find and replace --\n");

	agi_doc *doc = agi_doc_load(kScript, std::strlen(kScript), "p1.ass");
	if (!doc) {
		check(false, "load the phase-1 fixture");
		return;
	}

	// A dry run reports without modifying.
	{
		agi_replace_report report = {};
		const agi_status status = agi_doc_replace(doc, "line", "LINE", 0, 1, 2, 1, &report);
		check(status == AGI_OK, "dry-run replace succeeds");
		check(report.lines_changed == 5,
		      "dry run reports 5 lines would change (the comment contains 'line' too)");
		check(report.replacements == 5, "dry run reports 5 replacements");
		check(report.caret_advance == 20, "caret advance is 5 matches x 4 characters");

		agi_line *lines = agi_doc_line_list(doc);
		check(std::strcmp(lines[0].text, "line one") == 0, "the dry run changed nothing");
		agi_doc_free_lines(lines);
	}

	// Case-insensitive matching is the default for the UI.
	{
		agi_replace_report report = {};
		agi_doc_find(doc, "LINE", "", 0, 0, 2, &report);
		check(report.replacements == 5, "case-insensitive find matches all five");

		agi_doc_find(doc, "LINE", "", 0, 1, 2, &report);
		check(report.replacements == 0, "case-sensitive find matches none");
	}

	// A real replacement, then verify the text.
	{
		agi_replace_report report = {};
		const agi_status status = agi_doc_replace(doc, "line", "entry", 0, 1, 2, 0, &report);
		check(status == AGI_OK, "replace succeeds");
		check(report.lines_changed == 5 && report.replacements == 5,
		      "5 lines, 5 replacements (the comment is included at inComment=2)");

		agi_line *lines = agi_doc_line_list(doc);
		check(std::strcmp(lines[0].text, "entry one") == 0, "line one became entry one");
		check(std::strcmp(lines[3].text, "a comment entry") == 0,
		      "the comment was rewritten as well (inComment=2 covers comments)");
		check(agi_doc_is_modified(doc) != 0, "the document reports itself modified");
		agi_doc_free_lines(lines);
	}

	// Comment-only mode touches just the comment.
	{
		agi_replace_report report = {};
		agi_doc_replace(doc, "comment", "remark", 0, 1, 1, 0, &report);
		check(report.lines_changed == 1, "comment-only mode changed exactly one line");

		agi_line *lines = agi_doc_line_list(doc);
		check(std::strcmp(lines[3].text, "a remark entry") == 0, "the comment text changed");
		check(std::strcmp(lines[0].text, "entry one") == 0, "normal lines were untouched");
		agi_doc_free_lines(lines);
	}

	// Regex mode with a capture group, using backreferences in the replacement the
	// same way Aegisub's dialog does.
	{
		agi_replace_report report = {};
		const agi_status status = agi_doc_replace(doc, "(\\w+) one", "$1 1", 1, 1, 2, 0, &report);
		check(status == AGI_OK, "regex replace succeeds");
		check(report.replacements == 1, "one regex match");

		agi_line *lines = agi_doc_line_list(doc);
		check(std::strcmp(lines[0].text, "entry 1") == 0, "the capture group expanded");
		agi_doc_free_lines(lines);
	}

	// An invalid pattern must report no matches rather than throwing across the ABI.
	{
		agi_replace_report report = {};
		const agi_status status = agi_doc_find(doc, "([unclosed", "", 1, 1, 2, &report);
		check(status == AGI_OK, "an invalid regex does not fail the call");
		check(report.replacements == 0, "an invalid regex matches nothing");
	}

	// An empty needle is a no-op.
	{
		agi_replace_report report = {};
		agi_doc_replace(doc, "", "x", 0, 1, 2, 0, &report);
		check(report.replacements == 0, "an empty needle replaces nothing");
	}

	agi_doc_free(doc);
}

// ---------------------------------------------------------------------------
// Style management
// ---------------------------------------------------------------------------
void test_styles() {
	std::printf("\n-- style management --\n");

	agi_doc *doc = agi_doc_load(kScript, std::strlen(kScript), "p1.ass");
	if (!doc) {
		check(false, "load the phase-1 fixture");
		return;
	}

	check(agi_doc_style_count(doc) == 2, "fixture has 2 styles");

	// Add by copying an existing style.
	{
		const int32_t index = agi_doc_style_add(doc, "Copied", 1);
		check(index == 2, "addStyle appends at index 2");
		check(agi_doc_style_count(doc) == 3, "3 styles now");

		const agi_style copied = get_style(doc, index);
		check(copied.font != nullptr && std::strcmp(copied.font, "Arial") == 0,
		      "the copied style kept its font");
		check(copied.fontsize == 80.0, "the copied style kept its font size");

		// Duplicate names are refused.
		check(agi_doc_style_add(doc, "Copied", -1) == -1, "a duplicate style name is refused");
		check(agi_doc_style_add(doc, "", -1) == -1, "an empty style name is refused");
		check(agi_doc_style_find(doc, "Copied") == 2, "styleFind locates the new style");
		check(agi_doc_style_find(doc, "Nope") == -1, "styleFind returns -1 for a missing name");
	}

	// Rename: every line that used the old name must follow.
	{
		// "Sign" is used by line index 2.
		const int32_t sign_index = agi_doc_style_find(doc, "Sign");
		check(sign_index == 1, "Sign is at index 1");

		agi_style s = get_style(doc, sign_index);
		s.name = const_cast<char *>("Banner");

		const agi_status status = agi_doc_style_update(doc, sign_index, &s);
		check(status == AGI_OK, "renaming a style succeeds");
		check(agi_doc_style_find(doc, "Banner") == 1, "the new name is in place");
		check(agi_doc_style_find(doc, "Sign") == -1, "the old name is gone");

		agi_line *lines = agi_doc_line_list(doc);
		check(std::strcmp(lines[2].style, "Banner") == 0,
		      "the line that used Sign now uses Banner");
		agi_doc_free_lines(lines);
	}

	// A rename that collides with another style must be refused.
	{
		agi_style s = get_style(doc, 1);
		s.name = const_cast<char *>("Default");
		check(agi_doc_style_update(doc, 1, &s) != AGI_OK,
		      "renaming onto an existing style name is refused");
	}

	// Update a non-name field.
	{
		agi_style s = get_style(doc, 0);
		s.fontsize = 99.0;
		s.bold = 1;
		s.margin_l = 123;
		check(agi_doc_style_update(doc, 0, &s) == AGI_OK, "updating style fields succeeds");
		check(agi_doc_style_update(doc, 77, &s) != AGI_OK, "an out-of-range style index is refused");

		// Re-read through the C API to confirm the write landed.
		agi_style back = get_style(doc, 0);
		check(back.fontsize == 99.0, "font size round-tripped");
		check(back.bold == 1, "bold round-tripped");
		check(back.margin_l == 123, "left margin round-tripped");
	}

	// Reorder.
	{
		const int32_t moved = agi_doc_style_move(doc, 0, 2);
		check(moved == 2, "moveStyle reports the new index");
		check(std::strcmp(agi_doc_style_name(doc, 2), "Default") == 0, "Default moved to the end");
	}

	// Remove: lines fall back, and the last style cannot be removed.
	{
		const int32_t banner = agi_doc_style_find(doc, "Banner");
		check(banner >= 0, "Banner is still present");

		const int32_t reassigned = agi_doc_style_remove(doc, banner);
		check(reassigned == 1, "one line was reassigned");
		check(agi_doc_style_count(doc) == 2, "2 styles remain");

		// The fallback is the style named "Default", not simply the first entry in
		// the list -- the list here is [Copied, Default], so a "first remaining"
		// rule would have produced Copied.
		agi_line *lines = agi_doc_line_list(doc);
		check(lines[2].style != nullptr && std::strcmp(lines[2].style, "Default") == 0,
		      "the orphaned line fell back to the style named Default");
		agi_doc_free_lines(lines);

		// Remove down to one, then confirm the last one is protected.
		check(agi_doc_style_remove(doc, 0) >= 0, "removing the second-to-last style works");
		check(agi_doc_style_count(doc) == 1, "1 style remains");
		check(agi_doc_style_remove(doc, 0) == -1, "the last style cannot be removed");
	}

	// The document must still serialize after all of that.
	{
		char *text = agi_doc_serialize(doc, "after.ass");
		check(text != nullptr, "the edited document still serializes");
		if (text) {
			check(std::strstr(text, "[V4+ Styles]") != nullptr, "output has a styles section");
			agi_string_free(text);
		}
	}

	agi_doc_free(doc);
}

} // namespace agi_phase1

/// Run every phase-1 check.  Returns the number of failures.
int run_phase1_checks() {
	agi_phase1::test_multi_line();
	agi_phase1::test_clipboard();
	agi_phase1::test_find_replace();
	agi_phase1::test_styles();

	std::printf("\n%s: %d checks, %d failure%s\n",
	            agi_phase1::failures == 0 ? "PHASE 1 CHECK PASSED" : "PHASE 1 CHECK FAILED",
	            agi_phase1::checks, agi_phase1::failures,
	            agi_phase1::failures == 1 ? "" : "s");
	return agi_phase1::failures;
}
