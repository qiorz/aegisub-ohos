// Aegisub on OHOS -- the "ask the user something" helpers the parsers call.
//
// Upstream `src/dialogs.h` declares a handful of modal prompts.  Exactly two are
// reachable from the portable core:
//
//   * ShowPlainTextImportDialog()  -- used by subtitle_format_txt.cpp
//   * GetEncodings()/GetEncodingsCount() -- used by the charset pickers
//
// On OHOS there is no native modal that a *parser* may raise, and raising one
// would be wrong: the decision belongs to ArkTS, which has the context to ask.
// The port therefore implements the non-interactive behaviour that is correct for
// a programmatic import:
//
//   * ShowPlainTextImportDialog() returns true, i.e. "yes, import this plain text
//     file".  Upstream shows the dialog to confirm the import settings; a caller
//     reaching the TXT reader on OHOS has already decided to read the file
//     (subtitle_format_txt.cpp is also the last registered reader, so it is only
//     selected for a .txt extension).  Returning false would make plain-text
//     import impossible rather than merely unprompted.
//
//   * GetEncodings() exposes the same list upstream offers, derived from
//     libaegisub's charsets.def through the iconv capability probe, so ArkTS can
//     present its own picker over real, supported encodings.

#include "dialogs.h"

#include <libaegisub/charset_conv.h>

#include <string>
#include <vector>

namespace {
/// The encodings list, built once on first use.
///
/// `GetEncodingsList` is upstream's own helper: it walks charsets.def and keeps
/// only the names the linked iconv can actually convert, so the list is correct
/// for musl's iconv rather than a hard-coded guess.
const std::vector<std::string> &encoding_names() {
	static const std::vector<std::string> names = agi::charset::GetEncodingsList<std::vector<std::string>>();
	return names;
}
} // namespace

bool ShowPlainTextImportDialog() {
	// See the file header: the OHOS core never prompts, and refusing here would
	// disable plain-text import outright.
	return true;
}

int GetEncodingsCount() {
	return static_cast<int>(encoding_names().size());
}

const char *GetEncodings(int n) {
	if (n < 0 || static_cast<size_t>(n) >= encoding_names().size())
		return nullptr;
	return encoding_names()[static_cast<size_t>(n)].c_str();
}
