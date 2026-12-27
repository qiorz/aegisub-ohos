// Aegisub on OHOS -- ICU runtime diagnostic.
//
// The main probe reports that ubrk_open(UBRK_CHARACTER) fails on the HarmonyOS
// emulator while u_charType/u_strFoldCase/u_strToLower succeed, i.e. some ICU
// functionality works and break iteration does not.  This program exists to find
// out exactly why, because agi::BreakIterator depends on it.
//
// It reports, for each case, the ICU error name and the locale/data the library
// actually resolved.  Run it with:
//   hdc file send aegisub_icu_diag /data/local/tmp/
//   hdc shell /data/local/tmp/aegisub_icu_diag

#include <unicode/ubrk.h>
#include <unicode/uchar.h>
#include <unicode/uloc.h>
#include <unicode/ustring.h>
#include <unicode/utypes.h>
#include <unicode/uversion.h>

#include <cstdio>
#include <cstring>

namespace {

const char *err_name(UErrorCode e) { return u_errorName(e); }

void try_break(const char *label, UBreakIteratorType type, const char *locale) {
	UErrorCode err = U_ZERO_ERROR;
	UBreakIterator *bi = ubrk_open(type, locale, nullptr, 0, &err);
	std::printf("  %-38s locale=%-8s -> %s%s\n", label, locale,
	            err_name(err), bi ? "  [opened]" : "");
	if (bi) ubrk_close(bi);
}

void try_locale(const char *locale) {
	UErrorCode err = U_ZERO_ERROR;
	const char *canonical = uloc_getDefault();
	std::printf("default locale reported : %s   (requested %s)\n",
	            canonical ? canonical : "(null)", locale);

	// Does ICU consider this locale valid / does it have break data?
	err = U_ZERO_ERROR;
	UBreakIterator *bi = ubrk_open(UBRK_CHARACTER, locale, nullptr, 0, &err);
	std::printf("UBRK_CHARACTER         : %s\n", err_name(err));
	if (bi) {
		// Iterate a short ASCII + CJK string to see whether the rules work.
		const UChar text[] = { 'a', 'b', ' ', 0x4E2D, 0x6587, 0 };
		err = U_ZERO_ERROR;
		ubrk_setText(bi, text, 5, &err);
		int32_t breaks = 0;
		if (U_SUCCESS(err)) {
			while (ubrk_next(bi) != UBRK_DONE) ++breaks;
		}
		std::printf("  iterate 'ab 涓枃'    : err=%s breaks=%d (expect 5)\n",
		            err_name(err), breaks);
		ubrk_close(bi);
	}
}

} // namespace

int main() {
	std::printf("ICU runtime diagnostic\n");
	std::printf("ICU version      : %s\n", U_ICU_VERSION);
	std::printf("ICU major        : %d\n", U_ICU_VERSION_MAJOR_NUM);
	std::printf("default locale   : %s\n", uloc_getDefault());
	std::printf("\n");

	std::printf("-- serviceable Unicode properties (expected to work) --\n");
	std::printf("  u_charType(U+4E2D)      : %d\n", u_charType(0x4E2D));
	std::printf("  u_strToLower('ABC')     : ");
	{
		UErrorCode err = U_ZERO_ERROR;
		UChar in[3] = { 'A', 'B', 'C' }, out[8] = {};
		int32_t n = u_strToLower(out, 8, in, 3, "", &err);
		std::printf("err=%s len=%d\n", err_name(err), n);
	}

	std::printf("\n-- word / line / sentence / character break iterators --\n");
	try_break("UBRK_CHARACTER (default locale)", UBRK_CHARACTER, uloc_getDefault());
	try_break("UBRK_WORD      (default locale)", UBRK_WORD, uloc_getDefault());
	try_break("UBRK_LINE      (default locale)", UBRK_LINE, uloc_getDefault());
	try_break("UBRK_SENTENCE  (default locale)", UBRK_SENTENCE, uloc_getDefault());

	std::printf("\n-- locale variations for UBRK_CHARACTER --\n");
	try_break("root", UBRK_CHARACTER, "root");
	try_break("en", UBRK_CHARACTER, "en");
	try_break("en_US", UBRK_CHARACTER, "en_US");
	try_break("empty (system default)", UBRK_CHARACTER, "");
	try_break("zh_CN", UBRK_CHARACTER, "zh_CN");

	std::printf("\n-- detailed locale check --\n");
	try_locale(uloc_getDefault());
	try_locale("root");

	std::printf("\n-- alternative construction paths --\n");
	{
		// ubrk_openRules with empty rules: does the engine itself exist?
		UErrorCode err = U_ZERO_ERROR;
		UChar empty[] = { 0 };
		UBreakIterator *bi = ubrk_openRules(empty, 0, nullptr, 0, nullptr, &err);
		std::printf("  ubrk_openRules(empty rules)   : %s%s\n", err_name(err),
		            bi ? "  [opened]" : "");
		if (bi) ubrk_close(bi);
	}


	std::printf("\n-- can a character iterator be obtained per code point? --\n");
	{
		// Fallback the port could use if break iteration is unavailable.
		UErrorCode err = U_ZERO_ERROR;
		UBreakIterator *bi = ubrk_open(UBRK_CHARACTER, "root", nullptr, 0, &err);
		if (U_SUCCESS(err) && bi) {
			std::printf("  root-locale character iterator available\n");
			ubrk_close(bi);
		}
		else {
			std::printf("  root-locale character iterator unavailable (%s)\n",
			            err_name(err));
		}
	}

	std::printf("\ndiagnostic complete\n");
	return 0;
}


