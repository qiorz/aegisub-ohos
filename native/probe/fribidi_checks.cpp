// FriBidi on OHOS: does the bidirectional algorithm run, and does it agree with its own tables?
//
// ## Why the checks are shaped this way
//
// The tables this library reads were hand-generated for this port (see STATUS §3.3) because the
// machine has no host C compiler to run upstream's generators.  A table that is *wrong but
// plausible* is the danger: it compiles, the library runs, and the only symptom is text that
// orders incorrectly for some languages.
//
// So the checks do not just ask "did it produce output".  They ask for things where a wrong table
// gives a different *answer*:
//
//   * **Known characters have known bidi classes.**  An uppercase Latin letter is `L`, a Hebrew
//     letter is `R`, an Arabic letter is `AL`.  These are not in doubt, and a table built from the
//     wrong column would fail them.
//   * **A range that UnicodeData expresses as a range.**  U+0660 ARABIC-INDIC DIGIT ZERO is `AN`
//     and lives in a `First`/`Last` block.  A parser that ignored those blocks would give it the
//     default `L` -- so this one check covers the whole class of range-parsing mistakes.
//   * **Reordering actually happens.**  Bidi is not a lookup; if reordering were broken the
//     lookups would still pass.
//   * **Mirroring is applied**, because a parenthesis in right-to-left text must come out as the
//     other parenthesis.  This is a separate table and a separate code path.
//
// ## What is reported rather than asserted
//
// Where the answer depends on the font or the data rather than on this port -- how many codepoints
// a particular class has, whether a script is covered -- the number is printed and not asserted,
// so a genuine failure is not lost among expectations that were never guaranteed.

#include <fribidi.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, std::string const &what) {
	std::printf("[ %s ] %s\n", ok ? "ok" : "FAIL", what.c_str());
	if (!ok)
		++failures;
}

void note(std::string const &text) {
	std::printf("      %s\n", text.c_str());
}

/// The bidi class of one character, by name, for readable diagnostics.
std::string class_name(FriBidiCharType type) {
	switch (type) {
		case FRIBIDI_TYPE_LTR: return "LTR";
		case FRIBIDI_TYPE_RTL: return "RTL";
		case FRIBIDI_TYPE_AL: return "AL";
		case FRIBIDI_TYPE_EN: return "EN";
		case FRIBIDI_TYPE_AN: return "AN";
		case FRIBIDI_TYPE_WS: return "WS";
		case FRIBIDI_TYPE_BS: return "BS";
		case FRIBIDI_TYPE_NSM: return "NSM";
		case FRIBIDI_TYPE_BN: return "BN";
		case FRIBIDI_TYPE_ON: return "ON";
		default: return "other(" + std::to_string(static_cast<unsigned>(type)) + ")";
	}
}

/// Check one character's class, naming both sides when they differ.
void check_class(FriBidiChar character, FriBidiCharType expected, const char *description) {
	const FriBidiCharType actual = fribidi_get_bidi_type(character);
	const bool ok = (actual == expected);
	if (!ok) {
		char buffer[128];
		std::snprintf(buffer, sizeof(buffer), "U+%04X should be %s but is %s", character,
		              class_name(expected).c_str(), class_name(actual).c_str());
		check(false, std::string(description) + " (" + buffer + ")");
		return;
	}
	check(true, description);
}

} // namespace

/// Run the FriBidi checks.  Returns the number of failures.
int run_fribidi_checks() {
	std::printf("\n-- fribidi --\n");

	// Reported, not asserted.  `FRIBIDI_VERSION` comes from the config header this port generates,
	// and `fribidi_unicode_version` comes from the version header it also generates -- so printing
	// both is how a mismatch between the generated tables and the reported version would show up.
	note("library " FRIBIDI_VERSION ", Unicode "
	     + std::string(fribidi_unicode_version ? fribidi_unicode_version : "unknown"));

	// -----------------------------------------------------------------------
	// 1. Known characters have known bidi classes
	// -----------------------------------------------------------------------
	// This is the check that a table built from the wrong column fails.  Every expectation here is
	// an uncontroversial fact about Unicode, not something this port decided.
	{
		check_class('A', FRIBIDI_TYPE_LTR, "an uppercase Latin letter is left-to-right");
		check_class('0', FRIBIDI_TYPE_EN, "an ASCII digit is a European number");
		check_class(0x05D0, FRIBIDI_TYPE_RTL, "a Hebrew letter is right-to-left");
		check_class(0x0627, FRIBIDI_TYPE_AL, "an Arabic letter is an Arabic letter");
		check_class(' ', FRIBIDI_TYPE_WS, "a space is whitespace");
		check_class(0x0300, FRIBIDI_TYPE_NSM, "a combining mark is non-spacing");
		check_class(0x0028, FRIBIDI_TYPE_ON, "a parenthesis is 'other neutral'");
		check_class(0x000A, FRIBIDI_TYPE_BS, "a line feed is a block separator");
	}

	// -----------------------------------------------------------------------
	// 2. A codepoint that UnicodeData expresses as a *range*
	// -----------------------------------------------------------------------
	// The single most valuable check here.  ARABIC-INDIC DIGIT ZERO is `AN`, and it is inside a
	// `First`/`Last` block rather than listed on its own line.  A table generator that ignored those
	// blocks -- which is what a naive line reader does -- would give it the default `L`, and would
	// do the same for tens of thousands of other codepoints.  Everything else about such a table
	// looks right.
	{
		check_class(0x0660, FRIBIDI_TYPE_AN, "an Arabic-Indic digit is an Arabic number");
		check_class(0x0669, FRIBIDI_TYPE_AN, "and so is the last one in its range");
		check_class(0x06F0, FRIBIDI_TYPE_EN, "an extended Arabic-Indic digit is a European number");
		// The general category of the CJK block is different from its bidi class; a table built
		// from the wrong column would report the category here.
		check_class(0x4E00, FRIBIDI_TYPE_LTR, "a CJK ideograph is left-to-right despite its category");
	}

	// -----------------------------------------------------------------------
	// 3. Reordering actually happens
	// -----------------------------------------------------------------------
	// Lookups can be right while reordering is broken, so this exercises the algorithm rather than
	// the tables.  A Hebrew string must come back reversed relative to its input.
	//
	// **The type and bracket arrays must be filled in first.**  They are inputs to the embedding
	// level call, not outputs, and passing them empty asks the algorithm to resolve levels for a
	// string it has been told is entirely "unknown" -- which it answers with base LTR and uniform
	// levels, Looking like a reordering failure when nothing was wrong with the tables at all.
	// That mistake was in this check, not in the port.
	{
		// "abc" then two Hebrew letters then "def": with a right-to-left run in the middle, the
		// Hebrew letters must appear in reverse input order within the visual output.
		const FriBidiChar input[] = {'a', 'b', 0x05D0, 0x05D1, 'c', 'd'};
		const int length = static_cast<int>(sizeof(input) / sizeof(input[0]));

		FriBidiCharType types[6] = {};
		FriBidiBracketType brackets[6] = {};
		FriBidiParType base = FRIBIDI_PAR_ON;
		FriBidiLevel levels[6] = {};
		FriBidiChar visual[6] = {};
		FriBidiStrIndex map[6] = {};

		fribidi_get_bidi_types(input, length, types);
		fribidi_get_bracket_types(input, length, types, brackets);

		const FriBidiLevel resolved =
			fribidi_get_par_embedding_levels_ex(types, brackets, length, &base, levels);
		check(resolved >= 0, "paragraph embedding levels resolve");
		note("base direction resolved to " + std::string(base == FRIBIDI_PAR_RTL ? "RTL" : "LTR"));

		if (resolved >= 0) {
			check(levels[2] > levels[0],
			      "the Hebrew letters get a higher embedding level than the Latin ones");

			// The levels are printed, not just asserted.  If the reordering below ever fails, the
			// levels are what distinguish "the algorithm did not see the Hebrew as RTL" (a table
			// problem) from "the reorder call was used wrongly" (this check's problem) -- and the
			// first version of this check could not tell those apart, because it printed neither.
			std::string level_text;
			for (int i = 0; i < length; ++i)
				level_text += " " + std::to_string(static_cast<int>(levels[i]));
			note("embedding levels:" + level_text);

			// `visual_str` is an **input**: it is the string to be reordered, not a buffer to be
			// filled.  The header says so -- "visual string to reorder" -- and the first version of
			// this check passed an empty array, which produced an empty result and a position map
			// of all zeros.  That reads exactly like a broken reorderer and is not one.
			for (int i = 0; i < length; ++i)
				visual[i] = input[i];

			fribidi_reorder_line(FRIBIDI_FLAGS_DEFAULT | FRIBIDI_FLAGS_ARABIC, types, length, 0,
			                     base, levels, visual, map);
			std::string order;
			for (int i = 0; i < length; ++i)
				order += static_cast<char>(visual[i] < 128 ? visual[i] : '?');
			std::string mapped;
			for (int i = 0; i < length; ++i)
				mapped += " " + std::to_string(static_cast<int>(map[i]));
			note("visual order: " + order);
			note("position map:" + mapped);

			// The Hebrew run must be reversed: 0x05D1 before 0x05D0 in the output.
			int first_hebrew = -1;
			int second_hebrew = -1;
			for (int i = 0; i < length; ++i) {
				if (visual[i] == 0x05D0)
					first_hebrew = i;
				if (visual[i] == 0x05D1)
					second_hebrew = i;
			}
			check(first_hebrew >= 0 && second_hebrew >= 0 && second_hebrew < first_hebrew,
			      "the right-to-left run is reversed in the visual output");
		}
	}

	// -----------------------------------------------------------------------
	// 4. Mirroring, a separate table and a separate path
	// -----------------------------------------------------------------------
	{
		FriBidiChar mirrored = 0;
		const bool changed = fribidi_get_mirror_char('(', &mirrored);
		check(changed, "a left parenthesis has a mirror");
		if (changed) {
			char buffer[128];
			std::snprintf(buffer, sizeof(buffer), "'(' mirrors to U+%04X", mirrored);
			note(buffer);
			check(mirrored == ')', "and it is the right parenthesis");
		}

		FriBidiChar unchanged = 0;
		const bool letter_changed = fribidi_get_mirror_char('A', &unchanged);
		check(!letter_changed && unchanged == 'A', "a letter mirrors to itself and reports no change");
	}

	// -----------------------------------------------------------------------
	// 5. Joining types, the third generated table
	// -----------------------------------------------------------------------
	{
		// Arabic letter ALEF is right-joining; a Latin letter is non-joining.  Both are facts about
		// the script, not about this port.
		const FriBidiJoiningType alef = fribidi_get_joining_type(0x0627);
		const FriBidiJoiningType latin = fribidi_get_joining_type('A');
		note("joining type of U+0627: " + std::to_string(static_cast<int>(alef))
		     + ", of 'A': " + std::to_string(static_cast<int>(latin)));

		check(alef != FRIBIDI_JOINING_TYPE_U, "an Arabic letter has a joining type other than U");
		check(latin == FRIBIDI_JOINING_TYPE_U, "a Latin letter does not join");

		// A combining mark must be Transparent, or a vowel sign would break the join between two
		// letters.  This is the rule in ArabicShaping.txt's header that is easiest to miss.
		const FriBidiJoiningType mark = fribidi_get_joining_type(0x064E);   // Arabic fatha
		check(mark == FRIBIDI_JOINING_TYPE_T,
		      "a combining mark is Transparent, so it does not break a join");
	}

	// -----------------------------------------------------------------------
	// 6. Brackets, the fourth and fifth tables
	// -----------------------------------------------------------------------
	{
		const FriBidiBracketType open = fribidi_get_bracket('(');
		const FriBidiBracketType close = fribidi_get_bracket(')');
		check(open != FRIBIDI_NO_BRACKET, "a parenthesis is recognised as a bracket");
		check(close != FRIBIDI_NO_BRACKET, "and so is its pair");

		// Both sides of a pair must carry the same id, which is how the algorithm matches them.
		//
		// **Masked to the id bits**, because that is what the library itself compares: a returned
		// value also carries an "opening" flag in a higher bit, so the raw values for `(` and `)`
		// legitimately differ.  Comparing them unmasked fails on a correct table -- which is what
		// happened, and it read as a table bug.
		const FriBidiBracketType open_id = open & FRIBIDI_BRACKET_ID_MASK;
		const FriBidiBracketType close_id = close & FRIBIDI_BRACKET_ID_MASK;
		note("'(' id " + std::to_string(open_id) + ", ')' id " + std::to_string(close_id));
		check(open_id != 0 && open_id == close_id,
		      "an opening bracket and its closing pair share a bracket id");

		const FriBidiBracketType letter = fribidi_get_bracket('A');
		check(letter == FRIBIDI_NO_BRACKET, "a letter is not a bracket");
	}

	std::printf("      fribidi checks: %d failed\n", failures);
	return failures;
}
