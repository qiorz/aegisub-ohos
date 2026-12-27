// Aegisub on OHOS -- checks for reading a script's `Audio File` property and resolving it.
//
// Why this is worth its own suite
// ------------------------------
// Opening the audio a script names is three steps that all fail *silently*: find the
// property, turn it into a path, and open that path.  Each failure just leaves the display
// empty, and "the script had no Audio File" looks exactly like "the file was not next to the
// script" from the outside.  So each step is asserted separately here, where the difference
// is visible.
//
// The resolution lives in the core rather than in ArkTS for exactly this reason: path
// arithmetic that can only be tested by launching an app is path arithmetic that will be
// wrong in ways nobody notices.

#include "agi_core_c_api.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int failures = 0;
int checks = 0;

void check(bool ok, std::string const &what) {
	++checks;
	if (ok) {
		std::printf("      [ ok ] %s\n", what.c_str());
	}
	else {
		++failures;
		std::printf("      [FAIL] %s\n", what.c_str());
	}
}

void note(std::string const &what) {
	std::printf("             %s\n", what.c_str());
}

/// A minimal but complete script carrying `audio`.
///
/// Deliberately complete -- styles and events included -- because the reader rejects a file
/// that is missing sections, and a fixture that only tested the property would not notice.
std::string script_with_audio(const std::string &audio) {
	return std::string("[Script Info]\n")
		+ "Title: audio file checks\n"
		+ "ScriptType: v4.00+\n"
		+ "WrapStyle: 0\n"
		+ "Audio File: " + audio + "\n"
		+ "\n[V4+ Styles]\n"
		+ "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
		  "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
		  "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
		+ "Style: Default,Arial,20,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,100,"
		  "100,0,0,1,2,2,2,10,10,10,1\n"
		+ "\n[Events]\n"
		+ "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
		+ "Dialogue: 0,0:00:00.00,0:00:01.00,Default,,0,0,0,,a line\n";
}

/// Every candidate the core reports for a script, in order.
std::vector<std::string> candidates_of(agi_doc *doc) {
	std::vector<std::string> out;
	const int32_t count = agi_doc_audio_candidate_count(doc);
	// Asked for more than expected, so a core that produced extra entries would be visible
	// rather than silently truncated.
	const int32_t room = count + 4;
	std::vector<const char *> buffer(static_cast<size_t>(room), nullptr);
	const int32_t written = agi_doc_audio_candidates(doc, buffer.data(), room);
	for (int32_t i = 0; i < written; ++i) {
		out.emplace_back(buffer[static_cast<size_t>(i)] ? buffer[static_cast<size_t>(i)] : "");
	}
	return out;
}

bool contains(std::vector<std::string> const &haystack, std::string const &needle) {
	for (auto const &item : haystack) {
		if (item == needle)
			return true;
	}
	return false;
}

} // namespace

/// Print every `[Script Info]` entry, so a property the UI cannot find can be traced to
/// whether the core holds it at all.
void dump_script_info(agi_doc *doc) {
	if (!doc) {
		std::printf("\n-- script info --\n      (no document)\n");
		return;
	}

	const int32_t count = agi_doc_info_count(doc);
	std::printf("\n-- script info (%d entries) --\n", count);

	std::vector<agi_info> entries(static_cast<size_t>(count > 0 ? count : 1));
	const int32_t written = agi_doc_info_list(doc, entries.data(), count);
	for (int32_t i = 0; i < written; ++i) {
		std::printf("      %s = %s\n", entries[static_cast<size_t>(i)].key,
		            entries[static_cast<size_t>(i)].value);
	}

	const char *audio = agi_doc_audio_file(doc);
	std::printf("      -> Audio File: %s\n", audio ? audio : "(none)");
}

int run_audio_file_checks() {
	std::printf("\n-- audio file resolution --\n");

	// The entries the parser produced, printed once.  A property that reads back empty while
	// the file clearly contains it is a parser problem, and the entry list is what tells the
	// two apart.
	{
		const std::string text = script_with_audio("tone.wav");
		agi_doc *doc = agi_doc_load(text.c_str(), text.size(), "/sandbox/cache/script.ass");
		if (doc) {
			dump_script_info(doc);
			agi_doc_free(doc);
		}
	}

	// -----------------------------------------------------------------------
	// 1. Reading the property
	// -----------------------------------------------------------------------
	{
		const std::string text = script_with_audio("tone.wav");
		agi_doc *doc = agi_doc_load(text.c_str(), text.size(), "/sandbox/cache/script.ass");
		check(doc != nullptr, "a script with an Audio File loads");
		if (doc) {
			const char *value = agi_doc_audio_file(doc);
			note(std::string("agi_doc_audio_file returned: ") + (value ? value : "(null)"));
			check(value != nullptr && std::strcmp(value, "tone.wav") == 0,
			      "the Audio File value is read back verbatim");
			// The general lookup is checked alongside so that a disagreement between the two
			// narrows the fault to the property reader rather than to the parser.
			const char *via_get = agi_doc_info_get(doc, "Audio File");
			note(std::string("agi_doc_info_get returned: ") + (via_get ? via_get : "(null)"));
			check(via_get != nullptr, "the property is also visible in the general info lookup");
			agi_doc_free(doc);
		}
	}

	// The property name is hand-written in a script file, so the case varies in the wild.
	// Rejecting a variant would silently lose the association between a script and its audio.
	{
		const std::string text = script_with_audio("tone.wav");
		std::string lowered = text;
		const std::string needle = "Audio File:";
		const size_t at = lowered.find(needle);
		check(at != std::string::npos, "the fixture contains the property line to lower-case");
		if (at != std::string::npos) {
			lowered.replace(at, needle.size(), "audio file:");
			agi_doc *doc = agi_doc_load(lowered.c_str(), lowered.size(), "/sandbox/cache/script.ass");
			check(doc != nullptr, "a script with lower-case \"audio file:\" loads");
			if (doc) {
				const char *value = agi_doc_audio_file(doc);
				check(value != nullptr && std::strcmp(value, "tone.wav") == 0,
				      "the property is found case-insensitively (audio file:)");
				agi_doc_free(doc);
			}
		}
	}

	// And a script without one must report that rather than an empty string that looks like
	// a valid-but-unopenable path.
	{
		const std::string text = script_with_audio("");
		// A property with an empty value is a different case from a missing one, so both are
		// built: the first removes the line entirely.
		std::string without;
		for (size_t i = 0; i < text.size();) {
			const size_t end = text.find('\n', i);
			const std::string line = text.substr(i, end == std::string::npos ? std::string::npos
			                                                               : end - i);
			if (line.find("Audio File") == std::string::npos) {
				without += line;
				without += '\n';
			}
			if (end == std::string::npos)
				break;
			i = end + 1;
		}

		agi_doc *doc = agi_doc_load(without.c_str(), without.size(), "/sandbox/cache/script.ass");
		if (doc) {
			check(agi_doc_audio_file(doc) == nullptr, "a script with no Audio File reports none");
			check(agi_doc_audio_candidate_count(doc) == 0, "and yields no candidates");
			agi_doc_free(doc);
		}

		agi_doc *empty = agi_doc_load(text.c_str(), text.size(), "/sandbox/cache/script.ass");
		if (empty) {
			check(agi_doc_audio_candidate_count(empty) == 0,
			      "an empty Audio File value yields no candidates");
			agi_doc_free(empty);
		}
	}

	// -----------------------------------------------------------------------
	// 2. Resolving a bare name against the script's directory
	// -----------------------------------------------------------------------
	{
		const std::string text = script_with_audio("tone.wav");
		agi_doc *doc = agi_doc_load(text.c_str(), text.size(), "/sandbox/cache/script.ass");
		if (doc) {
			const std::vector<std::string> paths = candidates_of(doc);
			for (auto const &path : paths) {
				note("candidate: " + path);
			}
			check(!paths.empty(), "a bare name produces at least one candidate");
			// The order matters: the script's own directory is the case that actually
			// happens, so it must be tried, and the picker's prefixed name is the fallback
			// for a file that arrived through the file chooser.
			check(contains(paths, "/sandbox/cache/tone.wav"),
			      "the name resolves next to the script (/sandbox/cache/tone.wav)");
			check(contains(paths, "/sandbox/cache/in_tone.wav"),
			      "the picker's copied-in name is also tried (in_tone.wav)");
			check(agi_doc_audio_candidate_count(doc) == static_cast<int32_t>(paths.size()),
			      "the advertised count matches what was produced");
			agi_doc_free(doc);
		}
	}

	// A subdirectory in the value must be preserved, not flattened to its base name.
	{
		const std::string text = script_with_audio("audio/tone.wav");
		agi_doc *doc = agi_doc_load(text.c_str(), text.size(), "/sandbox/cache/script.ass");
		if (doc) {
			const std::vector<std::string> paths = candidates_of(doc);
			check(contains(paths, "/sandbox/cache/audio/tone.wav"),
			      "a relative subdirectory is preserved when resolving");
			check(contains(paths, "/sandbox/cache/in_tone.wav"),
			      "the picker fallback uses the base name, not the whole relative path");
			agi_doc_free(doc);
		}
	}

	// -----------------------------------------------------------------------
	// 3. What must NOT become a candidate
	// -----------------------------------------------------------------------
	{
		// A URL is a subtitle-database field.  Treating it as a path produces a candidate
		// that is guaranteed to fail, and worse, hides the real reason from the user.
		agi_doc *doc = agi_doc_load(script_with_audio("http://example.invalid/tone.wav").c_str(),
		                            script_with_audio("http://example.invalid/tone.wav").size(),
		                            "/sandbox/cache/script.ass");
		if (doc) {
			check(agi_doc_audio_candidate_count(doc) == 0, "a URL produces no candidates");
			check(agi_doc_audio_file(doc) != nullptr,
			      "but the property itself is still reported, so the UI can explain why");
			agi_doc_free(doc);
		}
	}

	// Trailing whitespace is common in hand-edited scripts and would otherwise become part
	// of the file name.
	{
		const std::string text = script_with_audio("tone.wav   ");
		agi_doc *doc = agi_doc_load(text.c_str(), text.size(), "/sandbox/cache/script.ass");
		if (doc) {
			const std::vector<std::string> paths = candidates_of(doc);
			check(contains(paths, "/sandbox/cache/tone.wav"),
			      "trailing spaces are trimmed before resolving");
			agi_doc_free(doc);
		}
	}

	// A script that was never saved has no directory, so only the value as written is
	// offered -- and it must not crash on the missing directory.
	{
		const std::string text = script_with_audio("tone.wav");
		agi_doc *doc = agi_doc_load(text.c_str(), text.size(), "");
		if (doc) {
			const std::vector<std::string> paths = candidates_of(doc);
			note("unsaved script produced " + std::to_string(paths.size()) + " candidate(s)");
			check(!paths.empty(), "an unsaved script still offers the value as written");
			check(!contains(paths, "/tone.wav"), "and does not invent a root-relative path");
			agi_doc_free(doc);
		}
	}

	// An absolute path inside the sandbox is usable as written.
	{
		const std::string text = script_with_audio("/data/storage/el2/base/haps/entry/tone.wav");
		agi_doc *doc = agi_doc_load(text.c_str(), text.size(), "/sandbox/cache/script.ass");
		if (doc) {
			const std::vector<std::string> paths = candidates_of(doc);
			check(contains(paths, "/data/storage/el2/base/haps/entry/tone.wav"),
			      "an absolute path is offered as written");
			agi_doc_free(doc);
		}
	}

	// -----------------------------------------------------------------------
	// 4. Degenerate arguments
	// -----------------------------------------------------------------------
	{
		check(agi_doc_audio_file(nullptr) == nullptr, "a null document reports no Audio File");
		check(agi_doc_audio_candidate_count(nullptr) == 0, "a null document yields no candidates");
		const char *buffer[4] = {};
		check(agi_doc_audio_candidates(nullptr, buffer, 4) == 0,
		      "listing candidates for a null document is safe");

		const std::string text = script_with_audio("tone.wav");
		agi_doc *doc = agi_doc_load(text.c_str(), text.size(), "/sandbox/cache/script.ass");
		if (doc) {
			check(agi_doc_audio_candidates(doc, nullptr, 4) == 0,
			      "a null output array is refused");
			check(agi_doc_audio_candidates(doc, buffer, 0) == 0, "a zero capacity is refused");

			// A capacity smaller than the available candidates must fill only what fits,
			// rather than overrunning -- the caller sizes the buffer from the count, but a
			// mismatch must not corrupt memory.
			const char *small[1] = {};
			const int32_t written = agi_doc_audio_candidates(doc, small, 1);
			check(written == 1, "a capacity of one returns exactly one candidate");
			agi_doc_free(doc);
		}
	}

	std::printf("      audio file checks: %d run, %d failed\n", checks, failures);
	return failures;
}
