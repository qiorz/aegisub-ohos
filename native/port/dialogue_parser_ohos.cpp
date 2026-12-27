// =============================================================================
//  GENERATED FILE -- do not edit by hand.
//  Produced by scripts/gen-forks.ps1 from upstream Aegisub 3.5.0.
//  Regenerate with:  powershell -ExecutionPolicy Bypass -File scripts/gen-forks.ps1
// =============================================================================
//
//  Upstream: libaegisub/ass/dialogue_parser.cpp
//  Transformations:
//    * <unicode/brkiter.h> -> no ICU break-iterator dependency at all.
//      Two reasons, in order of discovery: the OHOS sysroot does not ship that
//      header, and -- more importantly -- HarmonyOS ships ICU *without the
//      break-iteration resource data*, so ubrk_open() fails with
//      U_MISSING_RESOURCE_ERROR for every break type and every locale including
//      "root" (measured on the 2in1 emulator).  The C API is therefore not a
//      usable fallback either.
//    * SplitText(): icu::BreakIterator::createWordInstance + getRuleStatusVec
//      -> the port's own agi::BreakIterator in Word mode, with each span
//      classified through u_charType.  See native/port/unicode_ohos.cpp.
//
// The upstream text below is reproduced verbatim except for the transformations
// marked with "AGI_OHOS" immediately after this banner.

#define AGI_OHOS 1
// Copyright (c) 2012, Thomas Goyne <plorkyeran@aegisub.org>
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.
//
// THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
// WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
// MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
// ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
// WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
// ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
// OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
//
// Aegisub Project http://www.aegisub.org/

#include "libaegisub/ass/dialogue_parser.h"

#include "libaegisub/exception.h"
#include "libaegisub/spellchecker.h"
#include "libaegisub/unicode.h"
// AGI_OHOS: no <unicode/brkiter.h> (the sysroot does not ship it); the C API
// headers below provide ubrk_* and u_strFromUTF8.
#include <unicode/ubrk.h>
#include <unicode/uchar.h>
#include <unicode/ustring.h>
#include <unicode/utypes.h>
#include <unicode/utf8.h>

#include <vector>

namespace {

using TokenVec = std::vector<agi::ass::DialogueToken>;
using namespace agi::ass;
namespace dt = DialogueTokenType;
namespace ss = SyntaxStyle;

class SyntaxHighlighter {
	TokenVec ranges;
	std::string_view text;
	agi::SpellChecker *spellchecker;

	void SetStyling(size_t len, int type) {
		if (ranges.size() && ranges.back().type == type)
			ranges.back().length += len;
		else
			ranges.push_back(DialogueToken{type, len});
	}

public:
	SyntaxHighlighter(std::string_view text, agi::SpellChecker *spellchecker)
	: text(text)
	, spellchecker(spellchecker)
	{ }

	TokenVec Highlight(TokenVec const& tokens) {
		if (tokens.empty()) return ranges;

		size_t pos = 0;

		for (auto tok : tokens) {
			switch (tok.type) {
				case dt::KARAOKE_TEMPLATE: SetStyling(tok.length, ss::KARAOKE_TEMPLATE); break;
				case dt::KARAOKE_VARIABLE: SetStyling(tok.length, ss::KARAOKE_VARIABLE); break;
				case dt::LINE_BREAK: SetStyling(tok.length, ss::LINE_BREAK); break;
				case dt::ERROR:      SetStyling(tok.length, ss::ERROR);      break;
				case dt::ARG:        SetStyling(tok.length, ss::PARAMETER);  break;
				case dt::COMMENT:    SetStyling(tok.length, ss::COMMENT);    break;
				case dt::DRAWING_CMD:SetStyling(tok.length, ss::DRAWING_CMD);break;
				case dt::DRAWING_X:  SetStyling(tok.length, ss::DRAWING_X);  break;
				case dt::DRAWING_Y:  SetStyling(tok.length, ss::DRAWING_Y);  break;
				case dt::DRAWING_ENDPOINT_X: SetStyling(tok.length, ss::DRAWING_ENDPOINT_X); break;
				case dt::DRAWING_ENDPOINT_Y: SetStyling(tok.length, ss::DRAWING_ENDPOINT_Y); break;
				case dt::TEXT:       SetStyling(tok.length, ss::NORMAL);     break;
				case dt::TAG_NAME:   SetStyling(tok.length, ss::TAG);        break;
				case dt::OPEN_PAREN: case dt::CLOSE_PAREN: case dt::ARG_SEP: case dt::TAG_START:
					SetStyling(tok.length, ss::PUNCTUATION);
					break;
				case dt::OVR_BEGIN: case dt::OVR_END:
					SetStyling(tok.length, ss::OVERRIDE);
					break;
				case dt::WHITESPACE:
					if (ranges.size() && ranges.back().type == ss::PARAMETER)
						SetStyling(tok.length, ss::PARAMETER);
					else if (ranges.size() && ranges.back().type == ss::DRAWING_ENDPOINT_X)
						SetStyling(tok.length, ss::DRAWING_ENDPOINT_X); 	// connect the underline between x and y of endpoints
					else
						SetStyling(tok.length, ss::NORMAL);
					break;
				case dt::WORD:
					if (spellchecker && !spellchecker->CheckWord(text.substr(pos, tok.length)))
						SetStyling(tok.length, ss::SPELLING);
					else
						SetStyling(tok.length, ss::NORMAL);
					break;
			}

			pos += tok.length;
		}

		return ranges;
	}
};

class WordSplitter {
	std::string_view text;
	std::vector<DialogueToken> &tokens;
	size_t pos = 0;

	void SwitchTo(size_t &i, int type, size_t len) {
		auto old = tokens[i];
		tokens[i].type = type;
		tokens[i].length = len;

		if (old.length != (size_t)len) {
			tokens.insert(tokens.begin() + i + 1, DialogueToken{old.type, old.length - len});
			++i;
		}
	}

	// AGI_OHOS: rewritten because HarmonyOS ships ICU *without* the
	// break-iteration resource data -- ubrk_open() fails with
	// U_MISSING_RESOURCE_ERROR for every break type and locale (measured on the
	// 2in1 emulator image; see docs/STATUS.md).
	//
	// The port's agi::BreakIterator does its own segmentation, in Word mode, using
	// the Unicode property data that IS present (u_charType).  The resulting spans
	// are then classified as WORD when they begin with a letter/digit/ideograph,
	// and as TEXT otherwise -- which is what upstream's
	// UBRK_WORD_LETTER..UBRK_WORD_IDEO_LIMIT test decided, and what the syntax
	// highlighter's spell-check tokenisation consumes.
	void SplitText(size_t &i) {
		// thread_local: building the segmentation table is not free, and upstream
		// likewise reused one break iterator per thread.
		thread_local agi::BreakIterator words(agi::BreakIterator::Mode::Word);

		const std::string_view fragment(text.data() + pos, tokens[i].length);
		words.set_text(fragment);

		while (!words.done()) {
			const std::string_view piece = words.current();

			// Classify by the first code point of the span.
			int32_t at = 0;
			UChar32 first = U_SENTINEL;
			U8_NEXT(piece.data(), at, static_cast<int32_t>(piece.size()), first);

			auto token_type = dt::TEXT;
			if (first != U_SENTINEL) {
				switch (u_charType(first)) {
					case U_UPPERCASE_LETTER:
					case U_LOWERCASE_LETTER:
					case U_TITLECASE_LETTER:
					case U_MODIFIER_LETTER:
					case U_OTHER_LETTER:
					case U_DECIMAL_DIGIT_NUMBER:
						token_type = dt::WORD;
						break;
					default:
						break;
				}
			}

			SwitchTo(i, token_type, piece.size());
			words.next();
		}
	}

	void SplitDrawing(size_t &i) {
		size_t starti = i;

		// First, split into words
		size_t dpos = pos;
		size_t tlen = 0;
		bool tokentype = text[pos] == ' ' || text[pos] == '\t';
		while (tlen < tokens[i].length) {
			bool newtype = text[dpos] == ' ' || text[dpos] == '\t';
			if (newtype != tokentype) {
				tokentype = newtype;
				SwitchTo(i, tokentype ? dt::DRAWING_FULL : dt::WHITESPACE, tlen);
				tokens[i].type = tokentype ? dt::WHITESPACE : dt::DRAWING_FULL;
				tlen = 0;
			}
			++tlen;
			++dpos;
		}

		// Then, label all the tokens
		dpos = pos;
		int num_coord = 0;
		char lastcmd = ' ';

		for (size_t j = starti; j <= i; j++) {
			char c = text[dpos];
			if (tokens[j].type == dt::WHITESPACE) {
			} else if (lastcmd == ' ' && c != 'm') {
				tokens[j].type = dt::ERROR;
			} else if (c == 'm' || c == 'n' || c == 'l' || c == 's' || c == 'b' || c == 'p' || c == 'c') {
				tokens[j].type = dt::DRAWING_CMD;

				if (tokens[j].length != 1)
					tokens[j].type = dt::ERROR;
				if (num_coord % 2 != 0)
					tokens[j].type = dt::ERROR;

				lastcmd = c;
				num_coord = 0;
			} else {
				bool valid = true;
				for (size_t k = 0; k < tokens[j].length; k++) {
					char c = text[dpos + k];
					if (!((c >= '0' && c <= '9') || c == '.' || c == '+' || c == '-' || c == 'e' || c == 'E')) {
						valid = false;
					}
				}
				if (!valid)
					tokens[j].type = dt::ERROR;
				else if (lastcmd == 'b' && num_coord % 6 >= 4)
					tokens[j].type = num_coord % 2 == 0 ? dt::DRAWING_ENDPOINT_X : dt::DRAWING_ENDPOINT_Y;
				else
					tokens[j].type = num_coord % 2 == 0 ? dt::DRAWING_X : dt::DRAWING_Y;
				++num_coord;
			}

			dpos += tokens[j].length;
		}
	}

public:
	WordSplitter(std::string_view text, std::vector<DialogueToken> &tokens)
	: text(text)
	, tokens(tokens)
	{ }

	void SplitWords() {
		if (tokens.empty()) return;

		for (size_t i = 0; i < tokens.size(); ++i) {
			size_t len = tokens[i].length;
			if (tokens[i].type == dt::TEXT)
				SplitText(i);
			else if (tokens[i].type == dt::DRAWING_FULL) {
				SplitDrawing(i);
			}
			pos += len;
		}
	}
};
}

namespace agi::ass {

std::vector<DialogueToken> SyntaxHighlight(std::string_view text,
	                                       std::vector<DialogueToken> const& tokens,
	                                       SpellChecker *spellchecker) {
	return SyntaxHighlighter(text, spellchecker).Highlight(tokens);
}

void MarkDrawings(std::string_view str, std::vector<DialogueToken> &tokens) {
	if (tokens.empty()) return;

	size_t last_ovr_end = 0;
	for (size_t i = tokens.size(); i > 0; --i) {
		if (tokens[i - 1].type == dt::OVR_END) {
			last_ovr_end = i;
			break;
		}
	}

	size_t pos = 0;
	bool in_drawing = false;

	for (size_t i = 0; i < last_ovr_end; ++i) {
		size_t len = tokens[i].length;
		switch (tokens[i].type) {
			case dt::TEXT:
				if (in_drawing)
					tokens[i].type = dt::DRAWING_FULL;
				break;
			case dt::TAG_NAME:
				// Mark vector clip arguments as drawings
				if (i + 3 < tokens.size() && (len == 4 || len == 5) && str.substr(pos, len).ends_with("clip")) {
					if (tokens[i + 1].type != dt::OPEN_PAREN)
						goto tag_p;

					size_t drawing_start = 0;
					size_t drawing_end = 0;

					// Try to find a vector clip
					for (size_t j = i + 2; j < tokens.size(); j++) {
						if (tokens[j].type == dt::ARG_SEP) {
							if (drawing_start) {
								break; 	// More than two arguments - this is a rectangular clip
							}
							drawing_start = j + 1;
						} else if (tokens[j].type == dt::CLOSE_PAREN) {
							drawing_end = j;
							break;
						} else if (tokens[j].type != dt::WHITESPACE && tokens[j].type != dt::ARG) {
							break;
						}
					}

					if (!drawing_end)
						goto tag_p;
					if (!drawing_start)
						drawing_start = i + 2;
					if (drawing_end == drawing_start)
						goto tag_p;

					// We found a clip between drawing_start and drawing_end. Now, join
					// all the tokens into one and label it as a drawing.
					size_t tokenlen = 0;
					for (size_t j = drawing_start; j < drawing_end; j++) {
						tokenlen += tokens[j].length;
					}

					tokens[drawing_start].length = tokenlen;
					tokens[drawing_start].type = dt::DRAWING_FULL;
					tokens.erase(tokens.begin() + drawing_start + 1, tokens.begin() + drawing_end);
					last_ovr_end -= drawing_end - drawing_start - 1;
				}
tag_p:
				if (len != 1 || i + 1 >= tokens.size() || str[pos] != 'p')
					break;

				in_drawing = false;

				if (i + 1 == last_ovr_end || tokens[i + 1].type != dt::ARG)
					break;

				for (size_t j = pos + len; j < pos + len + tokens[i + 1].length; ++j) {
					char c = str[j];
					// I have no idea why one would use leading zeros for
					// the scale, but vsfilter allows it
					if (c >= '1' && c <= '9')
						in_drawing = true;
					else if (c != '0')
						break;
				}
				break;
			default: break;
		}

		pos += len;
	}

	// VSFilter treats unclosed override blocks as plain text, so merge all
	// the tokens after the last override block into a single TEXT (or DRAWING)
	// token
	for (size_t i = last_ovr_end; i < tokens.size(); ++i) {
		switch (tokens[i].type) {
			case dt::KARAOKE_TEMPLATE: break;
			case dt::KARAOKE_VARIABLE: break;
			case dt::LINE_BREAK: break;
			default:
				tokens[i].type = in_drawing ? dt::DRAWING_FULL : dt::TEXT;
				if (i > 0 && tokens[i - 1].type == tokens[i].type) {
					tokens[i - 1].length += tokens[i].length;
					tokens.erase(tokens.begin() + i);
					--i;
				}
		}
	}
}

void SplitWords(std::string_view str, std::vector<DialogueToken> &tokens) {
	MarkDrawings(str, tokens);
	WordSplitter(str, tokens).SplitWords();
}
}
