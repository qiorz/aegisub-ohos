// Aegisub on OHOS -- audio marker interfaces (fork of src/audio_marker.h).
//
// What was removed and why
// ------------------------
// Upstream also declares two concrete providers:
//
//   AudioMarkerProviderKeyframes   -- needs Project (keyframes + timecodes)
//   VideoPositionMarkerProvider    -- needs VideoController and agi::vfr
//
// Both belong to the video half of the port.  Neither is reachable from the audio
// timing controllers, which only use the three base interfaces below, so they are
// deferred to the video milestone (P2-D) rather than dragging the desktop object
// graph in here.
//
// SecondsMarkerProvider is kept: it draws the one-second gridlines over the
// waveform, which is pure audio and already useful.
//
// The remaining differences are mechanical: the upstream copy forward-declares
// wxPen and wxString, and this one includes the compatibility shims because the
// port's wxString must be a complete type wherever it is used by value.

#pragma once

#include "time_range.h"

#include <libaegisub/signal.h>
// agi::OptionValue.  This is the src-level "options.h", not
// <libaegisub/options.h>: the latter declares the option *store*, while the former
// adds the OPT_GET/OPT_SUB macros and the typed accessors the providers use.
#include "options.h"

#include <memory>
#include <vector>
#include <wx/pen.h>
#include <wx/string.h>

class Pen;

/// @class AudioMarker
/// @brief A marker in the audio display which can be dragged
///
/// The destructor is protected: markers are owned by their provider and borrowed by
/// anything that wants to draw or hit-test them, so the borrowed pointers must never
/// be able to delete one.
class AudioMarker {
protected:
	~AudioMarker() = default;
public:
	/// Which "feet" a marker has, i.e. small ticks at the bottom of the display
	enum FeetStyle {
		Feet_None = 0,
		Feet_Left,
		Feet_Right,
		Feet_Both ///< Conveniently Feet_Left|Feet_Right
	};

	virtual int GetPosition() const = 0;
	virtual int GetWidth() const { return 0; }
	virtual wxPen GetStyle() const = 0;
	virtual FeetStyle GetFeet() const = 0;
};

typedef std::vector<const AudioMarker*> AudioMarkerVector;

/// @class AudioMarkerProvider
/// @brief Abstract interface for audio marker providers
class AudioMarkerProvider {
protected:
	/// One or more of the markers provided by this object have moved
	agi::signal::Signal<> AnnounceMarkerMoved;

	~AudioMarkerProvider() = default;

public:
	/// @brief Get markers in a time range to render in the audio display
	virtual void GetMarkers(const TimeRange &range, AudioMarkerVector &out) const = 0;

	/// @brief Get markers in a time range to snap timed lines to
	///
	/// Defaults to the visible markers: everything you can see is something you
	/// might reasonably want to snap to.
	virtual void GetSnapMarkers(const TimeRange &range, AudioMarkerVector &out) const {
		GetMarkers(range, out);
	}

	DEFINE_SIGNAL_ADDERS(AnnounceMarkerMoved, AddMarkerMovedListener)
};

/// @class AudioLabelProvider
/// @brief Abstract interface for audio label providers
class AudioLabelProvider {
protected:
	/// One or more of the labels provided by this object have changed
	agi::signal::Signal<> AnnounceLabelChanged;

	~AudioLabelProvider() = default;

public:
	/// A label for a range of time on the audio display
	struct AudioLabel {
		/// Text of the label
		wxString text;
		/// Range which this label applies to
		TimeRange range;
	};

	/// @brief Get labels in a time range
	virtual void GetLabels(TimeRange const &range, std::vector<AudioLabel> &out) const = 0;

	DEFINE_SIGNAL_ADDERS(AnnounceLabelChanged, AddLabelChangedListener)
};

/// Marker provider for lines every second
class SecondsMarkerProvider final : public AudioMarkerProvider {
	struct Marker final : public AudioMarker {
		Pen *style;
		int position = 0;

		Marker(Pen *style) : style(style) { }
		int GetPosition() const override { return position; }
		FeetStyle GetFeet() const override { return Feet_None; }
		wxPen GetStyle() const override;
		operator int() const { return position; }
	};

	/// Pen used by all seconds markers, here for performance
	std::unique_ptr<Pen> pen;

	/// Markers returned from last call to GetMarkers
	///
	/// Mutable because GetMarkers is const but has to hand out pointers to markers
	/// that live somewhere; reusing one vector avoids allocating per frame.
	mutable std::vector<Marker> markers;

	/// Cached reference to the option to enable/disable seconds markers
	const agi::OptionValue *enabled;

	/// Enabled option change connection
	agi::signal::Connection enabled_opt_changed;

	void EnabledOptChanged();

public:
	SecondsMarkerProvider();
	void GetMarkers(TimeRange const &range, AudioMarkerVector &out) const override;
};
