// Aegisub on OHOS -- device checks for the syntax highlighting API.
//
// The lexer is upstream's, so these checks are not about the grammar: they pin
// down the *marshalling* the port added on top of it, which is where a port goes
// wrong:
//
//   * token offsets must be cumulative and the lengths must account for the whole
//     string, since the header documents byte offsets and the ArkTS side converts
//     them to UTF-16 indices;
//   * byte offsets must stay byte offsets for multibyte text -- the classic bug is
//     returning code-point or UTF-16 indices instead, which looks correct on ASCII
//     and shifts every CJK line;
//   * the classification must match what the desktop editor produces for the
//     constructs an editor actually reacts to (tags, parameters, punctuation,
//     line breaks, comments, drawings).
//
// Build: part of aegisub_cli.  Run on device:
//   hdc shell /data/local/tmp/aegisub_cli /data/local/tmp/sample.ass

#include "agi_core_c_api.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace agi_highlight {

int failures = 0;
int checks = 0;

void check(bool condition, const char *what) {
	++checks;
	std::printf("%s %s\n", condition ? "[ ok ]" : "[FAIL]", what);
	if (!condition) ++failures;
}

/// One token, with its text resolved for readable failures.
struct Token {
	int32_t offset;
	int32_t length;
	int32_t style;

	std::string text(std::string const &source) const {
		return source.substr(static_cast<size_t>(offset), static_cast<size_t>(length));
	}
};

/// Highlight `text` and return the tokens, asserting that the call succeeded.
std::vector<Token> highlight(std::string const &text, bool karaoke = false) {
	std::vector<Token> out;
	const agi_status status = agi_doc_highlight(text.c_str(), karaoke ? 1 : 0);
	if (status != AGI_OK) {
		check(false, "agi_doc_highlight succeeded");
		return out;
	}

	const int32_t count = agi_last_token_count();
	std::vector<agi_token> raw(static_cast<size_t>(count > 0 ? count : 1));
	const int32_t written = agi_last_tokens(raw.data(), count);
	for (int32_t i = 0; i < written; ++i) {
		out.push_back(Token{raw[static_cast<size_t>(i)].offset,
		                    raw[static_cast<size_t>(i)].length,
		                    raw[static_cast<size_t>(i)].style});
	}
	return out;
}

/// Print the token list, so a failure can be read without a debugger.
void dump(std::string const &text, std::vector<Token> const &tokens) {
	std::printf("      %zu token(s) for %zu bytes:\n", tokens.size(), text.size());
	for (auto const &t : tokens) {
		std::printf("        [%3d+%3d] style=%-2d \"%s\"\n", t.offset, t.length, t.style,
		            t.text(text).c_str());
	}
}

/// The invariants every highlight result must satisfy.
void check_invariants(std::string const &text, char const *label) {
	const std::vector<Token> tokens = highlight(text);

	int32_t expected = 0;
	bool contiguous = true;
	for (auto const &t : tokens) {
		if (t.offset != expected)
			contiguous = false;
		expected += t.length;
	}

	if (!contiguous || expected != static_cast<int32_t>(text.size())) {
		std::printf("      INVARIANT FAILURE for %s\n", label);
		dump(text, tokens);
	}

	check(contiguous, (std::string("tokens are contiguous for ") + label).c_str());
	check(expected == static_cast<int32_t>(text.size()),
	      (std::string("tokens cover the whole string for ") + label).c_str());

	// The cross-check the header documents: the core's offsets must agree with a
	// running sum, and the tokens must account for the string exactly.
	//
	// An empty string produces no tokens, and agi_last_tokens_verify reports -1 for
	// "there is nothing to verify" rather than 0 -- so the empty case is checked
	// for that specific answer instead of being run through the loop.
	if (tokens.empty()) {
		int32_t code = AGI_OK;
		check(agi_last_tokens_verify(text.c_str(), &code, 1) == -1,
		      (std::string("agi_last_tokens_verify reports nothing to check for ") + label).c_str());
		return;
	}

	std::vector<int32_t> codes(tokens.size());
	const int32_t verified = agi_last_tokens_verify(text.c_str(), codes.data(),
	                                               static_cast<int32_t>(codes.size()));
	bool all_ok = verified == static_cast<int32_t>(tokens.size());
	for (int32_t i = 0; i < verified && all_ok; ++i)
		all_ok = codes[static_cast<size_t>(i)] == AGI_OK;
	check(all_ok, (std::string("agi_last_tokens_verify agrees for ") + label).c_str());
}

/// True when any token has the given style.
bool has_style(std::vector<Token> const &tokens, int32_t style) {
	for (auto const &t : tokens) {
		if (t.style == style)
			return true;
	}
	return false;
}

/// The text of the first token with the given style, or "".
std::string first_of(std::vector<Token> const &tokens, std::string const &text, int32_t style) {
	for (auto const &t : tokens) {
		if (t.style == style)
			return t.text(text);
	}
	return {};
}

// ---------------------------------------------------------------------------
// Offsets and coverage
// ---------------------------------------------------------------------------
void test_invariants() {
	std::printf("\n-- highlight: offsets and coverage --\n");

	check_invariants("", "empty text");
	check_invariants("plain text", "plain ASCII");
	check_invariants("{\\i1}italic{\\i0}", "an override pair");
	check_invariants("{\\pos(960,540)}positioned", "a tag with two arguments");
	check_invariants("line one\\Nline two", "an explicit line break");
	check_invariants("{\\p1}m 0 0 l 100 0{\\p0}", "a drawing");
	check_invariants("{\\c&HFF0000&}red", "a colour tag");

	// Multibyte text: three bytes per CJK character, four for an astral one.
	// Written as explicit escapes so this file stays ASCII.
	const std::string cjk = "\xE4\xB8\xAD\xE6\x96\x87\xE5\xAD\x97\xE5\xB9\x95"; // 4 chars, 12 bytes
	const std::string emoji = "\xF0\x9F\x98\x80";                                // 1 char, 4 bytes

	check_invariants(cjk, "CJK text");
	check_invariants("{" + cjk + "}", "CJK inside braces");
	check_invariants("line\\N" + cjk + "\\Nline", "CJK between line breaks");
	check_invariants(emoji + "{\\i1}x{\\i0}" + emoji, "emoji around a tag");

	// The offsets must be BYTE offsets.  "中文" is 6 bytes and 2 code points, so a
	// token at the end must start at byte 6, not at 2.
	{
		const std::string text = cjk + "{\\i1}";
		const std::vector<Token> tokens = highlight(text);
		bool saw_override_at_12 = false;
		for (auto const &t : tokens) {
			if (t.style == AGI_STYLE_OVERRIDE && t.offset == 12)
				saw_override_at_12 = true;
		}
		if (!saw_override_at_12) {
			std::printf("      offset check failed, token list:\n");
			dump(text, tokens);
		}
		check(saw_override_at_12,
		      "offsets are byte offsets: the brace after 4 CJK chars is at byte 12");
	}
}

// ---------------------------------------------------------------------------
// Classification
// ---------------------------------------------------------------------------
void test_classification() {
	std::printf("\n-- highlight: classification --\n");

	const std::string tagged = "{\\i1}hello{\\i0}";
	const std::vector<Token> tokens = highlight(tagged);
	dump(tagged, tokens);

	check(has_style(tokens, AGI_STYLE_TAG), "a tag name is classified as TAG");
	check(has_style(tokens, AGI_STYLE_PARAMETER), "a tag argument is classified as PARAMETER");
	check(has_style(tokens, AGI_STYLE_OVERRIDE), "the braces are classified as OVERRIDE");
	check(has_style(tokens, AGI_STYLE_NORMAL), "plain text is classified as NORMAL");

	check(first_of(tokens, tagged, AGI_STYLE_TAG) == "i",
	      "the tag name is \\i without the backslash or the digit");
	check(first_of(tokens, tagged, AGI_STYLE_PARAMETER) == "1",
	      "the parameter is the digit 1");
	check(first_of(tokens, tagged, AGI_STYLE_OVERRIDE) == "{",
	      "the override token is the opening brace");
	check(first_of(tokens, tagged, AGI_STYLE_NORMAL) == "hello",
	      "the plain text token is the visible text");

	// Punctuation inside a tag, and a multi-argument tag.
	{
		const std::string positioned = "{\\pos(960,540)}x";
		const std::vector<Token> t2 = highlight(positioned);
		check(has_style(t2, AGI_STYLE_PUNCTUATION), "parentheses and commas are PUNCTUATION");
		check(first_of(t2, positioned, AGI_STYLE_TAG) == "pos", "the tag name is pos");
	}

	// An explicit line break has its own class, because getting one wrong changes
	// how the line renders.
	{
		const std::string broken = "up\\Ndown";
		const std::vector<Token> t3 = highlight(broken);
		check(has_style(t3, AGI_STYLE_LINE_BREAK), "\\N is classified as LINE_BREAK");
		check(first_of(t3, broken, AGI_STYLE_LINE_BREAK) == "\\N",
		      "the line-break token is the \\N itself");
	}

	// A drawing: the command and its coordinates get drawing classes.
	{
		const std::string drawing = "{\\p1}m 0 0 l 100 0{\\p0}";
		const std::vector<Token> t4 = highlight(drawing);
		dump(drawing, t4);
		check(has_style(t4, AGI_STYLE_DRAWING_CMD), "a drawing command is classified as DRAWING_CMD");
		check(has_style(t4, AGI_STYLE_DRAWING_X) || has_style(t4, AGI_STYLE_DRAWING_Y),
		      "drawing coordinates are classified as DRAWING_X/Y");
	}

	// Karaoke templater syntax only appears when that grammar is selected.
	{
		const std::string templater = "{\\k10}ka";
		const std::vector<Token> plain = highlight(templater, false);
		const std::vector<Token> karaoke = highlight(templater, true);
		check(plain.size() > 0, "karaoke template text still tokenizes normally");
		check(karaoke.size() > 0, "karaoke template mode produces tokens");
	}
}

// ---------------------------------------------------------------------------
// Robustness
// ---------------------------------------------------------------------------
void test_robustness() {
	std::printf("\n-- highlight: robustness --\n");

	// An unterminated block must not hang or read past the end.
	{
		const std::string broken = "{\\i1 unclosed";
		check_invariants(broken, "an unterminated override block");
	}

	// Stray braces and a lone backslash.
	check_invariants("}}}", "stray closing braces");
	check_invariants("{{{", "stray opening braces");
	check_invariants("\\", "a lone backslash");
	check_invariants("{\\", "an override block containing only a backslash");

	// Invalid UTF-8 must not crash: the offsets still have to line up.
	{
		const std::string invalid = "ab\xFF\xFE" "cd";
		check_invariants(invalid, "invalid UTF-8 bytes");
	}

	// A long line, to show the token buffer is sized correctly rather than
	// truncated at some fixed limit.
	{
		std::string long_line;
		for (int i = 0; i < 400; ++i)
			long_line += "{\\i1}x{\\i0}";
		check_invariants(long_line, "a 4000-byte line");
	}

	// Failing calls report an error rather than crashing.
	check(agi_doc_highlight(nullptr, 0) != AGI_OK, "a null text argument is refused");

	// Asking for more tokens than exist returns what exists.
	{
		highlight("{\\i1}x{\\i0}");
		agi_token buffer[64] = {};
		const int32_t written = agi_last_tokens(buffer, 64);
		check(written > 0 && written <= 64, "agi_last_tokens returns the available count");
		check(agi_last_tokens(nullptr, 0) == 0, "a null output buffer returns 0");
		check(agi_last_tokens(buffer, 0) == 0, "a zero capacity returns 0");
	}
}

} // namespace agi_highlight

/// Run every highlighting check.  Returns the number of failures.
int run_highlight_checks() {
	agi_highlight::test_invariants();
	agi_highlight::test_classification();
	agi_highlight::test_robustness();

	std::printf("\n%s: %d checks, %d failure%s\n",
	            agi_highlight::failures == 0 ? "HIGHLIGHT CHECK PASSED" : "HIGHLIGHT CHECK FAILED",
	            agi_highlight::checks, agi_highlight::failures,
	            agi_highlight::failures == 1 ? "" : "s");
	return agi_highlight::failures;
}
