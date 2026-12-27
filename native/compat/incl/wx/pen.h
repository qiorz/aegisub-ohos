// Aegisub on OHOS -- minimal wxPen.
//
// Why this exists
// ---------------
// Not for drawing.  On OHOS the audio display and the marker layers are drawn by
// ArkUI, so the port never needs a wxGraphicsContext or a wxDC.  What upstream code
// *does* need is for a wxPen to be a usable value: `Pen` (the option-bound wrapper)
// holds one, and `AudioMarker::GetStyle()` returns one so a renderer can ask for a
// colour and a width.
//
// The entire surface used by the ported code is:
//   * construct from (colour, width, style) or default-construct
//   * SetColour / SetWidth, used by Pen's option-change handlers
//   * GetColour / GetWidth / GetStyle, used when rendering
//
// Anything beyond that -- dash patterns as actual arrays, joins, caps -- would be
// meaningless without a canvas to apply them to, so it is deliberately absent rather
// than stubbed out with behaviour that cannot be tested.
#pragma once

#include "wx/colour.h"

/// Dash styles.  Only the distinction between solid and "has a pattern" matters here,
/// because the ArkUI side maps these onto its own stroke description; the exact
/// on/off ratio is decided there.
enum wxPenStyle {
	wxPENSTYLE_INVALID = -1,
	wxPENSTYLE_SOLID = 100,
	wxPENSTYLE_DOT,
	wxPENSTYLE_LONG_DASH,
	wxPENSTYLE_SHORT_DASH,
	wxPENSTYLE_DOT_DASH,
	wxPENSTYLE_USER_DASH,
	wxPENSTYLE_TRANSPARENT,
	wxPENSTYLE_STIPPLE_MASK_OPAQUE,
	wxPENSTYLE_STIPPLE_MASK,
	wxPENSTYLE_STIPPLE,
	wxPENSTYLE_BDIAGONAL_HATCH,
	wxPENSTYLE_CROSSDIAG_HATCH,
	wxPENSTYLE_FDIAGONAL_HATCH,
	wxPENSTYLE_CROSS_HATCH,
	wxPENSTYLE_HORIZONTAL_HATCH,
	wxPENSTYLE_VERTICAL_HATCH,
	wxPENSTYLE_FIRST_HATCH = wxPENSTYLE_BDIAGONAL_HATCH,
	wxPENSTYLE_LAST_HATCH = wxPENSTYLE_VERTICAL_HATCH
};

class wxPen {
	wxColour colour_;
	int width_ = 1;
	wxPenStyle style_ = wxPENSTYLE_SOLID;

public:
	wxPen() = default;

	wxPen(wxColour const &colour, int width = 1, wxPenStyle style = wxPENSTYLE_SOLID)
	: colour_(colour), width_(width), style_(style) { }

	/// Convenience used by upstream as `wxPen(colours.Light())`.
	explicit wxPen(wxColour const &colour) : colour_(colour) { }

	void SetColour(wxColour const &colour) { colour_ = colour; }
	void SetColour(unsigned long rgb) { colour_ = wxColour(rgb); }
	void SetWidth(int width) { width_ = width; }
	void SetStyle(wxPenStyle style) { style_ = style; }

	wxColour const &GetColour() const { return colour_; }
	int GetWidth() const { return width_; }
	wxPenStyle GetStyle() const { return style_; }

	/// A pen with no width draws nothing, which is how upstream expresses "this
	/// marker has no extent" (see AudioMarker::GetWidth returning 0).
	bool IsTransparent() const {
		return width_ <= 0 || style_ == wxPENSTYLE_TRANSPARENT || colour_.IsTransparent();
	}
};
