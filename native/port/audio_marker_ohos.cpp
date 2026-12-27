// Aegisub on OHOS -- seconds marker provider (fork of src/audio_marker.cpp).
//
// What was removed and why
// ------------------------
// Upstream's audio_marker.cpp holds four marker providers.  Only one is ported here:
//
//   SecondsMarkerProvider          -- pure audio, the one-second gridlines.  Ported.
//   AudioMarkerKeyframe            -- needs Project (keyframes + timecodes).
//   VideoPositionMarkerProvider    -- needs VideoController and agi::vfr.
//   VideoPositionRange/Marker/SnapPoint -- helpers of the above.
//
// The three video ones belong to the video milestone (P2-D) and are declared out of
// native/port/audio_marker.h, so their definitions would not compile here anyway.
// Porting the file whole would have meant dragging Project and VideoController in for
// no benefit; porting the audio half is what actually unblocks the timing controllers.
//
// The iteration logic below is upstream's, including the deliberately odd-looking
// marker reuse: `markers` is a member that is resized once per range and then
// overwritten in place, because GetMarkers is called on every repaint and allocating a
// marker per gridline per frame would be the single hottest allocation in the display.

#include "audio_marker.h"

#include "options.h"
#include "pen.h"

#include <algorithm>

SecondsMarkerProvider::SecondsMarkerProvider()
: pen(std::make_unique<Pen>("Colour/Audio Display/Seconds Line", 1, wxPENSTYLE_DOT))
, enabled(OPT_GET("Audio/Display/Draw/Seconds"))
, enabled_opt_changed(OPT_SUB("Audio/Display/Draw/Seconds",
                              &SecondsMarkerProvider::EnabledOptChanged, this))
{
}

void SecondsMarkerProvider::EnabledOptChanged() {
	// The display redraws from this signal, so toggling the option shows up at once
	// rather than only on the next unrelated change.
	AnnounceMarkerMoved();
}

void SecondsMarkerProvider::GetMarkers(TimeRange const &range, AudioMarkerVector &out) const {
	if (!enabled->GetBool()) return;

	// One marker per whole second inside the range, rounded up so a range that starts
	// mid-second still gets the boundary it spans.
	const size_t needed = static_cast<size_t>((range.length() + 999) / 1000);
	if (needed > markers.size())
		markers.resize(needed, Marker(pen.get()));

	// Start at the first whole second at or after range.begin().  The +999 before the
	// division is what makes this round up rather than truncate.
	size_t i = 0;
	for (int time = ((range.begin() + 999) / 1000) * 1000; time < range.end(); time += 1000) {
		markers[i].position = time;
		out.push_back(&markers[i++]);
	}
}

wxPen SecondsMarkerProvider::Marker::GetStyle() const {
	// Out of line because Pen is incomplete in the header -- it is only forward
	// declared there to keep options.h and the pen implementation out of every
	// translation unit that includes audio_marker.h.
	return *style;
}
