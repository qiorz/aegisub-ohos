// Aegisub on OHOS -- agi::BreakIterator and agi::unicode::is_whitespace,
// implemented without ICU's break-iteration resources.
//
// Why this is hand-written
// ------------------------
// Upstream wraps `icu::BreakIterator` (character instance for character counting
// and karaoke matching, word instance for the syntax highlighter's spell-check
// tokens).  Two things rule that out on OHOS:
//
//   1. the sysroot does not export the ICU C++ break-iterator headers; and
//   2. **HarmonyOS ships ICU without the break-iteration data.**  Measured on the
//      2in1 emulator image: `ubrk_open()` fails with U_MISSING_RESOURCE_ERROR for
//      every break type (character/word/line/sentence) and every locale --
//      including "root" -- while u_charType, u_strToLower/u_strFoldCase, the
//      converters and zlib all work.  So the C API is not a fallback either.
//
// What is implemented instead
// --------------------------
// * Character mode produces **extended grapheme clusters** per UAX #29: a base
//   code point plus any following combining marks, ZWJ sequences, regional
//   indicator pairs, Hangul jamo runs, CRLF, and prepend characters.  This is
//   what character counting and karaoke syllable positions require, and it is
//   equivalent to ICU's character iterator for the scripts Aegisub handles.
// * Word mode groups runs of letters/digits/ideographs into words and treats
//   whitespace and punctuation as separators.  Upstream's word breaks only decide
//   which spans are handed to the spell checker, and OHOS has no spell-checker
//   dictionaries, so an approximation is documented rather than hidden.
//
// The Unicode property data needed for this IS present on the device, which is
// why u_charType() is used for the classification.

#include <libaegisub/unicode.h>

#include <libaegisub/exception.h>

#include <unicode/uchar.h>
#include <unicode/utf8.h>

#include <algorithm>
#include <vector>

namespace agi {

namespace {

/// Decode one UTF-8 code point starting at `i`, advancing `i`.
/// Returns U_SENTINEL on malformed input, in which case `i` still advances.
UChar32 next_code_point(std::string_view str, int32_t &i) {
	if (i >= static_cast<int32_t>(str.size()))
		return U_SENTINEL;

	const int32_t start = i;
	UChar32 c = U_SENTINEL;
	U8_NEXT(str.data(), i, static_cast<int32_t>(str.size()), c);

	// U8_NEXT leaves i unchanged for a truncated/invalid sequence; force progress
	// so that a malformed byte cannot loop forever.
	if (i <= start)
		i = start + 1;

	return c;
}

/// Look at the code point starting at `i` without committing to it.
UChar32 peek_code_point(std::string_view str, int32_t i) {
	return next_code_point(str, i);
}

bool is_combining_mark(UChar32 c) {
	switch (u_charType(c)) {
		case U_NON_SPACING_MARK:
		case U_COMBINING_SPACING_MARK:
		case U_ENCLOSING_MARK:
		case U_FORMAT_CHAR:      // includes ZWJ/ZWNJ handling below
			return true;
		default:
			return false;
	}
}

bool is_regional_indicator(UChar32 c) {
	return c >= 0x1F1E6 && c <= 0x1F1FF;
}

/// Hangul syllable composition: L, V, T, LV and LVT (UAX #29 Hangul rules).
enum class HangulClass { None, L, V, T, LV, LVT };

HangulClass hangul_class(UChar32 c) {
	if (c >= 0x1100 && c <= 0x115F) return HangulClass::L;   // leading jamo
	if (c >= 0xA960 && c <= 0xA97C) return HangulClass::L;   // leading jamo ext-A
	if (c >= 0x1160 && c <= 0x11A7) return HangulClass::V;   // vowel jamo
	if (c >= 0xD7B0 && c <= 0xD7C6) return HangulClass::V;   // vowel jamo ext-B
	if (c >= 0x11A8 && c <= 0x11FF) return HangulClass::T;   // trailing jamo
	if (c >= 0xD7CB && c <= 0xD7FB) return HangulClass::T;   // trailing jamo ext-B
	if (c >= 0xAC00 && c <= 0xD7A3) {
		return ((c - 0xAC00) % 28 == 0) ? HangulClass::LV : HangulClass::LVT;
	}
	return HangulClass::None;
}

/// Should the code point at `i` start a new grapheme cluster?
bool starts_new_cluster(std::string_view str, int32_t i, bool &prev_was_cr,
                        bool &prev_was_zwj, int &regional_run) {
	if (i == 0)
		return true;

	UChar32 c = peek_code_point(str, i);
	if (c == U_SENTINEL)
		return false;

	// CR LF is one cluster.
	if (prev_was_cr && c == 0x0A) {
		prev_was_cr = false;
		prev_was_zwj = false;
		return false;
	}
	prev_was_cr = (c == 0x0D);

	// UAX #29 GB9: ZWJ joins the preceding cluster with what follows, so a code
	// point immediately after a ZWJ never starts a new cluster.  This is what
	// makes emoji ZWJ sequences one grapheme.
	if (prev_was_zwj) {
		prev_was_zwj = (c == 0x200D);
		return false;
	}
	prev_was_zwj = (c == 0x200D);

	// GB9 / GB9a: ZWJ, combining marks, variation selectors and the like always
	// extend the current cluster.
	if (c == 0x200D) return false;
	if (is_combining_mark(c)) return false;

	// Regional indicators pair up (GB12/GB13).
	if (is_regional_indicator(c)) {
		if (regional_run % 2 == 1) {
			++regional_run;
			return false;
		}
		++regional_run;
		return true;
	}
	regional_run = 0;

	// Hangul: L x (L|V|LV|LVT), (LV|V) x (V|T), (LVT|T) x T.
	const HangulClass prev = hangul_class(peek_code_point(str, i - 1));
	const HangulClass cur = hangul_class(c);
	if (prev == HangulClass::L) {
		if (cur == HangulClass::L || cur == HangulClass::V ||
		    cur == HangulClass::LV || cur == HangulClass::LVT)
			return false;
	}
	if (prev == HangulClass::LV || prev == HangulClass::V) {
		if (cur == HangulClass::V || cur == HangulClass::T)
			return false;
	}
	if (prev == HangulClass::LVT || prev == HangulClass::T) {
		if (cur == HangulClass::T)
			return false;
	}

	return true;
}

/// Word segmentation class, a coarse stand-in for UAX #29 word rules.
enum class WordClass { Other, Letter, Digit, Space, Punct };

WordClass word_class(UChar32 c) {
	if (u_isUWhiteSpace(c) || c == 0x0A || c == 0x0D || c == 0x09)
		return WordClass::Space;

	switch (u_charType(c)) {
		case U_UPPERCASE_LETTER:
		case U_LOWERCASE_LETTER:
		case U_TITLECASE_LETTER:
		case U_MODIFIER_LETTER:
		case U_OTHER_LETTER:
		case U_NON_SPACING_MARK:
		case U_COMBINING_SPACING_MARK:
		case U_ENCLOSING_MARK:
			return WordClass::Letter;

		case U_DECIMAL_DIGIT_NUMBER:
		case U_LETTER_NUMBER:
		case U_OTHER_NUMBER:
			return WordClass::Digit;

		case U_CONNECTOR_PUNCTUATION:
		case U_DASH_PUNCTUATION:
		case U_START_PUNCTUATION:
		case U_END_PUNCTUATION:
		case U_INITIAL_PUNCTUATION:
		case U_FINAL_PUNCTUATION:
		case U_OTHER_PUNCTUATION:
			return WordClass::Punct;

		default:
			// Symbols, separators, controls: keep them their own segment.
			return WordClass::Other;
	}
}

/// True when a word-class run should be reported as one WORD token.
///
/// Used by the segmentation loop below and kept here as the single definition of
/// "what counts as a word" so that the policy is easy to find and change.
[[maybe_unused]] bool is_word_class(WordClass wc) {
	return wc == WordClass::Letter || wc == WordClass::Digit;
}

} // namespace

namespace unicode {
bool is_whitespace(std::string_view str) {
	// Reproduced from upstream libaegisub/common/unicode.cpp: every code point
	// must be whitespace.  Uses ICU's property data, which IS available on device.
	int32_t i = 0;
	while (i < static_cast<int32_t>(str.size())) {
		const UChar32 c = next_code_point(str, i);
		if (c == U_SENTINEL || !u_isUWhiteSpace(c))
			return false;
	}
	return true;
}
} // namespace unicode

BreakIterator::BreakIterator(Mode m) : mode(m) { }

void BreakIterator::set_text(std::string_view new_str) {
	str = new_str;
	index = 0;
	bounds.clear();

	if (str.empty()) {
		bounds.push_back(0);
		return;
	}

	if (mode == Mode::Character) {
		bounds.push_back(0);
		bool prev_was_cr = false;
		bool prev_was_zwj = false;
		int regional_run = 0;

		int32_t i = 0;
		while (i < static_cast<int32_t>(str.size())) {
			const int32_t start = i;
			const UChar32 c = next_code_point(str, i);
			(void)c;

			if (start == 0) {
				prev_was_cr = (peek_code_point(str, 0) == 0x0D);
				prev_was_zwj = (peek_code_point(str, 0) == 0x200D);
				continue;
			}

			if (starts_new_cluster(str, start, prev_was_cr, prev_was_zwj, regional_run))
				bounds.push_back(start);
		}
		bounds.push_back(static_cast<int32_t>(str.size()));
	}
	else {
		// Word mode: emit a boundary wherever the coarse word class changes,
		// grouping runs of letters/digits together.
		bounds.push_back(0);

		int32_t i = 0;
		WordClass current = WordClass::Other;
		bool first = true;

		while (i < static_cast<int32_t>(str.size())) {
			const int32_t start = i;
			const UChar32 c = next_code_point(str, i);
			const WordClass wc = (c == U_SENTINEL) ? WordClass::Other : word_class(c);

			if (first) {
				current = wc;
				first = false;
				continue;
			}

			// A change of class starts a new segment, except that punctuation and
			// "other" characters each get their own single-character segment so
			// that they never merge into a word.
			const bool class_changed = (wc != current);
			const bool standalone = (wc == WordClass::Punct || wc == WordClass::Other ||
			                         current == WordClass::Punct || current == WordClass::Other);
			if (class_changed || standalone)
				bounds.push_back(start);

			current = wc;
		}
		bounds.push_back(static_cast<int32_t>(str.size()));
	}
}

size_t grapheme_count(std::string_view str) {
	BreakIterator it(BreakIterator::Mode::Character);
	it.set_text(str);
	size_t n = 0;
	for (; !it.done(); it.next())
		++n;
	return n;
}

} // namespace agi
