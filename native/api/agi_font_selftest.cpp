// Aegisub on OHOS -- the font-access probe, reachable from the application.
//
// Why this has to run inside the application
// ------------------------------------------
// The question is "can an *application* reach the system fonts", and the answer depends on the
// identity doing the asking.  `hdc shell` can read `/system/fonts/HarmonyOS_Sans.ttf`; `hdc file
// recv` cannot, and neither can the app sandbox (docs/STATUS.md §3.1).  So a probe run from the
// CLI would answer a different question and answer it "yes", which is worse than not asking.
//
// The report is captured to a string rather than printed, for the same reason as the other
// in-app suites: inside the application a print goes nowhere observable, and the caller is the
// one that can show it.

#include "agi_capture.h"
#include "agi_core_c_api.h"

/// Declared in probe/font_access_checks.cpp; returns the number of failures.
int run_font_access_checks(const char *bundled_font);

/// Probe how the application can reach fonts, and return the report.
///
/// `bundled_font` is optional: a font file the caller has already made readable, which exercises
/// the full-descriptor attribute accessors and stands in for the bundled-font route.
char *agi_font_access_report(const char *scratch_dir, const char *bundled_font) {
	return agi_capture::capture_stdout(scratch_dir, "font-access.log", "FONT ACCESS PASSED",
	                                   [&] { return run_font_access_checks(bundled_font); });
}
