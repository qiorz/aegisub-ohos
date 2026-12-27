// Aegisub on OHOS -- minimal replacement for src/dialogs.h.
//
// Upstream `dialogs.h` is a grab bag of modal dialog helpers.  Of the portable
// core files, only `subtitle_format_txt.cpp` includes it, for the "which
// encoding is this text file" prompt.
//
// On OHOS a modal native dialog cannot be raised from inside a parser, and it
// would be wrong to do so: the encodings list has to be presented by ArkTS.
// The port therefore keeps the *data* function (the list of encodings) and
// drops the *prompt* function; ArkTS calls the former, shows its own dialog and
// passes the chosen encoding back down.

#ifndef AGI_OHOS_DIALOGS_H
#define AGI_OHOS_DIALOGS_H

#include <libaegisub/color.h>

#include <string>
#include <vector>

/// Confirm a plain-text (.txt) import.
///
/// Upstream shows a modal dialog to collect import settings.  On OHOS the core
/// never prompts (see native/port/dialogs.cpp): reaching the TXT reader already
/// means the caller asked for a .txt import, so this reports "proceed".
bool ShowPlainTextImportDialog();

/// Number of import-charset choices obtainable via GetEncodings().
int GetEncodingsCount();

/// The n-th (0-based) encoding name, as understood by libaegisub's charset
/// layer.  Returns nullptr when `n` is out of range.
const char *GetEncodings(int n);

#endif // AGI_OHOS_DIALOGS_H
