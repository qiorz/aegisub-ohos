// Aegisub on OHOS -- minimal replacement for src/utils.h.
//
// Upstream `src/utils.h` declares Aegisub's wxWidgets-to-std helpers
// (`to_wx` / `from_wx`).  Only two of the portable core files include it, and
// neither of them uses any of those helpers -- they pull `utils.h` in for
// historical reasons.  Rather than dragging wxWidgets bitmaps into the OHOS
// core, this header provides the handful of declarations that the core
// actually references.
//
// Anything the port needs from the real utils.h is re-implemented against the
// OHOS platform layer (hilog, native file APIs) instead of wxWidgets, and lives
// in native/port/.

#ifndef AGI_OHOS_UTILS_H
#define AGI_OHOS_UTILS_H

#include <libaegisub/ass/time.h>
#include <libaegisub/color.h>
#include <libaegisub/fs.h>
#include <libaegisub/util.h>

#include <wx/string.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

// --- string helpers used by the parsers ------------------------------------
/// The OHOS core works in UTF-8, so the platform conversion is the identity.
inline std::string from_wx(std::string_view str) { return std::string(str); }

/// Absolute value, spelled differently from std::abs upstream.
template <typename T> T tabs(T x) { return x < 0 ? -x : x; }

/// Get the middle value of a, b, and c (i.e. clamp b to [a,c])
/// @precondition a <= c
///
/// This is upstream src/utils.h's *global-namespace* `mid`, which is distinct
/// from agi::util::mid in <libaegisub/util.h> (the two have different
/// implementations of the same idea).  ass_style.cpp and ass_dialogue.cpp call
/// the unqualified one, so it has to exist here.
template<typename T> inline T mid(T a, T b, T c) {
	return a > b ? a : (b > c ? c : b);
}

/// Convert a std::string to a wxString (identity, both are UTF-8 here).
inline wxString to_wx(std::string_view str) { return wxString(std::string(str)); }
inline wxString to_wx(std::string const &str) { return wxString(str); }
inline wxString to_wx(const char *str) { return wxString(str ? str : ""); }

// --- number formatting ------------------------------------------------------
/// Format a float with `precision` decimals and no trailing zeros.
///
/// Matches upstream's declaration exactly, including the `precision = 3` default
/// (src/utils.h), which is what ass_override.cpp relies on when it writes a
/// `\pos`-style double back into a line.
///
/// Upstream's implementation uses agi::format (and therefore Boost.Interprocess
/// stream buffers) purely to call printf; this version uses snprintf and then
/// strips trailing zeros with the same rule, including the "keep one digit after
/// the point" behaviour (`1.000` -> `1.0`, `2.500` -> `2.5`).
inline std::string float_to_string(double val, int precision = 3) {
	char buf[64];
	std::snprintf(buf, sizeof buf, "%.*f", precision, val);

	std::string s(buf);
	const size_t pos = s.find_last_not_of('0');
	// If every trailing zero was removed, keep the last digit before the point.
	if (pos != std::string::npos && pos != s.find('.'))
		s.erase(pos + 1);
	return s;
}

// wxColour and from_wx(wxColour) used to be defined here as a stopgap, before
// anything needed them.  They now live in the compat layer proper --
// native/compat/incl/wx/colour.h and native/port/compat_ohos.cpp -- because the
// audio timing controllers need a real wxPen, and two definitions of wxColour in one
// translation unit is a redefinition error.  Nothing in the port referenced the old
// lowercase fields directly, so removing them here was a pure move.

#endif // AGI_OHOS_UTILS_H
