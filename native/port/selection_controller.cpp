// Aegisub on OHOS -- selection controller (fork of src/selection_controller.cpp).
//
// The only change is a dropped include.  Upstream includes "subs_controller.h" for
// `context->ass`, but that arrives with "ass_file.h" anyway, and subs_controller.h
// is the desktop document manager (recent files, save prompts, wx event plumbing)
// which the port does not have.  Nothing here calls anything from it -- checked by
// reading every use of `context` -- so removing it is a pure dependency cut rather
// than a behaviour change.

#include "selection_controller.h"

#include "ass_dialogue.h"
#include "ass_file.h"
#include "include/aegisub/context.h"

#include <algorithm>

SelectionController::SelectionController(agi::Context *c) : context(c) { }

void SelectionController::SetSelectedSet(Selection new_selection) {
	selection = std::move(new_selection);
	AnnounceSelectedSetChanged();
}

void SelectionController::SetActiveLine(AssDialogue *new_line) {
	if (new_line != active_line) {
		active_line = new_line;
		// Remember the row so the UI can restore the view after a reload.  Guarded
		// because the active line may legitimately become none.
		if (active_line)
			context->ass->Properties.active_row = active_line->Row;
		AnnounceActiveLineChanged(new_line);
	}
}

void SelectionController::SetSelectionAndActive(Selection new_selection, AssDialogue *new_line) {
	bool active_line_changed = new_line != active_line;
	selection = std::move(new_selection);
	active_line = new_line;
	if (active_line)
		context->ass->Properties.active_row = active_line->Row;

	// Selection is announced before the active line, and only when it actually
	// changed, per the contract in the header.
	AnnounceSelectedSetChanged();
	if (active_line_changed)
		AnnounceActiveLineChanged(new_line);
}

std::vector<AssDialogue *> SelectionController::GetSortedSelection() const {
	std::vector<AssDialogue *> ret(selection.begin(), selection.end());
	sort(begin(ret), end(ret), [](AssDialogue *a, AssDialogue *b) { return a->Row < b->Row; });
	return ret;
}

void SelectionController::PrevLine() {
	if (!active_line) return;
	auto it = context->ass->iterator_to(*active_line);
	if (it != context->ass->Events.begin()) {
		--it;
		SetSelectionAndActive({&*it}, &*it);
	}
}

void SelectionController::NextLine() {
	if (!active_line) return;
	auto it = context->ass->iterator_to(*active_line);
	if (++it != context->ass->Events.end())
		SetSelectionAndActive({&*it}, &*it);
}
