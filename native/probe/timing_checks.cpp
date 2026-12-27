// Aegisub on OHOS -- on-device checks for the audio timing controller.
//
// Why these can run in the CLI
// ---------------------------
// The timing controller has no platform dependency: it is upstream's own dialogue and
// karaoke logic over an AssFile, plus the port's touch-facing C wrapper.  That makes it
// the one part of the audio stack a shell program can exercise end to end -- the decoder
// needs the ArkTS runtime, and playback needs a real application process (see
// docs/STATUS.md).  So the timing logic is verified here, on the device.
//
// What is actually being verified
// -------------------------------
// Not "the controller could be constructed".  Constructing it proves nothing about
// whether it found the active line, computed sensible ranges, or moved the right marker
// when dragged.  Every check below asserts on a value that would be wrong if the
// plumbing were wrong: the ranges, the line times after a drag, the fact that a commit
// reached the file.

#include "agi_core_c_api.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace agi_timing_checks {
namespace {

int failures = 0;
int checks = 0;

void check(bool ok, std::string const &what) {
	++checks;
	if (ok) {
		std::printf("      [ ok ] %s\n", what.c_str());
	}
	else {
		++failures;
		std::printf("      [FAIL] %s\n", what.c_str());
	}
}

void note(std::string const &what) {
	std::printf("             %s\n", what.c_str());
}

/// A three-line script with distinct, well-separated times.
///
/// Deliberately not a single line: almost every interesting timing behaviour (which line
/// is active, which markers belong to it, whether the ranges follow the selection) is
/// invisible with one line.
const char *kScript =
	"[Script Info]\n"
	"ScriptType: v4.00+\n"
	"PlayResX: 1280\n"
	"PlayResY: 720\n"
	"\n"
	"[V4+ Styles]\n"
	"Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
	"BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
	"BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
	"Style: Default,Arial,48,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,"
	"100,100,0,0,1,2,0,2,10,10,10,1\n"
	"\n"
	"[Events]\n"
	"Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
	"Dialogue: 0,0:00:01.00,0:00:03.00,Default,,0,0,0,,first line\n"
	"Dialogue: 0,0:00:05.00,0:00:07.00,Default,,0,0,0,,second line\n"
	"Dialogue: 0,0:00:09.00,0:00:11.00,Default,,0,0,0,,third line\n";

/// A karaoke line, for the syllable-timing controller.
const char *kKaraokeScript =
	"[Script Info]\n"
	"ScriptType: v4.00+\n"
	"PlayResX: 1280\n"
	"PlayResY: 720\n"
	"\n"
	"[V4+ Styles]\n"
	"Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
	"BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
	"BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
	"Style: Default,Arial,48,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,"
	"100,100,0,0,1,2,0,2,10,10,10,1\n"
	"\n"
	"[Events]\n"
	"Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
	"Dialogue: 0,0:00:01.00,0:00:04.00,Default,,0,0,0,,{\\k50}ka{\\k50}ra{\\k50}o{\\k50}ke\n";

/// A line's start and end as the *controller* sees them.
///
/// Deliberately not agi_doc_line_get(index): the parser sorts the event list by start
/// time, so the document's index order and the order the fixture text lists lines in
/// differ, and one of the first versions of this suite asserted against the wrong line
/// for exactly that reason.  Selecting the line and asking the controller keeps both
/// sides on one definition of "which line".
bool active_line_times(agi_timing *timing, int32_t index, int64_t *start, int64_t *end) {
	if (agi_timing_select_line(timing, index) != AGI_OK)
		return false;
	agi_time_range range = {};
	if (agi_timing_active_range(timing, &range) != AGI_OK)
		return false;
	if (start) *start = range.begin_ms;
	if (end) *end = range.end_ms;
	return true;
}

/// How many dialogue lines the document has.
int32_t line_count(agi_doc *doc) {
	return agi_doc_line_count(doc);
}

/// The index whose line currently starts at `ms`, or -1.
///
/// Lets a check say "the line that was at 9000" without hard-coding an index that the
/// parser's sort order decides.
int32_t find_line_starting_at(agi_timing *timing, agi_doc *doc, int64_t ms) {
	for (int32_t i = 0; i < line_count(doc); ++i) {
		int64_t start = 0, end = 0;
		if (active_line_times(timing, i, &start, &end) && start == ms)
			return i;
	}
	return -1;
}

} // namespace

int run_timing_checks() {
	std::printf("\n-- timing controller --\n");

	// -----------------------------------------------------------------------
	// 1. A controller over a timed document
	// -----------------------------------------------------------------------
	agi_doc *doc = agi_doc_load(kScript, std::strlen(kScript), "timing.ass");
	check(doc != nullptr, "the fixture script loads");
	if (!doc) {
		std::printf("             last error: %s\n", agi_last_error());
		return 1;
	}

	agi_timing *timing = agi_timing_create(doc);
	check(timing != nullptr, "the dialogue timing controller is created");
	if (!timing) {
		std::printf("             last error: %s\n", agi_last_error());
		agi_doc_free(doc);
		return 1;
	}

	// The controller follows the selection, and the parser leaves no line active, so
	// without this every range below would be empty and the suite would pass while
	// proving nothing.
	check(agi_timing_select_line(timing, 1) == AGI_OK, "line 1 is selected");
	check(agi_timing_active_line(timing) == 1, "the controller reports line 1 as active");

	// -----------------------------------------------------------------------
	// 2. Ranges come from the active line
	// -----------------------------------------------------------------------
	{
		agi_time_range active = {};
		check(agi_timing_active_range(timing, &active) == AGI_OK, "the active range is available");
		note("active range = " + std::to_string(active.begin_ms) + ".."
		     + std::to_string(active.end_ms) + " ms");
		// Line 1 is 0:00:05.00..0:00:07.00 in the fixture.
		check(active.begin_ms == 5000 && active.end_ms == 7000,
		      "the active range matches line 1's times (5000..7000)");

		agi_time_range primary = {};
		check(agi_timing_primary_range(timing, &primary) == AGI_OK,
		      "the primary playback range is available");
		check(primary.begin_ms == active.begin_ms && primary.end_ms == active.end_ms,
		      "the primary playback range is the active line");

		agi_time_range ideal = {};
		check(agi_timing_ideal_range(timing, &ideal) == AGI_OK,
		      "the ideal visible range is available");
		check(ideal.begin_ms == active.begin_ms && ideal.end_ms == active.end_ms,
		      "the ideal visible range is the active line");
	}

	// Selecting a different line must move every range with it.  Without this the checks
	// above would also pass if the ranges were hard-coded to the fixture.
	check(agi_timing_select_line(timing, 2) == AGI_OK, "line 2 is selected");
	{
		agi_time_range active = {};
		agi_timing_active_range(timing, &active);
		check(active.begin_ms == 9000 && active.end_ms == 11000,
		      "the active range follows the selection (9000..11000)");
	}

	// -----------------------------------------------------------------------
	// 3. Rendering style spans
	// -----------------------------------------------------------------------
	{
		std::vector<agi_timing_span> spans(32);
		const int32_t written = agi_timing_style_spans(timing, 0, 20000, spans.data(),
		                                               static_cast<int32_t>(spans.size()));
		check(written > 0, "the controller reports rendering style spans");
		note(std::to_string(written) + " span(s) over 0..20000 ms");

		bool saw_primary = false;
		int32_t others = 0;
		for (int32_t i = 0; i < written; ++i) {
			if (spans[i].style == AGI_AUDIO_STYLE_PRIMARY) {
				saw_primary = true;
				check(spans[i].begin_ms == 9000 && spans[i].end_ms == 11000,
				      "the primary span is the active line's range");
			}
			else {
				++others;
			}
		}
		check(saw_primary, "the active line is highlighted as primary");
		check(others > 0, "inactive lines are highlighted separately from the active one");

		// A zero-capacity buffer must report zero rather than writing anything, because
		// a UI uses exactly that call to size its buffer.
		check(agi_timing_style_spans(timing, 0, 20000, nullptr, 0) == 0,
		      "a null/zero-capacity span buffer reports zero spans");
	}

	// -----------------------------------------------------------------------
	// 4. The touch interaction model
	// -----------------------------------------------------------------------
	// The part that replaces the desktop's mouse semantics, so it gets the most
	// attention: a grab landing on the wrong marker silently mistimes lines.
	//
	// One behaviour is upstream's and looks like a bug until it is stated: a grab *moves*
	// the active line's start marker to the touched position.  On a desktop that is
	// deliberate -- the click is precise and a drag follows immediately -- and the port
	// keeps it, telling a tap from a drag by whether the finger moved (see
	// agi_timing_drag_to).  So a grab is not a read-only query, and these checks assert on
	// what it did rather than on the line being untouched.
	//
	// The indices are looked up rather than hard-coded because the parser sorts the event
	// list by start time, so the fixture's textual order is not the document's order.
	{
		// The line the fixture declares at 0:00:09.00 (9000..11000).
		const int32_t target = find_line_starting_at(timing, doc, 9000);
		check(target >= 0, "the line starting at 9000 ms can be located");
		if (target < 0) {
			agi_timing_destroy(timing);
			agi_doc_free(doc);
			return failures + 1;
		}
		int64_t start = 0, end = 0;
		active_line_times(timing, target, &start, &end);
		check(start == 9000 && end == 11000, "the located line spans 9000..11000");

		// --- a grab reports a handle and moves the marker to the touch ---------
		agi_timing_handle handle = {};
		check(agi_timing_grab(timing, 9005, 50, 0, &handle) == AGI_OK,
		      "a grab near the start succeeds");
		note("grabbed kind=" + std::to_string(handle.kind) + " line="
		     + std::to_string(handle.line_index) + " pos=" + std::to_string(handle.position_ms));
		check(handle.kind == AGI_HANDLE_ACTIVE_START,
		      "a touch just after the start grabs the start marker");
		check(handle.position_ms == 9000,
		      "the grab reports the marker's position (9000), which is where the UI draws it");

		// --- dragging overrides where the grab left it ------------------------
		// The drag must land the line on 9500, not on the 9005 the grab left it at: the
		// revert-on-drag exists precisely so the finger's final position wins.
		check(agi_timing_drag_to(timing, &handle, 9500, 0) == AGI_OK, "the marker drags");
		check(agi_timing_commit(timing) == AGI_OK, "the change commits to the document");
		active_line_times(timing, target, &start, &end);
		note("after dragging to 9500: " + std::to_string(start) + ".." + std::to_string(end));
		check(start == 9500, "the drag moved the line's start to 9500 ms");
		check(end == 11000, "the drag left the line's end alone");

		// --- a tap that grabbed nothing ---------------------------------------
		// Midway between the boundaries with a tight tolerance: no handle, which is what
		// lets a UI treat this as "seek here" rather than "retime the line".
		check(agi_timing_grab(timing, 10000, 20, 0, &handle) == AGI_OK,
		      "a touch in the middle of the line is handled");
		note("mid-line grab kind=" + std::to_string(handle.kind));
		check(handle.kind == AGI_HANDLE_NONE,
		      "a touch away from both boundaries reports no handle");

		check(agi_timing_drag_to(timing, &handle, 10000, 0) == AGI_ERR_BAD_HANDLE,
		      "a drag after an ungrabbed touch is refused");

		// --- dragging across a commit boundary ---------------------------------
		// A repeated drag must keep working after a commit.
		//
		// This is a regression check, not a formality: it used to fail.  The second drag in
		// a session did nothing and every drag after it applied the *previous* target.  The
		// cause was two baselines inside one comparison -- a grab reported the marker's
		// current position while the revert that followed went back to the last commit --
		// so once a gesture had moved the line, the next drag looked like a tap and kept
		// the grab's movement instead of its own target.
		//
		// The assertions are on exact positions because that is the only thing that
		// distinguishes "the drag worked" from "the drag reported success".
		check(agi_timing_grab(timing, 9500, 50, 0, &handle) == AGI_OK,
		      "grabbed the start at 9500 for a second gesture");
		check(handle.position_ms == 9500,
		      "the grab reports the marker's position, not a stale one");

		check(agi_timing_drag_to(timing, &handle, 6000, 0) == AGI_OK, "dragged to 6000");
		active_line_times(timing, target, &start, &end);
		note("after the second drag, before committing: " + std::to_string(start));
		check(start == 6000,
		      "the second drag moved the line to its own target (6000), not the previous one");

		check(agi_timing_commit(timing) == AGI_OK, "the move commits");
		active_line_times(timing, target, &start, &end);
		note("after the second drag, committed: " + std::to_string(start));
		check(start == 6000, "committing preserves the second drag");

		// A third drag, to rule out "the first two work and then it stops".
		check(agi_timing_grab(timing, 6000, 50, 0, &handle) == AGI_OK, "grabbed at 6000");
		check(agi_timing_drag_to(timing, &handle, 7500, 0) == AGI_OK, "dragged to 7500");
		check(agi_timing_commit(timing) == AGI_OK, "the third move commits");
		active_line_times(timing, target, &start, &end);
		note("after the third drag: " + std::to_string(start));
		check(start == 7500, "a third drag also lands on its own target");

		// --- snapping, and the same drag without it ---------------------------
		// Line 1 (the fixture's first) ends at 3000, which is the snap target.
		//
		// Both directions are checked.  Landing on 3000 proves the snap happened; the same
		// drag with snap_ms = 0 must land on 4050 instead.  Without the second half,
		// "it landed on 3000" would also pass if the marker simply refused to move.
		check(agi_timing_grab(timing, 7500, 50, 0, &handle) == AGI_OK, "grabbed at 7500");
		check(agi_timing_drag_to(timing, &handle, 3050, 100) == AGI_OK,
		      "dragged to 3050 with a 100 ms snap range");
		check(agi_timing_commit(timing) == AGI_OK, "the snapped change commits");
		active_line_times(timing, target, &start, &end);
		note("after dragging to 3050 with 100 ms snap: " + std::to_string(start));
		check(start == 3000, "the drag snapped onto the nearby boundary at 3000 ms");

		check(agi_timing_grab(timing, 3000, 50, 0, &handle) == AGI_OK, "regrabbed at 3000");
		check(agi_timing_drag_to(timing, &handle, 4050, 0) == AGI_OK, "dragged with snapping off");
		check(agi_timing_commit(timing) == AGI_OK, "the unsnapped change commits");
		active_line_times(timing, target, &start, &end);
		note("after dragging to 4050 with no snap: " + std::to_string(start));
		check(start == 4050, "with snapping off the marker lands exactly where it was dropped");
	}

	// -----------------------------------------------------------------------
	// 5. Navigation, on the controller the drag checks have been using
	// -----------------------------------------------------------------------
	// Deliberately the *same* controller as section 4, not a fresh one.
	//
	// This is the regression check for the second defect: an earlier version of these
	// checks created a fresh controller here, because running them on the used one failed
	// --
	//
	//     on a fresh controller   next: 0 -> 1, prev: 1 -> 0
	//     on the used controller  next: 0 -> 0, and commit started failing too
	//
	// -- and the fresh controller hid the problem rather than fixing it.  Repeated
	// grab/revert/drag cycles were leaving the controller in a state where later calls did
	// not work, which the grab-side revert (see agi_timing_grab) is what addressed.
	//
	// So a fresh controller here would silently stop testing the thing that was wrong.
	{
		check(agi_timing_commit(timing) == AGI_OK,
		      "commit still works after repeated drag gestures");
		check(agi_timing_select_line(timing, 0) == AGI_OK, "line 0 is selected");
		check(agi_timing_active_line(timing) == 0, "the controller reports line 0 as active");

		check(agi_timing_next(timing, 0) == AGI_OK, "next reports success");
		const int32_t after_next = agi_timing_active_line(timing);
		note("next: 0 -> " + std::to_string(after_next));
		check(after_next == 1, "next advances to line 1");

		check(agi_timing_prev(timing) == AGI_OK, "prev reports success");
		const int32_t after_prev = agi_timing_active_line(timing);
		note("prev: " + std::to_string(after_next) + " -> " + std::to_string(after_prev));
		check(after_prev == 0, "prev returns to line 0");

		// Selecting a line that does not exist must fail rather than wrap or crash.
		check(agi_timing_select_line(timing, 99) == AGI_ERR_INVALID_ARG,
		      "selecting a nonexistent line is refused");
	}

	// -----------------------------------------------------------------------
	// 6. Degenerate cases
	// -----------------------------------------------------------------------
	{
		check(agi_timing_create(nullptr) == nullptr, "creating from a null document fails");
		check(agi_timing_active_line(nullptr) == -1, "a null controller reports no active line");

		agi_doc *kdoc = agi_doc_load(kKaraokeScript, std::strlen(kKaraokeScript), "k.ass");
		if (kdoc) {
			// No line is selected, so karaoke mode has nothing to time and must say so
			// rather than dereference the active line.
			check(agi_timing_create_karaoke(kdoc) == nullptr,
			      "karaoke mode without an active line is refused");
			agi_doc_free(kdoc);
		}
	}

	// -----------------------------------------------------------------------
	// 7. Karaoke mode
	// -----------------------------------------------------------------------
	{
		agi_doc *kdoc = agi_doc_load(kKaraokeScript, std::strlen(kKaraokeScript), "karaoke.ass");
		check(kdoc != nullptr, "the karaoke fixture loads");
		if (kdoc) {
			check(agi_doc_line_count(kdoc) == 1, "the karaoke fixture has one line");

			// Select through the dialogue controller first: both controllers share the
			// document's context, which is what makes the selection visible to the
			// second one.  This is also the documented precondition for karaoke mode.
			agi_timing *d = agi_timing_create(kdoc);
			if (d) {
				agi_timing_select_line(d, 0);

				agi_timing *kara = agi_timing_create_karaoke(kdoc);
				check(kara != nullptr, "the karaoke timing controller is created");
				if (kara) {
					agi_time_range active = {};
					check(agi_timing_active_range(kara, &active) == AGI_OK,
					      "the karaoke controller reports an active range");
					note("karaoke active range = " + std::to_string(active.begin_ms) + ".."
					     + std::to_string(active.end_ms) + " ms");
					check(active.begin_ms == 1000 && active.end_ms == 4000,
					      "the karaoke range is the line's range (1000..4000)");

					// Four syllables make three internal boundaries plus the line's own
					// ends.  A grab in the middle must find one of them, which is what
					// proves the syllable markers reach the touch layer at all.
					agi_timing_handle h = {};
					check(agi_timing_grab(kara, 2000, 200, 0, &h) == AGI_OK,
					      "a grab in the karaoke display succeeds");
					note("karaoke grab kind=" + std::to_string(h.kind)
					     + " pos=" + std::to_string(h.position_ms));
					check(h.position_ms > 1000,
					      "the karaoke grab found an internal syllable boundary");

					agi_timing_destroy(kara);
				}
				agi_timing_destroy(d);
			}
			agi_doc_free(kdoc);
		}
	}

	agi_timing_destroy(timing);
	agi_doc_free(doc);

	std::printf("      timing checks: %d run, %d failed\n", checks, failures);
	return failures;
}

} // namespace agi_timing_checks

/// The CLI's entry point for this suite; declared in core_cli.cpp.
int run_timing_checks() {
	return agi_timing_checks::run_timing_checks();
}
