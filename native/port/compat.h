// Aegisub on OHOS -- replacement for the wx-compatibility half of src/compat.h.
//
// Upstream `src/compat.h` pulls in <wx/colour.h>, <wx/arrstr.h> and
// <wx/string.h> to declare the std<->wx conversion helpers.  The OHOS core has
// no wxWidgets, so this header supplies only the translation macros that the
// non-GUI sources use, and declares nothing that needs a widget toolkit.
//
// Files in native/core/ include "compat.h" (upstream include spelling); the
// include path ordering makes it resolve here.

#ifndef AGI_OHOS_COMPAT_H
#define AGI_OHOS_COMPAT_H

#include "format.h"

#include <libaegisub/color.h>

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <wx/colour.h>
#include <wx/pen.h>
#include <wx/string.h>

// Upstream defines these in <wx/intl.h>-land; the OHOS port has no gettext
// catalogues yet, so translations are the identity (see docs/PORTING.md).
#ifndef fmt_tl
#define fmt_tl(str, ...) agi::wxformat(wxS(str), __VA_ARGS__)
#endif

// Colour conversion.
//
// Note the inverted alpha convention: agi::Color uses 0 = transparent / 255 =
// opaque, while wxWidgets uses 0 = opaque / 255 = transparent.  Upstream converts
// with `255 - a` in both directions, and these do the same.  Getting it backwards
// makes markers invisible rather than wrongly coloured, which is much harder to
// spot, so the arithmetic is stated rather than hidden behind a cast.
//
// Declared but not defined until P2-B needed them: the timing controllers carry a
// wxPen, and `Pen` builds one from an option-held colour.
wxColour to_wx(agi::Color color);
wxPen to_wx(agi::Color color, int width, wxPenStyle style = wxPENSTYLE_SOLID);
agi::Color from_wx(wxColour colour);

#endif // AGI_OHOS_COMPAT_H
