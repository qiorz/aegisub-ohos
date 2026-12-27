// Aegisub on OHOS -- toolchain, compatibility-layer and Unicode-stack probe.
//
// Built by scripts/probe-native.ps1 for OHOS (aarch64 or x86_64) and pushed to a
// device with hdc.  It is deliberately free of Boost and of libaegisub objects so
// that it runs in seconds and reports on the platform rather than on the build.
//
// What it exercises:
//   * the OHOS NDK toolchain, sysroot and linker (musl, libc++)
//   * native/compat/incl/wx/string.h        the wxWidgets compatibility layer
//   * native/port/libaegisub/unicode.h      the port's own segmentation
//   * ICU's C API: u_charType / u_strFoldCase / u_strToLower / ubrk_*
//   * iconv (musl) with the encodings Aegisub converts subtitles from
//   * zlib from the sysroot
//
// NOTE: this file is intentionally pure ASCII.  Non-ASCII test strings are built
// from explicit UTF-8 byte escapes so that the file cannot be corrupted by a
// non-UTF-8 editor or by scripting on a GBK-default Windows host.

#include <libaegisub/unicode.h>

#include <iconv.h>
#include <unicode/ubrk.h>
#include <unicode/uchar.h>
#include <unicode/ustring.h>
#include <unicode/utypes.h>
#include <unicode/utf8.h>
#include <wx/string.h>
#include <zlib.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char *what) {
	std::printf("%s %s\n", condition ? "[ ok ]" : "[FAIL]", what);
	if (!condition) ++failures;
}

// Test strings, spelled as UTF-8 bytes.
//   U+4E2D U+6587            = E4 B8 AD E6 96 87   ("ZhongWen" = Chinese)
//   U+0301 combining acute   = CC 81
//   U+30A2 katakana A        = E3 82 A2
constexpr const char *kChinese = "\xE4\xB8\xAD\xE6\x96\x87";
constexpr const char *kEAcute = "e\xCC\x81";
constexpr const char *kZwjWomanPair =
	"\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA9"; // woman ZWJ woman

// ---------------------------------------------------------------------------
// wxWidgets compatibility layer
// ---------------------------------------------------------------------------
void check_wx_compat() {
	wxString s("shift");
	s += wxString("-jis");
	check(std::strcmp(s.utf8_str(), "shift-jis") == 0, "wx compat: concatenation and utf8_str()");
	check(s == "shift-jis", "wx compat: operator== against a literal");
	check(s != "other", "wx compat: operator!=");
	check(s.size() == 9, "wx compat: size()");
	check(wxString("a") < wxString("b"), "wx compat: operator< (used by AssFile::Commit)");
	check(wxString() == "", "wx compat: default-constructed string is empty");

	// UTF-8 must pass through verbatim: the port never transcodes.
	const wxString utf8(kChinese);
	check(utf8.size() == 6, "wx compat: UTF-8 bytes preserved verbatim");
	check(std::strlen(s.utf8_str()) == 9, "wx compat: implicit C string use");

	wxArrayString arr;
	arr.Add(wxString("first"));
	arr.Add("second");
	check(arr.GetCount() == 2, "wx compat: wxArrayString");
}

// ---------------------------------------------------------------------------
// ICU C API
// ---------------------------------------------------------------------------
void check_icu() {
	check(U_ICU_VERSION_MAJOR_NUM >= 60, "ICU: version macro present");
	check(u_charType(0x4E2D) == U_OTHER_LETTER, "ICU: U+4E2D classified as a letter");
	check(u_isUWhiteSpace(0x20) != 0, "ICU: U+0020 is whitespace");
	check(u_isUWhiteSpace(0x4E2D) == 0, "ICU: U+4E2D is not whitespace");

	UErrorCode err = U_ZERO_ERROR;
	UChar fold_in[4] = { 'A', 0x00DF, 'Z', 0 };
	UChar fold_out[16] = {};
	const int32_t fold_len = u_strFoldCase(fold_out, 16, fold_in, 3, U_FOLD_CASE_DEFAULT, &err);
	check(U_SUCCESS(err) && fold_len == 4, "ICU: u_strFoldCase available (A sharp-S Z -> 4 units)");

	err = U_ZERO_ERROR;
	UChar lower_in[3] = { 'A', 'B', 'C' };
	UChar lower_out[16] = {};
	const int32_t lower_len = u_strToLower(lower_out, 16, lower_in, 3, "", &err);
	check(U_SUCCESS(err) && lower_len == 3 && lower_out[0] == 'a',
	      "ICU: u_strToLower available (ABC -> abc)");

	// Break iteration.
	//
	// IMPORTANT: HarmonyOS ships ICU *without the break-iteration resource data*.
	// Measured on the 2in1 emulator image, ubrk_open() fails with
	// U_MISSING_RESOURCE_ERROR for every break type and every locale (including
	// "root"), while character properties, case conversion and iconv all work.
	//
	// The port does not depend on it: agi::BreakIterator segments text itself
	// (native/port/unicode_ohos.cpp).  This check therefore asserts what the
	// platform actually offers, so a change in either direction is visible.
	err = U_ZERO_ERROR;
	UBreakIterator *bi = ubrk_open(UBRK_CHARACTER, "", nullptr, 0, &err);
	if (bi) {
		const UChar text16[2] = { 0x4E2D, 0x6587 };
		err = U_ZERO_ERROR;
		ubrk_setText(bi, text16, 2, &err);
		if (U_SUCCESS(err)) {
			int32_t breaks = 0;
			while (ubrk_next(bi) != UBRK_DONE) ++breaks;
			check(breaks == 2, "ICU: ubrk_next yields 2 characters for Chinese test string");
		}
		else {
			check(false, "ICU: ubrk_setText with UTF-16");
		}
		ubrk_close(bi);
	}
	else {
		check(err == U_MISSING_RESOURCE_ERROR,
		      "ICU: ubrk_open unavailable with U_MISSING_RESOURCE_ERROR (no break data shipped)");
		std::printf("       note: ICU break iteration is absent on this platform; the port does its\n");
		std::printf("             own segmentation, so this is not a functional gap.\n");
	}
}

// ---------------------------------------------------------------------------
// The port's own segmentation (must work regardless of ICU's break data)
// ---------------------------------------------------------------------------
void check_port_segmentation() {
	// A base letter followed by a combining mark is ONE grapheme: this is exactly
	// what character counting and karaoke syllable positions rely on.
	check(agi::grapheme_count(kEAcute) == 1,
	      "port segmentation: 'e' + combining acute is 1 grapheme");
	check(agi::grapheme_count(kChinese) == 2,
	      "port segmentation: Chinese test string is 2 graphemes");
	check(agi::grapheme_count(kZwjWomanPair) == 1,
	      "port segmentation: ZWJ emoji sequence is 1 grapheme");
	check(agi::grapheme_count("a\r\nb") == 3,
	      "port segmentation: CRLF is a single break");
	check(agi::grapheme_count("") == 0, "port segmentation: empty string has 0 graphemes");
	check(agi::grapheme_count("abc") == 3, "port segmentation: ASCII letters");

	// Iterate a mixed string and confirm the pieces concatenate back to the input.
	{
		agi::BreakIterator it(agi::BreakIterator::Mode::Character);
		const std::string input = std::string("ab") + kEAcute + kChinese;
		it.set_text(input);

		std::string rebuilt;
		int segments = 0;
		for (; !it.done(); it.next()) {
			rebuilt.append(it.current());
			++segments;
		}
		check(rebuilt == input, "port segmentation: segments reassemble the input");
		check(segments == 5, "port segmentation: 'ab' + e-acute + 2 CJK = 5 segments");
	}

	// Word mode: letters and digits group, punctuation separates.
	{
		agi::BreakIterator it(agi::BreakIterator::Mode::Word);
		it.set_text("ab-cd 12");
		std::vector<std::string> pieces;
		for (; !it.done(); it.next())
			pieces.emplace_back(it.current());

		int words = 0;
		for (auto const &p : pieces) {
			if (!p.empty() && ((p[0] >= 'a' && p[0] <= 'z') || (p[0] >= '0' && p[0] <= '9')))
				++words;
		}
		check(words == 3, "port segmentation: word mode finds ab, cd, 12");
	}
}

// ---------------------------------------------------------------------------
// iconv -- the encodings Aegisub actually converts from
// ---------------------------------------------------------------------------
bool converts(const char *to, const char *from, const char *input, size_t in_len, const char *expected) {
	iconv_t cd = iconv_open(to, from);
	if (cd == (iconv_t)-1) return false;

	std::vector<char> out(in_len * 8 + 16, 0);
	char *in_ptr = const_cast<char *>(input);
	size_t in_left = in_len;
	char *out_ptr = out.data();
	size_t out_left = out.size();

	const size_t rc = iconv(cd, &in_ptr, &in_left, &out_ptr, &out_left);
	iconv_close(cd);
	if (rc == (size_t)-1) return false;

	return std::string(out.data(), out.size() - out_left) == expected;
}

void check_iconv() {
	// GB18030 D6D0 -> UTF-8 E4B8AD
	check(converts("UTF-8", "GB18030", "\xD6\xD0", 2, "\xE4\xB8\xAD"),
	      "iconv: GB18030 -> UTF-8 (Chinese)");
	// Shift_JIS 8341 -> UTF-8 E382A2
	check(converts("UTF-8", "SHIFT_JIS", "\x83\x41", 2, "\xE3\x82\xA2"),
	      "iconv: Shift_JIS -> UTF-8 (katakana)");
	// BIG5 A4A4 -> UTF-8 E4B8AD
	check(converts("UTF-8", "BIG5", "\xA4\xA4", 2, "\xE4\xB8\xAD"),
	      "iconv: BIG5 -> UTF-8 (Chinese)");
	// CP1252 E9 -> UTF-8 C3A9
	check(converts("UTF-8", "CP1252", "\xE9", 1, "\xC3\xA9"),
	      "iconv: CP1252 -> UTF-8 (e acute)");
	// UTF-16LE BOM-less "A" -> UTF-8
	check(converts("UTF-8", "UTF-16LE", "A\x00", 2, "A"),
	      "iconv: UTF-16LE -> UTF-8");
}

// ---------------------------------------------------------------------------
// zlib
// ---------------------------------------------------------------------------
void check_zlib() {
	check(zlibVersion() != nullptr, "zlib: version string available");

	const char input[] = "Aegisub on OHOS";
	unsigned char compressed[128];
	uLongf compressed_len = sizeof compressed;
	const int rc = compress(compressed, &compressed_len,
	                        reinterpret_cast<const Bytef *>(input), sizeof input);
	check(rc == Z_OK, "zlib: compress() succeeds");

	if (rc == Z_OK) {
		char restored[128];
		uLongf restored_len = sizeof restored;
		const int rc2 = uncompress(reinterpret_cast<Bytef *>(restored), &restored_len,
		                           compressed, compressed_len);
		check(rc2 == Z_OK && std::strcmp(restored, input) == 0, "zlib: decompress() round-trips");
	}
}

} // namespace

int main() {
	std::printf("Aegisub on OHOS -- native probe\n");
	std::printf("ICU %s, zlib %s\n", U_ICU_VERSION, zlibVersion());

#if defined(__OHOS__)
	const int is_ohos = 1;
#else
	const int is_ohos = 0;
#endif
#if defined(__MUSL__)
	const int is_musl = 1;
#else
	const int is_musl = 0;
#endif
#if defined(__aarch64__)
	const int is_arm64 = 1;
#else
	const int is_arm64 = 0;
#endif
#if defined(__x86_64__)
	const int is_x64 = 1;
#else
	const int is_x64 = 0;
#endif
	std::printf("__OHOS__=%d  __MUSL__=%d  aarch64=%d  x86_64=%d\n\n",
	            is_ohos, is_musl, is_arm64, is_x64);

	check_wx_compat();
	check_icu();
	check_port_segmentation();
	check_iconv();
	check_zlib();

	std::printf("\n%s (%d failure%s)\n",
	            failures == 0 ? "PROBE PASSED" : "PROBE FAILED",
	            failures, failures == 1 ? "" : "s");
	return failures == 0 ? 0 : 1;
}
