// Aegisub on OHOS -- <wx/intl.h> compatibility shim.
// See native/compat/incl/wx/string.h for the rationale.
#pragma once

#include "string.h"

// wxLocale / language helpers are GUI concerns; the OHOS port has no catalogues
// yet, so only the enumerations that leak into non-GUI code are defined.
enum wxLanguage {
	wxLANGUAGE_DEFAULT = 0,
	wxLANGUAGE_UNKNOWN = 1,
	wxLANGUAGE_ENGLISH = 2,
};

struct wxLanguageInfo {
	wxString CanonicalName;
	wxString Description;
	int Language;
};

enum wxLocaleCategory {
	wxLOCALE_CAT_NUMBER = 0,
	wxLOCALE_CAT_MONEY,
	wxLOCALE_CAT_DATE,
	wxLOCALE_CAT_TIME,
};

enum wxLocaleInfo {
	wxLOCALE_DECIMAL_POINT = 0,
	wxLOCALE_THOUSANDS_SEP,
	wxLOCALE_GROUPING,
};

// The translation entry point is a MACRO, defined in string.h, not a function:
//
//     #define wxGetTranslation(s) (s)
//
// Declaring it as a function here is what broke the build -- the preprocessor expands
// the name before the compiler sees a declaration, producing "expected unqualified-id"
// and "too many arguments provided to function-like macro invocation".  Anything that
// needs the two-argument (plural) form uses wxPLURAL/wxTRANSLATE from string.h instead.
// The `#ifndef wxGetTranslation` guard in string.h cannot catch this, because a
// function *definition* is not itself a macro and never satisfies the guard.
