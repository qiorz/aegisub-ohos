// Aegisub on OHOS -- on-device checks for the document change record.
//
// Why this exists
// ---------------
// `agi_doc_changes_*` is a new interface, and everything incremental on the front end is about to be
// built on it: the undo history stops cloning the document, and the list stops rebuilding every row.
// If the record is wrong, both of those go wrong in a way that looks like a rendering fault -- a row
// showing stale text, an undo that restores the wrong thing -- and those are hard to trace back to a
// missing index.
//
// So the record is verified on its own first, against the edits the front end actually makes.  Each
// check states what the record should say and then asks it.
//
// The one that matters most is the negative one: an edit that changes nothing must record nothing.
// "The record is empty" and "the record was never written" are the same value, and a front end that
// cannot tell them apart will skip a refresh it needed.

#include "agi_core_c_api.h"

#include <cstdio>
#include <string>
#include <vector>

namespace agi_change_checks {
namespace {

int failures = 0;
int checks = 0;

void check(bool ok, std::string const &what) {
	++checks;
	if (ok) {
		std::printf("      [ ok ] %s\n", what.c_str());
	}
	else {
		std::printf("      [FAIL] %s\n", what.c_str());
		++failures;
	}
}

/// A document with `count` lines, each with distinct text, built without the change record.
///
/// `agi_doc_new` loads Aegisub's default document, which already contains **one** line -- so `count`
/// lines means inserting `count - 1`.  The first version of this fixture inserted `count` and the
/// resulting off-by-one was caught by the count check rather than by a later failure, which is what
/// that check is for.
agi_doc *make_doc(int count) {
	agi_doc *doc = agi_doc_new();
	if (!doc)
		return nullptr;
	for (int i = agi_doc_line_count(doc); i < count; ++i) {
		agi_doc_line_insert(doc, i);
	}
	for (int i = 0; i < count; ++i) {
		const std::string text = "line " + std::to_string(i);
		agi_doc_line_set_text(doc, i, text.c_str());
		agi_doc_line_set_times(doc, i, i * 1000, i * 1000 + 900);
	}
	return doc;
}

int change_count(agi_doc *doc) {
	return agi_doc_change_count(doc);
}

} // namespace

int run_change_checks() {
	std::printf("\n    change record\n");

	// ---------------------------------------------------------------------
	// A clear record, so "nothing recorded" is a statement rather than a default.
	// ---------------------------------------------------------------------
	agi_doc *doc = make_doc(5);
	if (!doc) {
		std::printf("      [FAIL] could not create a document\n");
		return 1;
	}
	check(agi_doc_line_count(doc) == 5, "five lines were created");

	agi_doc_clear_changes(doc);
	check(change_count(doc) == 0, "a cleared record is empty");
	check(agi_doc_changes_all(doc) == 0, "and does not claim everything changed");

	// ---------------------------------------------------------------------
	// A single-line edit names that line, and only that line.
	// ---------------------------------------------------------------------
	agi_doc_clear_changes(doc);
	agi_doc_line_set_text(doc, 2, "{\\i1}changed{\\i0}");
	check(change_count(doc) == 1, "editing one line records one change");
	check(agi_doc_change_index(doc, 0) == 2, "and records the line that was edited");
	check((agi_doc_change_type(doc, 0) & 0x80) != 0,
	      "and records it as a text change (COMMIT_DIAG_TEXT)");
	check(agi_doc_changes_all(doc) == 0, "a single-line edit is describable, so it is not 'all'");

	// Reading the record must not consume it: a list refresh and an undo step are two consumers of
	// the same edit, and the second must still see it.
	check(change_count(doc) == 1, "reading the record twice gives the same answer");

	// ---------------------------------------------------------------------
	// Times and metadata are recorded as their own kinds.
	// ---------------------------------------------------------------------
	agi_doc_clear_changes(doc);
	agi_doc_line_set_times(doc, 3, 100, 200);
	check(change_count(doc) == 1 && agi_doc_change_index(doc, 0) == 3,
	      "editing times records the right line");
	check((agi_doc_change_type(doc, 0) & 0x40) != 0,
	      "and records it as a time change (COMMIT_DIAG_TIME)");

	// ---------------------------------------------------------------------
	// Insertion and removal.
	// ---------------------------------------------------------------------
	agi_doc_clear_changes(doc);
	const int32_t inserted = agi_doc_line_insert(doc, 1);
	check(inserted == 1, "a line was inserted at index 1");
	check(change_count(doc) == 1, "an insertion records one change");
	check(agi_doc_change_index(doc, 0) == 1, "and names the new line's index");

	agi_doc_clear_changes(doc);
	agi_doc_line_remove(doc, 1);
	check(change_count(doc) == 1, "a removal records one change");
	// A removal destroys the line, so there is no surviving index to name.  Reporting -1 is the
	// honest answer, and the type mask is what tells the caller a removal happened.
	// An index is now recorded even for a removal, which is an improvement on naming none: the undo
	// step has to know **where** to put the line back, and "somewhere" is not a position.
	check(agi_doc_change_index(doc, 0) == 1,
	      "and names the position it was removed from, so the line can go back there");

	// ---------------------------------------------------------------------
	// A reorder cannot be described as line indices, and must say so.
	// ---------------------------------------------------------------------
	agi_doc_clear_changes(doc);
	agi_doc_sort(doc);
	check(agi_doc_changes_all(doc) == 1,
	      "a reorder sets 'all', because it moves lines without naming any");

	// A style edit changes how every line is drawn, so it is also 'all'.
	agi_doc_clear_changes(doc);
	agi_doc_info_set(doc, "Title", "changed");
	check(agi_doc_changes_all(doc) == 1, "a script-info edit sets 'all'");

	// ---------------------------------------------------------------------
	// A no-op records nothing -- which is the check that makes the rest usable.
	// ---------------------------------------------------------------------
	agi_doc_clear_changes(doc);
	agi_doc_line_set_text(doc, 0, nullptr); // refused: no text
	check(change_count(doc) == 0 && agi_doc_changes_all(doc) == 0,
	      "a refused edit records nothing at all");

	agi_doc_clear_changes(doc);
	agi_doc_line_set_text(doc, 9999, "out of range");
	check(change_count(doc) == 0, "an out-of-range edit records nothing");

	// ---------------------------------------------------------------------
	// The record answers per edit, not as an accumulation.
	// ---------------------------------------------------------------------
	// ---------------------------------------------------------------------
	// The contract is "clear, then edit" -- so that is what these do.
	// ---------------------------------------------------------------------
	// A record that is not cleared accumulates, which is well defined but not what a caller wanting
	// one edit's changes wants.  Both behaviours are asserted below.
	agi_doc_clear_changes(doc);
	agi_doc_line_set_text(doc, 0, "first");
	check(change_count(doc) == 1 && agi_doc_change_index(doc, 0) == 0,
	      "a cleared record describes exactly the next edit");

	agi_doc_line_set_text(doc, 1, "second");
	check(change_count(doc) == 2 && agi_doc_change_index(doc, 1) == 1,
	      "a record that is not cleared accumulates, so no change is ever lost");

	agi_doc_clear_changes(doc);
	agi_doc_line_set_text(doc, 2, "third");
	check(change_count(doc) == 1 && agi_doc_change_index(doc, 0) == 2,
	      "and clearing again scopes it to the next edit alone");

	// ---------------------------------------------------------------------
	// The prior value, which is the whole reason the incremental history can exist.
	// ---------------------------------------------------------------------
	// A previous attempt built the undo step from the front end by reading the changed indices before
	// the edit and looking the old values up afterwards.  Every step came out empty, because by then
	// the values were the new ones -- so the history recorded nothing and undo silently did nothing.
	//
	// These checks are what that attempt lacked: they assert that the old value is actually there,
	// before any undo code depends on it.
	agi_doc_clear_changes(doc);
	const std::string text_before = [&] {
		const char *t = agi_doc_line_text(doc, 2);
		return t ? std::string(t) : std::string();
	}();
	// The times are read rather than assumed, for the same reason as the text: earlier checks have
	// already edited this line, and a constant here tests the fixture instead of the code.
	int64_t text_start_before = 0;
	int64_t text_end_before = 0;
	{
		agi_line *before_lines = agi_doc_line_list(doc);
		if (before_lines) {
			text_start_before = before_lines[2].start_ms;
			text_end_before = before_lines[2].end_ms;
			agi_doc_free_lines(before_lines);
		}
	}
	agi_doc_line_set_text(doc, 2, "{\\i1}changed{\\i0}");
	{
		agi_change_prior *prior = agi_doc_change_prior(doc, 0);
		if (!prior) {
			check(false, "a text edit records a prior value");
		}
		else {
			// Printed as well as asserted, because the first version of this check failed on a
			// *fixture assumption* rather than on the code: the line at index 2 did not hold what the
			// check believed it held, and a bare FAIL said nothing about which was wrong.
			std::printf("      (prior text \"%s\", times %lld..%lld, style \"%s\")\n",
			            prior->text ? prior->text : "(null)",
			            static_cast<long long>(prior->start_ms),
			            static_cast<long long>(prior->end_ms),
			            prior->style ? prior->style : "(null)");
			// Compared against what the line **actually** held a moment ago, read before the edit --
			// not against a constant.  The first version asserted "line 2" and failed, because earlier
			// checks in this section had already replaced that text with "third".  A check that
			// encodes an assumption about the fixture tests the fixture, not the code.
			check(prior->text != nullptr && std::string(prior->text) == text_before,
			      "and the prior value is the text as it was before the edit");
			// The other fields matter as much as the text: an inverse that restored the text but not
			// the times would look right until someone changed a time and pressed undo.
			// The times here are whatever the line actually held, not a constant the check assumes: this
			// section runs after earlier ones that have already edited the document, and the first
			// version of the check failed on that assumption rather than on the code.
			check(prior->start_ms == text_start_before && prior->end_ms == text_end_before,
			      "and the prior times are the ones from before the edit");
			check(prior->style != nullptr && std::string(prior->style) == "Default",
			      "and the prior style is carried too");
			check(prior->layer == 0 && prior->comment == 0, "and the prior metadata is carried");
			agi_doc_free_prior(prior);
		}
	}

	// Every field, because a partial inverse is the failure this is exposed to prevent.
	agi_doc_clear_changes(doc);
	agi_doc_line_set_actor(doc, 2, "speaker");
	{
		agi_change_prior *prior = agi_doc_change_prior(doc, 0);
		check(prior && prior->actor && std::string(prior->actor).empty(),
		      "changing the actor records the empty actor it had before");
		if (prior)
			agi_doc_free_prior(prior);
	}

	agi_doc_clear_changes(doc);
	int64_t start_before = 0;
	int64_t end_before = 0;
	{
		agi_line *before_lines = agi_doc_line_list(doc);
		if (before_lines) {
			start_before = before_lines[3].start_ms;
			end_before = before_lines[3].end_ms;
			agi_doc_free_lines(before_lines);
		}
	}
	agi_doc_line_set_times(doc, 3, 100, 200);
	{
		agi_change_prior *prior = agi_doc_change_prior(doc, 0);
		check(prior && prior->start_ms == start_before && prior->end_ms == end_before,
		      "changing times records the times from before the edit");
		if (prior)
			agi_doc_free_prior(prior);
	}

	// ---------------------------------------------------------------------
	// An insertion has no prior, and that must be distinguishable from "not recorded".
	// ---------------------------------------------------------------------
	agi_doc_clear_changes(doc);
	agi_doc_line_insert(doc, 1);
	check(agi_doc_change_prior(doc, 0) == nullptr,
	      "an insertion has no prior value, which is different from having an unrecorded one");

	// ---------------------------------------------------------------------
	// A removal **does** have one -- it is what makes the removal reversible.
	// ---------------------------------------------------------------------
	agi_doc_clear_changes(doc);
	const std::string doomed = [&] {
		const char *t = agi_doc_line_text(doc, 4);
		return t ? std::string(t) : std::string();
	}();
	agi_doc_line_remove(doc, 4);
	{
		agi_change_prior *prior = agi_doc_change_prior(doc, 0);
		if (!prior) {
			check(false, "a removal records the line it removed");
		}
		else {
			check(std::string(prior->text ? prior->text : "") == doomed,
			      "and records exactly the text that was removed");
			check(agi_doc_change_index(doc, 0) == 4,
			      "and remembers the position it was removed from, so it can go back there");
			agi_doc_free_prior(prior);
		}
	}

	agi_doc_free(doc);

	// ---------------------------------------------------------------------
	// The cached character count, which is a cache and can therefore be wrong.
	// ---------------------------------------------------------------------
	// `summary()` reports the character count, the front end asks for it on every refresh, and it was
	// 32 ms per refresh at eight thousand lines -- the whole of the incremental refresh cost.  It is now
	// computed on demand and remembered, which introduces exactly one new failure mode: a **stale**
	// number.  That is the worst kind of wrong, because nothing about it looks suspicious.
	//
	// The check is an invariant rather than a table of expected values: for each edit, the change in
	// the document total must equal the change in that one line's own count.  That holds for every
	// edit, so it cannot be satisfied by accident and needs no updating when the fixture changes.
	{
		agi_doc *cache_doc = agi_doc_new();
		while (agi_doc_line_count(cache_doc) < 40)
			agi_doc_line_insert(cache_doc, agi_doc_line_count(cache_doc));
		for (int i = 0; i < 40; ++i) {
			const std::string text = "line " + std::to_string(i) + " text";
			agi_doc_line_set_text(cache_doc, i, text.c_str());
		}

		// Read once so the cache is populated, then compare deltas across each edit.
		check(agi_doc_character_count(cache_doc) > 0,
		      "the character count is computed on the first ask");

		struct Case {
			const char *what;
			int32_t index;
			const char *text;
		};
		const Case cases[] = {
			{"longer text", 3, "a considerably longer line of text"},
			{"shorter text", 5, "x"},
			{"empty text", 7, ""},
			{"override blocks, which are excluded", 9, "{\\i1}{\\b1}visible{\\r}"},
		};
		for (const Case &c : cases) {
			const int32_t before_doc = agi_doc_character_count(cache_doc);
			const int32_t before_line = agi_doc_line_character_count(cache_doc, c.index);
			agi_doc_line_set_text(cache_doc, c.index, c.text);
			const int32_t after_doc = agi_doc_character_count(cache_doc);
			const int32_t after_line = agi_doc_line_character_count(cache_doc, c.index);
			check(after_doc - before_doc == after_line - before_line,
			      std::string("the cached total tracks a line edit exactly (") + c.what + ")");
		}

		// A structural change: removing a line must drop exactly that line's count.
		{
			const int32_t removed_line = agi_doc_line_character_count(cache_doc, 11);
			const int32_t before_doc = agi_doc_character_count(cache_doc);
			const bool was_comment = [&] {
				agi_line *all = agi_doc_line_list(cache_doc);
				const bool c = all && all[11].comment != 0;
				agi_doc_free_lines(all);
				return c;
			}();
			agi_doc_line_remove(cache_doc, 11);
			const int32_t after_doc = agi_doc_character_count(cache_doc);
			check(before_doc - after_doc == (was_comment ? 0 : removed_line),
			      "the cached total drops by exactly a removed line's count");
		}

		// ---------------------------------------------------------------------
		// And the case the cache exists to survive: many edits in a row.
		// ---------------------------------------------------------------------
		// Twenty writes with only the reads the loop itself performs.  A cache invalidated too late
		// would agree with the first of these and drift by the twentieth.
		{
			for (int i = 0; i < 20; ++i)
				agi_doc_line_set_text(cache_doc, i, "abcdefghij");

			// A fresh count, taken line by line with the kernel's own rule (comments excluded), and
			// compared against the cached total.
			int32_t fresh = 0;
			agi_line *all = agi_doc_line_list(cache_doc);
			const int32_t count = agi_doc_line_count(cache_doc);
			for (int32_t i = 0; i < count; ++i) {
				if (all && all[i].comment != 0)
					continue;
				const int32_t n = agi_doc_line_character_count(cache_doc, i);
				if (n > 0)
					fresh += n;
			}
			agi_doc_free_lines(all);
			// `agi_doc_line_character_count` is itself cached per call, not per document, so this
			// comparison is between two independent computations of the same quantity.
			check(agi_doc_character_count(cache_doc) == fresh,
			      "after twenty consecutive edits the cached total still equals a fresh count");
		}

		agi_doc_free(cache_doc);
	}

	// ---------------------------------------------------------------------
	// Script info: read, write, and remove.
	// ---------------------------------------------------------------------
	// The roadmap said the write API was missing.  It was not -- `agi_doc_info_set` has existed all
	// along -- so these checks begin by asserting that, which is the cheapest way to stop the next
	// person writing a function that is already there.
	//
	// Removal is new, and it is the part worth checking hardest: `Info` is a `std::vector<AssInfo>` rather
	// than a map, so "remove" means finding the entry, and an off-by-one in that walk would delete the
	// wrong line out of the user's script.
	{
		agi_doc *info_doc = agi_doc_new();
		agi_doc_info_set(info_doc, "Title", "probe title");
		agi_doc_info_set(info_doc, "PlayResX", "1280");

		const char *title = agi_doc_info_get(info_doc, "Title");
		check(title && std::string(title) == "probe title",
		      "a script-info value reads back what was written");

		// Overwriting, which is what an editor does on every keystroke.
		agi_doc_info_set(info_doc, "Title", "renamed by the probe");
		const char *renamed = agi_doc_info_get(info_doc, "Title");
		check(renamed && std::string(renamed) == "renamed by the probe",
		      "writing an existing key replaces its value");

		// The count must follow: an editor that added the key twice would look right and corrupt the file.
		const int32_t afterWrite = agi_doc_info_count(info_doc);
		agi_doc_info_set(info_doc, "Title", "renamed again");
		check(agi_doc_info_count(info_doc) == afterWrite,
		      "rewriting a key does not add a second entry");

		// Removal, and the entries around it surviving.
		agi_doc_info_set(info_doc, "Before", "kept");
		agi_doc_info_set(info_doc, "After", "kept too");
		const int32_t beforeRemove = agi_doc_info_count(info_doc);
		const agi_status removed = agi_doc_info_remove(info_doc, "Title");
		check(removed == AGI_OK, "removing a present key succeeds");
		check(agi_doc_info_count(info_doc) == beforeRemove - 1,
		      "and removes exactly one entry");
		check(agi_doc_info_get(info_doc, "Title") == nullptr || *agi_doc_info_get(info_doc, "Title") == '\0',
		      "and the key is gone");
		check(agi_doc_info_get(info_doc, "Before") != nullptr
		      && std::string(agi_doc_info_get(info_doc, "Before")) == "kept",
		      "and the entry before it is untouched");
		check(agi_doc_info_get(info_doc, "After") != nullptr
		      && std::string(agi_doc_info_get(info_doc, "After")) == "kept too",
		      "and the entry after it is untouched");

		// Removing something that is not there must succeed and change nothing: a caller asking for a key
		// to be absent has got what it wanted, and reporting an error would make every caller check first.
		const int32_t beforeNoop = agi_doc_info_count(info_doc);
		check(agi_doc_info_remove(info_doc, "NeverExisted") == AGI_OK,
		      "removing an absent key succeeds");
		check(agi_doc_info_count(info_doc) == beforeNoop,
		      "and changes nothing");

		// The change record must describe it, because the front end uses the record to decide whether the
		// whole list needs rebuilding -- and a script-info edit changes the resolution, which the rows
		// depend on.
		agi_doc_clear_changes(info_doc);
		agi_doc_info_set(info_doc, "PlayResY", "720");
		check(agi_doc_changes_all(info_doc) == 1,
		      "a script-info edit reports 'all', because a resolution change is not a row change");
		check(agi_doc_changes_mask(info_doc) != 0,
		      "and the mask records which kind of change it was");

		// A removal of an absent key must leave the record **empty**: the front end uses "was anything
		// recorded" to decide whether an edit deserves a history entry, and a no-op that records history is
		// worse than no history -- the user presses undo, nothing changes, and the step is spent.
		agi_doc_clear_changes(info_doc);
		agi_doc_info_remove(info_doc, "NeverExistedEither");
		check(agi_doc_change_count(info_doc) == 0,
		      "removing an absent key records no change at all");

		// And the contrast, so the check above cannot pass by the record never working: a real removal does
		// record something.
		agi_doc_clear_changes(info_doc);
		agi_doc_info_remove(info_doc, "Before");
		check(agi_doc_change_count(info_doc) > 0,
		      "removing a present key does record a change");

		agi_doc_free(info_doc);
	}

	// ---------------------------------------------------------------------
	// A clone taken **after** an edit cannot undo it.
	// ---------------------------------------------------------------------
	// The front end's snapshot path did exactly that, and the result was an undo which reported success,
	// decremented the history depth, and left the value untouched.  The mistake is easy to make and
	// invisible from the front end -- a snapshot is a snapshot, and both are `agi_doc *` -- so the
	// distinction is asserted here, where a document can be read directly.
	{
		agi_doc *original = agi_doc_new();
		agi_doc_info_set(original, "Probe", "before");

		// Taken before the edit: going back means going to this.
		agi_doc *takenBefore = agi_doc_clone(original);
		agi_doc_info_set(original, "Probe", "after");

		// Taken after: this is the state the document is already in.
		agi_doc *takenAfter = agi_doc_clone(original);

		// ---------------------------------------------------------------------
		// The values are copied out **immediately**, and that is the whole point of this block.
		// ---------------------------------------------------------------------
		// `agi_doc_info_get` returns a pointer into a **shared `thread_local` buffer** which the next call
		// overwrites.  Two pointers from two calls therefore compare equal to each other, whatever the
		// documents hold -- so the first version of this check held both pointers and compared them, and
		// reported that a clone taken before an edit contained the new value.  That finding was wrong, and
		// it sent me looking for a fault in `AssFile`'s copy semantics which does not exist.
		//
		// Copying into a `std::string` at the moment of the call gives a value that does not change
		// afterwards.  The rule is worth stating because the same mistake is available anywhere this
		// function is used: **the borrowed pointer is only valid until the next call**.
		const std::string beforeValue = agi_doc_info_get(takenBefore, "Probe") ? agi_doc_info_get(takenBefore, "Probe") : "";
		const std::string afterValue = agi_doc_info_get(takenAfter, "Probe") ? agi_doc_info_get(takenAfter, "Probe") : "";

		check(beforeValue == "before",
		      "a clone taken before an edit holds the old value");
		check(afterValue == "after",
		      "a clone taken after an edit holds the new value, so restoring it undoes nothing");
		check(beforeValue != afterValue,
		      "and the two are distinguishable, which is what makes the check meaningful");

		// The clone must also be independent.  `AssFile` holds an intrusive list, where a shallow copy
		// would be a plausible mistake -- and it would break every snapshot at once, silently.
		agi_doc_info_set(original, "Probe", "after that too");
		const char *stillBeforeRaw = agi_doc_info_get(takenBefore, "Probe");
		const std::string stillBefore = stillBeforeRaw ? stillBeforeRaw : "";
		check(stillBefore == "before",
		      "editing the original does not reach the clone taken before");

		agi_doc_free(original);
		agi_doc_free(takenBefore);
		agi_doc_free(takenAfter);
	}

	// ---------------------------------------------------------------------
	// Attachments.
	// ---------------------------------------------------------------------
	// The port had the attachment data in `AssFile` and no way to reach it from the application, so a
	// script carrying its own fonts could be opened, edited and saved without the user ever being able to
	// see what was in it.
	//
	// The check that matters most here is the **name**: `agi_doc_attachment_list` copies `GetFileName`'
	// into a local `std::string` and hands out a pointer into it.  That is fine while the string is alive
	// and a dangling pointer the moment it is not, so the names are read back after the call has returned
	// -- which is exactly the situation the fix has to survive.
	{
		agi_doc *attachment_doc = agi_doc_new();
		check(agi_doc_attachment_count(attachment_doc) == 0,
		      "a new document has no attachments");

		// A file to attach, written to the sandbox the checks run in.
		const char *fixture = "/data/local/tmp/attachment-fixture.txt";
		{
			FILE *f = fopen(fixture, "wb");
			if (f) {
				fputs("attached by the probe\n", f);
				fclose(f);
			}
		}

		const agi_status inserted = agi_doc_attachment_insert(attachment_doc, fixture);
		check(inserted == AGI_OK, "attaching an existing file succeeds");
		check(agi_doc_attachment_count(attachment_doc) == 1,
		      "and the count becomes one");

		// Read back into stable storage before making any other call, because the pointer is borrowed.
		{
			agi_attachment entry = {};
			const int32_t written = agi_doc_attachment_list(attachment_doc, &entry, 1);
			check(written == 1, "listing returns the attachment");
			const std::string name = entry.name ? entry.name : "";
			check(name == "attachment-fixture.txt",
			      "and the name survives the call that produced it");
			check(entry.entry_size > 0, "and it has a size");
		}

		// The entry data is what the file becomes in the script: bigger than the file, because it is
		// uuencoded.
		{
			const char *data = agi_doc_attachment_data(attachment_doc, 0);
			const std::string encoded = data ? data : "";
			check(!encoded.empty(), "the stored entry data is not empty");
			check(encoded.size() > 21,
			      "and it is larger than the 21 bytes of the file, being uuencoded");
		}

		// Extracting has to reproduce the original bytes, or the round trip through the script is lossy.
		{
			const char *extracted = "/data/local/tmp/attachment-extracted.txt";
			check(agi_doc_attachment_extract(attachment_doc, 0, extracted) == AGI_OK,
			      "extracting an attachment succeeds");
			FILE *f = fopen(extracted, "rb");
			std::string contents;
			if (f) {
				char buf[256];
				size_t got = fread(buf, 1, sizeof(buf), f);
				contents.assign(buf, got);
				fclose(f);
			}
			check(contents == "attached by the probe\n",
			      "and the bytes match what was attached");
		}

		// The record must describe it, since the front end uses the record to decide about the list.
		agi_doc_clear_changes(attachment_doc);
		check(agi_doc_attachment_remove(attachment_doc, 0) == AGI_OK,
		      "removing an attachment succeeds");
		check(agi_doc_attachment_count(attachment_doc) == 0,
		      "and the count returns to zero");
		check(agi_doc_change_count(attachment_doc) > 0,
		      "and the change is recorded");

		// Out of range is refused rather than undefined.
		check(agi_doc_attachment_remove(attachment_doc, 0) != AGI_OK,
		      "removing an index that is not there is refused");
		check(agi_doc_attachment_data(attachment_doc, 0) == nullptr,
		      "and reading beyond the end returns null rather than reading memory");

		// Attaching a file that does not exist must fail rather than embed nothing.
		check(agi_doc_attachment_insert(attachment_doc, "/data/local/tmp/definitely-not-here.ttf") != AGI_OK,
		      "attaching a missing file is refused");
		check(agi_doc_attachment_count(attachment_doc) == 0,
		      "and the refusal left the document alone");

		agi_doc_free(attachment_doc);
	}

	// ---------------------------------------------------------------------
	// And at scale, where it is supposed to save the work.
	// ---------------------------------------------------------------------
	// Ten thousand lines, one edit: the record must stay one entry.  A record that grew with the
	// document would defeat the purpose of the API it exists for.
	agi_doc *big = make_doc(10000);
	if (!big) {
		std::printf("      [FAIL] could not create the large document\n");
		return failures + 1;
	}
	check(agi_doc_line_count(big) == 10000, "ten thousand lines were created");
	agi_doc_clear_changes(big);
	agi_doc_line_set_text(big, 5000, "edited in the middle");
	check(change_count(big) == 1 && agi_doc_change_index(big, 0) == 5000,
	      "one edit in a ten-thousand-line script records exactly one line");
	check(agi_doc_changes_all(big) == 0, "and does not fall back to 'all'");

	agi_doc_clear_changes(big);
	for (int i = 0; i < 50; ++i) {
		agi_doc_line_set_text(big, i, "churn");
	}
	// Not cleared between the fifty, so this asserts the accumulating default at scale: fifty
	// changes recorded, none lost, and the record still far smaller than the document it describes.
	check(change_count(big) == 50, "fifty uncleared edits record all fifty changes");

	agi_doc_clear_changes(big);
	agi_doc_line_set_text(big, 7, "scoped");
	check(change_count(big) == 1 && agi_doc_change_index(big, 0) == 7,
	      "and clearing first scopes it to one line even at this size");
	agi_doc_free(big);

	std::printf("      change record: %d checks, %d failure%s\n", checks, failures,
	            failures == 1 ? "" : "s");
	return failures;
}

} // namespace agi_change_checks

/// The entry the CLI calls.  Declared at global scope because `core_cli.cpp` names it there, and
/// defined here so the whole section stays in one translation unit.
int run_change_checks() {
	return agi_change_checks::run_change_checks();
}
