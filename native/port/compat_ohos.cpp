// Aegisub on OHOS -- the wx-compatibility helpers that need a translation unit.
//
// Only the definitions that upstream puts in src/compat.cpp and that the ported
// non-GUI code actually calls.  The wxString overloads are not here: the OHOS
// wxString shim in native/compat/incl/wx/string.h is self-contained, and the ported
// sources use agi::wxformat rather than the wx conversion helpers.

#include "compat.h"

wxColour to_wx(agi::Color color) {
	// 255 - a, per the inverted alpha convention documented in compat.h.
	return wxColour(color.r, color.g, color.b, static_cast<unsigned char>(255 - color.a));
}

wxPen to_wx(agi::Color color, int width, wxPenStyle style) {
	return wxPen(to_wx(color), width, style);
}

agi::Color from_wx(wxColour colour) {
	return agi::Color(colour.Red(), colour.Green(), colour.Blue(),
	                  static_cast<unsigned char>(255 - colour.Alpha()));
}
