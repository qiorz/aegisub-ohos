// Aegisub on OHOS -- the audio timing controller C API.
//
// Why this is a real port and not a reimplementation
// -------------------------------------------------
// The decision logic -- which line is active, how dragging a marker affects the
// syllables after it, how a karaoke line's boundaries relate, what the display should
// colour -- is upstream's `audio_timing_dialogue.cpp` and `audio_timing_karaoke.cpp`,
// compiled unmodified except for the dropped video marker providers.  What this file
// adds is a different *input model* and a C ABI.
//
// The input model has to change because upstream's is written for a mouse: three
// modifier keys, a hover-driven "sensitivity" in milliseconds, and a right button.  A
// touchscreen has no hover, so hit-testing cannot happen before the finger lands, and
// "hold alt while dragging" has no touch equivalent.  Rather than publish those
// parameters as opaque flags -- which would push a desktop interaction model onto
// ArkTS and make the UI wrong in a way that looks intentional -- the port exposes
// gestures: grab (hit-test and remember), then drag (move what was grabbed).
//
// Neither mode needs a special case for that.  Both controllers hand out their
// draggable markers through GetMarkers(), so one grab/drag implementation serves line
// timing and karaoke syllable timing alike; karaoke's markers are simply the
// boundaries between syllables.

#include "agi_internal.h"

#include "audio_controller.h"
#include "audio_marker.h"
#include "audio_rendering_style.h"
#include "audio_timing.h"
#include "ass_dialogue.h"
#include "ass_file.h"
#include "ass_karaoke.h"
#include "include/aegisub/context.h"
#include "selection_controller.h"

#include <libaegisub/ass/karaoke.h>
#include <libaegisub/exception.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace {

/// Collects style ranges from a controller into a flat array.
///
/// Upstream's AudioRenderingStyleRanges is an abstract sink precisely so that a caller
/// decides the storage; out-of-line storage is the C API's answer, because the caller
/// does not know how many ranges there will be.
class SpanSink final : public AudioRenderingStyleRanges {
	agi_timing_span *out_;
	int32_t capacity_;
	int32_t written_ = 0;
	/// Counts every range offered, including ones that did not fit, so the caller can
	/// tell "that is all of them" from "there were more".
	int32_t total_ = 0;

public:
	SpanSink(agi_timing_span *out, int32_t capacity) : out_(out), capacity_(capacity) { }

	void AddRange(int start, int end, AudioRenderingStyle style) override {
		++total_;
		if (written_ >= capacity_ || !out_)
			return;
		out_[written_].begin_ms = start;
		out_[written_].end_ms = end;
		out_[written_].style = static_cast<int32_t>(style);
		++written_;
	}

	int32_t written() const { return written_; }
	int32_t total() const { return total_; }
};

} // namespace

/// An open timing controller.
struct agi_timing {
	/// The document's companion context; borrowed, and owned by the document.
	agi::Context *context = nullptr;
	std::unique_ptr<AudioTimingController> controller;

	/// The markers a grab selected, held between grab and drag.
	///
	/// Upstream's contract is that the pointers returned by OnLeftClick stay valid
	/// until OnMarkerDrag is called with them, and the controllers keep their markers in
	/// member vectors to make that true.  Storing them here rather than re-hit-testing
	/// on drag matters: the finger moves, and re-testing at the new position would grab
	/// a different marker the moment the drag outran the tolerance.
	std::vector<AudioMarker *> grabbed;

	/// Scratch buffer for agi_timing_warning(), which must outlive the call.
	std::string warning;

	/// Keeps the karaoke model alive for a karaoke controller.
	std::unique_ptr<agi::ass::Karaoke> karaoke;
	agi::signal::Connection karaoke_file_changed;
};

namespace {

/// Build a controller over `doc`, registering it with the context's audio controller.
///
/// The audio controller owns the timing controller (upstream's arrangement, and the
/// reason PlayPrimaryRange can find it), so the returned handle borrows rather than
/// owns.  That is why agi_timing_destroy must not delete the controller.
agi_timing *make_timing(agi_doc *doc, std::unique_ptr<AudioTimingController> controller) {
	if (!controller) {
		fail(AGI_ERR_INTERNAL, "the timing controller could not be created");
		return nullptr;
	}

	auto *handle = new agi_timing();
	handle->context = agi_doc_context(doc);
	handle->context->audioController->SetTimingController(std::move(controller));
	handle->controller = nullptr;   // owned by the audio controller now
	return handle;
}

/// The live controller, which the audio controller owns.
AudioTimingController *controller_of(agi_timing *timing) {
	if (!timing || !timing->context)
		return nullptr;
	return timing->context->audioController->GetTimingController();
}

const AudioTimingController *controller_of(const agi_timing *timing) {
	return controller_of(const_cast<agi_timing *>(timing));
}

} // namespace

extern "C" agi_timing *agi_timing_create(agi_doc *doc) {
	ensure_options();
	clear_error();

	if (!doc) {
		fail(AGI_ERR_INVALID_ARG, "agi_timing_create: no document");
		return nullptr;
	}

	try {
		agi::Context *context = agi_doc_context(doc);
		return make_timing(doc, CreateDialogueTimingController(context));
	}
	catch (agi::Exception const &e) {
		fail(AGI_ERR_INTERNAL, e.GetMessage());
		return nullptr;
	}
	catch (std::exception const &e) {
		fail(AGI_ERR_INTERNAL, e.what());
		return nullptr;
	}
}

extern "C" agi_timing *agi_timing_create_karaoke(agi_doc *doc) {
	ensure_options();
	clear_error();

	if (!doc) {
		fail(AGI_ERR_INVALID_ARG, "agi_timing_create_karaoke: no document");
		return nullptr;
	}

	try {
		agi::Context *context = agi_doc_context(doc);

		AssDialogue *active = context->selectionController->GetActiveLine();
		if (!active) {
			fail(AGI_ERR_INVALID_ARG,
			     "agi_timing_create_karaoke: no active line (select one first)");
			return nullptr;
		}

		// The karaoke controller times the syllables of the active line, and the model
		// has to come from somewhere: upstream builds it in the karaoke display
		// (src/audio_karaoke.cpp), which is a wx dialog the port does not have.  So it
		// is built here from the line's own text.
		auto model = std::make_unique<agi::ass::Karaoke>();
		SetKaraokeLine(*model, active);

		// The controller takes a Connection& that it stores and blocks while committing
		// its own edits, to avoid reacting to its own change announcements.  It has to
		// outlive the controller, which is why it lives in the handle.
		auto *handle = new agi_timing();
		handle->context = context;
		handle->karaoke = std::move(model);

		auto controller = CreateKaraokeTimingController(context, handle->karaoke.get(),
		                                                handle->karaoke_file_changed);
		if (!controller) {
			delete handle;
			fail(AGI_ERR_INTERNAL, "the karaoke timing controller could not be created");
			return nullptr;
		}

		handle->context->audioController->SetTimingController(std::move(controller));
		return handle;
	}
	catch (agi::Exception const &e) {
		fail(AGI_ERR_INTERNAL, e.GetMessage());
		return nullptr;
	}
	catch (std::exception const &e) {
		fail(AGI_ERR_INTERNAL, e.what());
		return nullptr;
	}
}

extern "C" void agi_timing_destroy(agi_timing *timing) {
	if (!timing)
		return;
	// The controller itself belongs to the audio controller; replacing it with null
	// destroys it.  Doing that here rather than only on context teardown keeps the
	// lifetime of what agi_timing_create() handed out honest.
	if (timing->context && timing->context->audioController)
		timing->context->audioController->SetTimingController(nullptr);
	delete timing;
}

extern "C" agi_status agi_timing_set_audio(agi_timing *timing, agi_audio *audio) {
	ensure_options();
	clear_error();

	if (!timing || !timing->context) {
		fail(AGI_ERR_INVALID_ARG, "agi_timing_set_audio: no controller");
		return AGI_ERR_INVALID_ARG;
	}

	// The provider outlives this call: agi_audio holds it in a shared_ptr and the
	// player takes a share, which is what makes closing the audio handle safe while
	// playback is still draining (see agi_audio_c_api.cpp).
	timing->context->audioController->SetProvider(audio ? agi_audio_provider(audio) : nullptr);
	return AGI_OK;
}

// ---------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------
//
// Each query is written out rather than factored through a pointer-to-member helper:
// the three differ only in which accessor they call, and a helper taking
// `TimeRange (AudioTimingController::*)() const` needs the caller to spell out a
// pointer-to-member type that is longer than the body it replaces.

extern "C" agi_status agi_timing_ideal_range(const agi_timing *timing, agi_time_range *out) {
	clear_error();
	if (!timing || !out) {
		fail(AGI_ERR_INVALID_ARG, "null argument");
		return AGI_ERR_INVALID_ARG;
	}
	const AudioTimingController *controller = controller_of(timing);
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "no timing controller");
		return AGI_ERR_INVALID_ARG;
	}
	const TimeRange range = controller->GetIdealVisibleTimeRange();
	out->begin_ms = range.begin();
	out->end_ms = range.end();
	return AGI_OK;
}

extern "C" agi_status agi_timing_primary_range(const agi_timing *timing, agi_time_range *out) {
	clear_error();
	if (!timing || !out) {
		fail(AGI_ERR_INVALID_ARG, "null argument");
		return AGI_ERR_INVALID_ARG;
	}
	const AudioTimingController *controller = controller_of(timing);
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "no timing controller");
		return AGI_ERR_INVALID_ARG;
	}
	const TimeRange range = controller->GetPrimaryPlaybackRange();
	out->begin_ms = range.begin();
	out->end_ms = range.end();
	return AGI_OK;
}

extern "C" agi_status agi_timing_active_range(const agi_timing *timing, agi_time_range *out) {
	clear_error();
	if (!timing || !out) {
		fail(AGI_ERR_INVALID_ARG, "null argument");
		return AGI_ERR_INVALID_ARG;
	}
	const AudioTimingController *controller = controller_of(timing);
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "no timing controller");
		return AGI_ERR_INVALID_ARG;
	}
	const TimeRange range = controller->GetActiveLineRange();
	out->begin_ms = range.begin();
	out->end_ms = range.end();
	return AGI_OK;
}

extern "C" const char *agi_timing_warning(const agi_timing *timing) {
	const AudioTimingController *controller = controller_of(timing);
	if (!controller)
		return "";

	// The controller returns a wxString; the port's wxString is UTF-8 backed, so
	// utf8_str() is the bytes directly.  Copying into the handle means the pointer
	// stays valid until the next call, which is what the header promises.
	auto *mutable_timing = const_cast<agi_timing *>(timing);
	mutable_timing->warning = controller->GetWarningMessage().utf8_str();
	return mutable_timing->warning.c_str();
}

extern "C" int32_t agi_timing_style_spans(const agi_timing *timing, int64_t begin_ms, int64_t end_ms,
                                          agi_timing_span *out, int32_t capacity) {
	const AudioTimingController *controller = controller_of(timing);
	if (!controller || !out || capacity <= 0)
		return 0;

	SpanSink sink(out, capacity);
	controller->GetRenderingStyles(sink);
	return sink.written();
}

// ---------------------------------------------------------------------------
// Navigation and edits
// ---------------------------------------------------------------------------

extern "C" agi_status agi_timing_commit(agi_timing *timing) {
	clear_error();
	AudioTimingController *controller = controller_of(timing);
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "no timing controller");
		return AGI_ERR_INVALID_ARG;
	}
	controller->Commit();
	return AGI_OK;
}

extern "C" agi_status agi_timing_revert(agi_timing *timing) {
	clear_error();
	AudioTimingController *controller = controller_of(timing);
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "no timing controller");
		return AGI_ERR_INVALID_ARG;
	}
	controller->Revert();
	return AGI_OK;
}

extern "C" agi_status agi_timing_select_line(agi_timing *timing, int32_t line_index) {
	ensure_options();
	clear_error();

	if (!timing || !timing->context) {
		fail(AGI_ERR_INVALID_ARG, "agi_timing_select_line: no controller");
		return AGI_ERR_INVALID_ARG;
	}

	AssFile *file = timing->context->ass.get();
	if (!file)
		return fail(AGI_ERR_INVALID_ARG, "no document");

	// Walking the intrusive list rather than indexing it: AssFile::Events is a Boost
	// intrusive list with no random access, and its size is deliberately O(n) to
	// compute, so an index loop is the honest way to reach the nth event.
	int32_t index = 0;
	for (auto &line : file->Events) {
		if (index == line_index) {
			timing->context->selectionController->SetSelectionAndActive({&line}, &line);
			return AGI_OK;
		}
		++index;
	}

	fail(AGI_ERR_INVALID_ARG, "agi_timing_select_line: no such line");
	return AGI_ERR_INVALID_ARG;
}

extern "C" int32_t agi_timing_active_line(const agi_timing *timing) {
	if (!timing || !timing->context || !timing->context->ass)
		return -1;

	AssDialogue *active = timing->context->selectionController->GetActiveLine();
	if (!active)
		return -1;

	// The index is the line's position in the event list, computed here rather than read
	// from `AssDialogue::Row`.
	//
	// Row looks like an index and is not one: it is assigned during parsing, is not
	// renumbered when lines are added, removed or reordered, and the first device run of
	// the timing checks reported the active line as -2 because of it.  Walking the list
	// is O(n), which is also what agi_timing_select_line does -- and it is the only
	// definition of "line index" consistent with the rest of the C API.
	int32_t index = 0;
	for (auto const &line : timing->context->ass->Events) {
		if (&line == active)
			return index;
		++index;
	}

	// The active line is no longer in the file.  -1 is the honest answer: the selection
	// controller only learns about deletion through a commit listener, which this API
	// does not install.
	return -1;
}

extern "C" agi_status agi_timing_next(agi_timing *timing, int32_t mode) {
	clear_error();
	AudioTimingController *controller = controller_of(timing);
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "no timing controller");
		return AGI_ERR_INVALID_ARG;
	}

	// mode 0 is TIMING_UNIT, 1 is LINE, 2 is LINE_RESET_DEFAULT in upstream.  The port
	// maps 0 and 1 onto LINE and treats anything else as LINE too: creating a new line
	// from the timing UI needs the command system, which is not ported (see
	// native/port/command/command.h), so "advance past the end" has nowhere to go and
	// the controller's own guard stops it.
	const auto upstream_mode = mode == 0 ? AudioTimingController::TIMING_UNIT
	                                    : AudioTimingController::LINE;
	controller->Next(upstream_mode);
	return AGI_OK;
}

extern "C" agi_status agi_timing_prev(agi_timing *timing) {
	clear_error();
	AudioTimingController *controller = controller_of(timing);
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "no timing controller");
		return AGI_ERR_INVALID_ARG;
	}
	controller->Prev();
	return AGI_OK;
}

// ---------------------------------------------------------------------------
// Touch interaction
// ---------------------------------------------------------------------------

namespace {

// The tap-versus-drag distinction used to live here as a time tolerance, and it was the
// wrong shape: it compared a marker's *current* position against the drag target while
// the revert that preceded it went back to the last *commit*.  The comparison is gone
// entirely -- a grab now reverts first (see agi_timing_grab) so that every gesture starts
// from one baseline, and a drag always applies its own target.

} // namespace

extern "C" agi_status agi_timing_grab(agi_timing *timing, int64_t ms, int64_t tolerance_ms,
                                       int32_t prefer_end, agi_timing_handle *out) {
	clear_error();

	if (!out) {
		fail(AGI_ERR_INVALID_ARG, "agi_timing_grab: no output");
		return AGI_ERR_INVALID_ARG;
	}
	out->kind = AGI_HANDLE_NONE;
	out->line_index = -1;
	out->position_ms = 0;

	AudioTimingController *controller = controller_of(timing);
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "no timing controller");
		return AGI_ERR_INVALID_ARG;
	}

	if (tolerance_ms < 1)
		tolerance_ms = 1;

	// Start from the same state every time, so this gesture's arithmetic is about *this*
	// gesture and nothing else.
	//
	// This is the fix for a defect that took a while to see.  Upstream's OnLeftClick
	// moves the start marker to the clicked position (see below), so a gesture leaves the
	// line moved.  The next grab then reported the marker at *that* position, while
	// drag_to reverted to the last *commit* -- and compared the two to decide whether the
	// finger had moved.  Two different baselines in one comparison, so the second drag in
	// a session always looked like a tap and kept the grab's movement instead of applying
	// its own target:
	//
	//     drag 1  grab@9005 (marker 9000) -> drag to 9500        -> 9500   correct
	//     drag 2  grab@9500 (marker 9500) -> drag to 6000        -> 9500   wrong
	//                                       (reverted to the 9000 commit, then compared
	//                                        9500 against 6000, saw "moved", reverted
	//                                        again -- and the drag's own target was lost)
	//
	// Reverting here makes both ends of the comparison come from the committed state, so
	// a grab that lands on a marker reports the marker's *committed* position.
	//
	// The cost is that a grab discards uncommitted edits.  That is the right behaviour for
	// a timing gesture -- you are about to redefine the line's times, not amend a pending
	// change -- and it is why the caller is expected to commit between gestures.
	controller->Revert();

	// Read the active line's range *before* calling OnLeftClick, because OnLeftClick
	// moves the start marker to the touched position.  Sampling afterwards made this
	// check always true -- the marker had just been moved to where the finger was -- and
	// the first version of this repair reported every mid-line touch as a start-marker
	// grab because of it.
	const TimeRange before = controller->GetActiveLineRange();
	const bool was_near_start =
		std::abs(static_cast<int64_t>(before.begin()) - ms) <= tolerance_ms;
	const bool was_near_end =
		std::abs(static_cast<int64_t>(before.end()) - ms) <= tolerance_ms;

	// Let the controller do the hit test.
	//
	// An earlier version re-implemented it here (scan GetMarkers for the nearest marker
	// and stash it), which segfaulted on the first drag: OnLeftClick does not merely find
	// a marker, it also initialises the marker's internal state -- which line it belongs
	// to, which end it is -- that OnMarkerDrag then relies on.  Handing OnMarkerDrag a
	// marker that never went through OnLeftClick leaves that state unset.
	//
	// So the port keeps upstream's call and changes only what it means:
	//
	//   ctrl_down = 0     A finger cannot express ctrl, so the "select the whole run of
	//                     markers" behaviour is unreachable.  A long press would be the
	//                     natural gesture for it; that is a UI decision rather than a
	//                     protocol one, so it is left for later rather than guessed at.
	//   alt_down  = 0     Likewise for alt.  Upstream's alt-drag means "move the whole
	//                     line", which on touch is better expressed as dragging the
	//                     line's body -- again a UI decision.
	//   sensitivity       The caller's tolerance, converted from pixels.
	//   snap_range        Snapping happens on drag, not on grab, so 0 here.
	(void)prefer_end;

	timing->grabbed = controller->OnLeftClick(static_cast<int>(ms),
	                                          /*ctrl_down=*/false,
	                                          /*alt_down=*/false,
	                                          static_cast<int>(tolerance_ms),
	                                          /*snap_range=*/0);

	if (!was_near_start && !was_near_end) {
		// The touch was not on a handle the user can see.  Report NONE even though
		// OnLeftClick moved the start marker here, so the UI can treat the gesture as
		// "seek" and a following drag (which the caller starts explicitly) as "retime the
		// line from this point".  Without the distinction, a stray tap would silently
		// retime a line -- which is exactly what a finger cannot avoid doing.
		out->kind = AGI_HANDLE_NONE;
		out->position_ms = ms;
		out->line_index = agi_timing_active_line(timing);
		return AGI_OK;
	}

	out->kind = was_near_start ? AGI_HANDLE_ACTIVE_START : AGI_HANDLE_ACTIVE_END;
	// The marker's position at the moment it was grabbed, not the touch position.  The UI
	// draws handles at marker positions, so reporting the marker is what lets it match the
	// grabbed handle to something on screen; the touch position is already known to the
	// caller, which is where the gesture came from.
	out->position_ms = was_near_start ? before.begin() : before.end();
	out->line_index = agi_timing_active_line(timing);
	return AGI_OK;
}

extern "C" agi_status agi_timing_drag_to(agi_timing *timing, const agi_timing_handle *handle,
                                          int64_t ms, int64_t snap_ms) {
	clear_error();

	if (!timing || !handle) {
		fail(AGI_ERR_INVALID_ARG, "agi_timing_drag_to: null argument");
		return AGI_ERR_INVALID_ARG;
	}

	AudioTimingController *controller = controller_of(timing);
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "no timing controller");
		return AGI_ERR_INVALID_ARG;
	}

	// No handle means the touch did not land on something the user can see, so a drag has
	// nothing to move.  Refusing is better than silently doing nothing: it means the UI
	// treated an ungrabbed touch as a drag, which is a bug worth surfacing.
	//
	// Checked on the kind rather than on `grabbed` being empty, because upstream's
	// OnLeftClick returns the line's right marker even when the touch was nowhere near a
	// handle -- it returns something to drag *if* a drag follows, and this layer is what
	// decides whether one did.
	if (handle->kind == AGI_HANDLE_NONE) {
		timing->grabbed.clear();
		fail(AGI_ERR_BAD_HANDLE, "agi_timing_drag_to: the touch grabbed no marker");
		return AGI_ERR_BAD_HANDLE;
	}

	if (timing->grabbed.empty()) {
		// A grab preceded this drag but produced no markers, which cannot happen through
		// the public API.  Kept as a guard so a future change to grab() cannot turn this
		// into a null OnMarkerDrag call.
		fail(AGI_ERR_BAD_HANDLE, "agi_timing_drag_to: nothing was grabbed");
		return AGI_ERR_BAD_HANDLE;
	}

	// A drag applies its target directly.
	//
	// There is deliberately no revert here any more.  The grab already returned the
	// controller to the committed state, so the only thing between that state and the
	// drag's target is the movement OnLeftClick made -- and OnMarkerDrag overwrites the
	// marker's position outright, so that movement simply does not survive.
	//
	// Reverting here as well was the bug: it undid the grab's movement, then the drag
	// recomputed from a baseline that no longer matched the handle the caller was holding.
	controller->OnMarkerDrag(timing->grabbed, static_cast<int>(ms), static_cast<int>(snap_ms));
	timing->grabbed.clear();
	return AGI_OK;
}

// --- nudges -----------------------------------------------------------------
// Upstream's controllers derive the nudge size from the display's own scale, so these take
// no amount.  The header used to declare an `int64_t ms` argument for three of them; those
// declarations were never implemented, and could not have been honoured -- which only became
// visible when the NAPI layer tried to link against them.

extern "C" agi_status agi_timing_add_lead_in(agi_timing *timing) {
	ensure_options();
	clear_error();

	AudioTimingController *controller = controller_of(timing);
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "agi_timing_add_lead_in: no timing controller");
		return AGI_ERR_INVALID_ARG;
	}
	controller->AddLeadIn();
	return AGI_OK;
}

extern "C" agi_status agi_timing_add_lead_out(agi_timing *timing) {
	ensure_options();
	clear_error();

	AudioTimingController *controller = controller_of(timing);
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "agi_timing_add_lead_out: no timing controller");
		return AGI_ERR_INVALID_ARG;
	}
	controller->AddLeadOut();
	return AGI_OK;
}

extern "C" agi_status agi_timing_modify_length(agi_timing *timing, int32_t shift_following) {
	ensure_options();
	clear_error();

	AudioTimingController *controller = controller_of(timing);
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "agi_timing_modify_length: no timing controller");
		return AGI_ERR_INVALID_ARG;
	}
	controller->ModifyLength(0, shift_following != 0);
	return AGI_OK;
}

extern "C" agi_status agi_timing_modify_start(agi_timing *timing) {
	ensure_options();
	clear_error();

	AudioTimingController *controller = controller_of(timing);
	if (!controller) {
		fail(AGI_ERR_INVALID_ARG, "agi_timing_modify_start: no timing controller");
		return AGI_ERR_INVALID_ARG;
	}
	controller->ModifyStart(0);
	return AGI_OK;
}
extern "C" agi_status agi_timing_play_primary(agi_timing *timing) {
	ensure_options();
	clear_error();

	if (!timing || !timing->context) {
		fail(AGI_ERR_INVALID_ARG, "agi_timing_play_primary: no controller");
		return AGI_ERR_INVALID_ARG;
	}
	timing->context->audioController->PlayPrimaryRange();
	return AGI_OK;
}
