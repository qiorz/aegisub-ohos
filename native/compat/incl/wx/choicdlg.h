// Aegisub on OHOS -- <wx/choicdlg.h> compatibility shim.
//
// upstream subtitle_format.cpp includes this header for exactly one thing:
// SubtitleFormat::AskForFPS(), which shows a modal "choose the frame rate" dialog
// via wxGetSingleChoiceIndex(), bracketed by wxIsBusy()/wxBeginBusyCursor()/
// wxEndBusyCursor().
//
// The port must not present modality from inside the format layer -- on OHOS the
// frame rate is chosen in ArkTS and passed in -- so the shim provides the symbols
// that make the file compile, and AskForFPS() is simply never reached:
// Callers that would need a frame rate on OHOS pass one explicitly
// (see docs/PORTING.md, phase 1).  Should it ever be called, it returns -1, which
// upstream defines as "no choice made".
//
// See native/compat/incl/wx/string.h for the rationale of this compatibility
// layer as a whole.

#ifndef AGI_OHOS_WX_CHOICEDLG_H
#define AGI_OHOS_WX_CHOICEDLG_H

#include "string.h"

// --- busy cursor state ------------------------------------------------------
// Upstream saves and restores the busy state around the modal dialog.  The port
// keeps a simple counter so that the save/restore logic keeps working if this
// path is ever taken, without pretending to own a cursor.
inline int &agi_ohos_busy_depth() {
	static int depth = 0;
	return depth;
}

inline bool wxIsBusy() { return agi_ohos_busy_depth() > 0; }
inline void wxBeginBusyCursor() { ++agi_ohos_busy_depth(); }
inline void wxEndBusyCursor() { if (agi_ohos_busy_depth() > 0) --agi_ohos_busy_depth(); }

// --- the choice dialog itself ----------------------------------------------
// Returns -1 ("nothing chosen"), which is the value upstream already handles.
inline int wxGetSingleChoiceIndex(const wxString &, const wxString &, const wxArrayString &) {
	return -1;
}

inline int wxGetSingleChoiceIndex(const char *, const char *, const wxArrayString &) {
	return -1;
}

// Upstream also uses wxGetSingleChoice (returning the string) elsewhere in the
// GUI; declaring it keeps this header a faithful stand-in.
inline wxString wxGetSingleChoice(const wxString &, const wxString &, const wxArrayString &) {
	return wxString();
}

#endif // AGI_OHOS_WX_CHOICEDLG_H
