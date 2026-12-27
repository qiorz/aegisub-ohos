// Aegisub on OHOS -- replacement for <libaegisub/unicode.h>.
//
// Upstream wraps `icu::BreakIterator` (ICU C++ API).  The OHOS sysroot exports
// ICU's C API but not all of its C++ headers, so the port keeps the same public
// class shape and backs it with `UBreakIterator *` instead.
//
// The UTF-16 code units handed to ICU are kept in a member, because
// ubrk_setText() does not copy them (and because the sysroot's truncated
// <unicode/utext.h> makes the UText-based API unusable -- see
// native/port/unicode_ohos.cpp).
//
// Only the members Aegisub uses are kept; the iteration helpers reproduce
// upstream's semantics so that callers do not change.

#ifndef AGI_OHOS_LIB_UNICODE_H
#define AGI_OHOS_LIB_UNICODE_H

#include <cstdint>
#include <string_view>
#include <vector>

namespace agi {

namespace unicode {
/// True when every character in `str` (interpreted as UTF-8) is whitespace.
/// An empty string is whitespace, matching upstream.
bool is_whitespace(std::string_view str);
} // namespace unicode

/// Number of extended grapheme clusters in `str`.
///
/// Convenience wrapper over BreakIterator in Character mode; introduced by the
/// port because the OHOS probe needs to assert segmentation behaviour without
/// duplicating the loop.
size_t grapheme_count(std::string_view str);

/// Character-, word- or line-boundary iteration over a UTF-8 string.
///
/// Upstream wraps `icu::BreakIterator` (`createCharacterInstance` for character
/// counting and karaoke matching, `createWordInstance` for the syntax
/// highlighter's spell-check tokens).
///
/// The OHOS sysroot does not export ICU's C++ break-iterator headers, and -- more
/// importantly -- **HarmonyOS ships ICU without the break-iteration resource
/// data**: every `ubrk_open()` call fails with `U_MISSING_RESOURCE_ERROR`, for
/// every break type and every locale including "root", while character
/// properties (u_charType), case conversion and the converters work normally.
/// That was measured on the 2in1 emulator image (see docs/STATUS.md).
///
/// The port therefore implements segmentation itself, in the spirit of UAX #29:
///
///   * character mode produces **extended grapheme clusters** -- a base code point
///     together with any following combining marks, ZWJ sequences, regional
///     indicator pairs, Hangul jamo runs and CRLF.  This is what character
///     counting and karaoke syllable positions need, and it matches what ICU's
///     character iterator would have produced for the scripts Aegisub handles.
///   * word mode groups runs of letters/digits/ideographs into words and treats
///     whitespace and punctuation as separators.  Upstream's word breaks only
///     drive spell-check tokenisation, and spell checking is unavailable on OHOS
///     anyway (no word lists), so an approximation is honest here -- it is
///     documented as such rather than pretending to be UAX #29 word rules.
class BreakIterator {
public:
	enum class Mode { Character, Word };

private:
	Mode mode = Mode::Character;

	/// The text being iterated, as supplied by the caller.
	std::string_view str;

	/// Byte offsets of segment boundaries, in ascending order, starting at 0.
	std::vector<int32_t> bounds;

	/// Index into `bounds` of the current segment's end (bounds[current] .. bounds[current+1]).
	size_t index = 0;

public:
	explicit BreakIterator(Mode m = Mode::Character);
	~BreakIterator() = default;

	BreakIterator(BreakIterator const &) = delete;
	BreakIterator &operator=(BreakIterator const &) = delete;

	/// Point the iterator at `new_str` and advance to the first segment.
	void set_text(std::string_view new_str);

	bool done() const noexcept { return index + 1 >= bounds.size(); }

	/// True when the current segment reaches the end of the text.
	bool is_last() const noexcept { return index + 2 >= bounds.size(); }

	void next() noexcept {
		if (!done()) ++index;
	}

	std::string_view current() const noexcept {
		if (done()) return {};
		return str.substr(static_cast<size_t>(bounds[index]),
		                  static_cast<size_t>(bounds[index + 1] - bounds[index]));
	}

	std::string_view current_to_end() const noexcept {
		if (done()) return {};
		return str.substr(static_cast<size_t>(bounds[index]));
	}
};

} // namespace agi

#endif // AGI_OHOS_LIB_UNICODE_H
