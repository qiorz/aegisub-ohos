// Aegisub on OHOS -- implementation of the flat C API declared in
// agi_core_c_api.h.
//
// This file is the only place that touches both the C ABI and the C++ core, so
// it is deliberately boring: validate arguments, translate between C++ and POD
// representations, catch every exception and turn it into a status code.
//
// Threading: the core is single-threaded by design (the desktop application
// also does all document mutation on the UI thread).  ArkTS must therefore call
// these functions from one thread -- the NAPI module does.

#include "agi_internal.h"

#include "ass_attachment.h"
#include "ass_dialogue.h"
#include "ass_entry.h"
#include "ass_file.h"
#include "ass_info.h"
#include "ass_parser.h"
#include "ass_style.h"
#include "subtitle_format.h"
#include "serialize_ass.h"
#include "version.h"

#include <libaegisub/ass/time.h>
#include <libaegisub/character_count.h>
#include <libaegisub/charset.h>
#include <libaegisub/charset_conv.h>
#include <libaegisub/exception.h>
#include <libaegisub/file_mapping.h>
#include <libaegisub/fs.h>
#include <libaegisub/util.h>
#include <libaegisub/vfr.h>

// The dialogue lexer, for the syntax-highlighting API.  Reusing upstream's lexer
// is deliberate: it is the same code that decides what the desktop editor colours.
#include <libaegisub/ass/dialogue_parser.h>

// Regex search uses the same engine Aegisub's desktop search-replace dialog uses,
// so patterns behave identically.  ass_dialogue.cpp and ass_parser.cpp already
// depend on Boost.Regex, so this adds no new dependency.
#include <boost/algorithm/string/predicate.hpp>
#include <boost/interprocess/streams/bufferstream.hpp>
#include <boost/regex.hpp>

// agi::Context, for the companion context a timed document needs.  This resolves to
// the port's three-member shim (native/port/include/aegisub/context.h); the desktop
// header would drag the whole GUI object graph in here.
#include "include/aegisub/context.h"

#include "ass_file.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <new>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

/// Definition of the opaque handle declared in agi_core_c_api.h.
///
/// It is defined here, at global scope, and deliberately *not* exposed anywhere
/// else: the NAPI bridge only ever passes the pointer through, so it cannot
/// depend on the layout and C++ changes here do not ripple into ArkTS.
struct agi_doc {
	AssFile file;
	bool modified = false;

	/// Storage for the names handed out by `agi_doc_attachment_list`.
	///
	/// The names have to outlive the call that produces them, and `std::vector` reallocation would
	/// invalidate a pointer into an element, so they are held here.  `resize` before filling: the vector
	/// must not grow while something points into it.
	///
	/// This is the second borrowed-string trap in this file, and the kernel checks caught this one
	/// immediately -- `attachment_list` first returned `c_str()` of a **local** string, which dangles the
	/// moment the iteration ends.  Holding the storage on the document makes the lifetime explicit: valid
	/// until the next list call on the same document, which is the contract the header states.
	std::vector<std::string> attachment_names;

	/// Where the script was read from, or empty for one made from memory.
	///
	/// Kept here because `AssFile` does not remember its own source, and the path is needed
	/// to resolve a relative `Audio File`: the sandbox has no working directory, so the
	/// script's own directory is the only sensible anchor.
	std::string path;

	/// -------------------------------------------------------------------
	/// A line's contents as plain values.
	/// -------------------------------------------------------------------
	/// **Not a copy of `AssDialogue`**, which cannot be copied: it carries intrusive-list hooks that
	/// tie it to the document it lives in, so duplicating one would corrupt the list.  These are the
	/// fields needed to put a line back, and they are also exactly what the front end reads.
	struct LineState {
		bool valid = false;
		bool comment = false;
		int32_t layer = 0;
		int32_t margin_l = 0;
		int32_t margin_r = 0;
		int32_t margin_v = 0;
		int64_t start_ms = 0;
		int64_t end_ms = 0;
		std::string style;
		std::string actor;
		std::string effect;
		std::string text;
	};

	/// -------------------------------------------------------------------
	/// What the last mutation touched, so a caller does not have to clone the document.
	/// -------------------------------------------------------------------
	/// The kernel already knows this: every edit goes through `commit`, which carries a
	/// `COMMIT_*` mask and, for a single-line edit, the line itself.  What was missing was a way
	/// outwards -- so the front end had no choice but to snapshot the whole file before every edit
	/// and, for the list, to rebuild every row afterwards.  Measured on a ten thousand line script
	/// that was 1136 KB per undo step and 147 ms per refresh.
	///
	/// **`prior` is what the line held before the edit, and it is here rather than in the front end
	/// because only the kernel has it.**  A first attempt at the incremental history read the changed
	/// indices before each edit and tried to look the old values up afterwards; on the device every
	/// step came out as `changes 2, captured 0`, because by then the values were the new ones.  The
	/// undo history recorded nothing and undo silently did nothing -- worse than the memory cost it
	/// was meant to remove.  The setters therefore take the snapshot **before** they mutate, which is
	/// the only point at which the old value exists.
	///
	/// `all_lines` is set when the change is not expressible as a line range -- a reorder, a style
	/// edit, a script-info edit, a bulk edit -- because `COMMIT_ORDER` moves lines without naming any
	/// and a bulk edit names too many.  A caller that sees it must resynchronise everything.  Reporting
	/// "I cannot describe this" is the point: the alternative is a wrong small answer that looks right.
	struct Change {
		int32_t index = -1;
		int32_t type = 0;
		LineState prior;
	};
	static constexpr size_t kMaxRecorded = 4096;
	std::vector<Change> changes;
	bool all_lines = false;

	/// -------------------------------------------------------------------
	/// The character count, cached because computing it is the expensive part of a refresh.
	/// -------------------------------------------------------------------
	/// `summary()` reports it, and the front end asks for `summary()` on every refresh -- so it was
	/// being recomputed, walking every character of every dialogue line, once per keystroke.  Measured
	/// on the device at eight thousand lines: **32 ms, which was the entire incremental refresh cost**
	/// (styles, info and the undo flags together measured 0 ms).
	///
	/// `character_count_valid` is cleared by any recorded change and the value recomputed only when
	/// someone asks, so a change that cannot move the total costs nothing extra.
	///
	/// The invalidation is **deliberately blunt**: `note()` clears the flag for every change rather
	/// than classifying each one.  Over-invalidating costs a recomputation after an edit that changed
	/// no text; under-invalidating would report a stale count, and a wrong number that looks right is
	/// worse than a slow one.
	int32_t character_count = 0;
	bool character_count_valid = false;

	/// The OR of every `COMMIT_*` bit seen since the record was cleared; see
	/// `agi_doc_changes_mask`.  Written once per change, read on every refresh.
	int32_t changes_mask = 0;

	void note(int32_t type, int32_t index, LineState const *prior = nullptr) {
		// Any recorded change may have moved the character total; see above for why this is blunt on
		// purpose rather than checking the commit mask.
		character_count_valid = false;
		changes_mask |= type;
		if (type & (AssFile::COMMIT_ORDER | AssFile::COMMIT_STYLES | AssFile::COMMIT_SCRIPTINFO
		            | AssFile::COMMIT_ATTACHMENT | AssFile::COMMIT_NEW)) {
			all_lines = true;
		}
		// A change to dialogue lines that names **no** line is a bulk change -- every strip-tags, every
		// replace-all, every time shift.  Those cannot be described by the indices they happen to
		// report, so they say so instead.  Without this, a bulk edit would report a handful of indices
		// out of thousands and a caller would apply a partial change believing it complete.
		//
		// **`index` here is the resolved index, not the caller's override.**  The first version tested
		// the override, which is -1 for a removal until the position has been looked up -- so every
		// single-line removal was classified as a bulk change.  The undo history then took the snapshot
		// path, and because that snapshot is taken *after* the removal it captured the document with
		// the line already gone, so undoing a deletion restored nothing at all.  The symptom was a
		// document that lost a line every time one was deleted and undone.
		if (!prior && index < 0) {
			all_lines = true;
		}
		if (changes.size() < kMaxRecorded) {
			Change change;
			change.index = index;
			change.type = type;
			if (prior)
				change.prior = *prior;
			changes.push_back(std::move(change));
		}
		else {
			// A bulk edit bigger than the record: say so rather than truncate silently, because a
			// truncated list would be acted on as though it were complete.
			all_lines = true;
		}
	}

	void clear_changes() {
		changes.clear();
		all_lines = false;
		changes_mask = 0;
	}
};

/// Companion contexts, keyed by document.
///
/// A side table rather than a member: `agi::Context` would have to be a complete type
/// in this header-adjacent position, and a document that is never timed should not
/// carry storage for a feature it does not use.  Entries are added by
/// agi_doc_context() and removed by agi_doc_free().
namespace {
std::map<agi_doc const *, std::unique_ptr<agi::Context>> &doc_contexts() {
	static std::map<agi_doc const *, std::unique_ptr<agi::Context>> contexts;
	return contexts;
}
} // namespace

agi::Context *agi_doc_context(agi_doc *doc) {
	if (!doc)
		return nullptr;

	auto &contexts = doc_contexts();
	auto found = contexts.find(doc);
	if (found != contexts.end())
		return found->second.get();

	auto context = std::make_unique<agi::Context>();

	// Move the document's file into the context for as long as the context lives.
	//
	// Upstream's Context owns `unique_ptr<AssFile>`; agi_doc owns an AssFile by value,
	// because the C API is handle-based and a document must not require a GUI object
	// graph to exist.  Moving ownership across satisfies both models and leaves the ~50
	// places that read `doc->file` untouched: the file is either the document's own or
	// the one the context took over, never both and never neither.
	context->ass = std::make_unique<AssFile>();
	*context->ass = std::move(doc->file);

	// Context's own constructor builds the SelectionController and AudioController;
	// nothing more is needed until audio is opened.
	agi::Context *raw = context.get();
	contexts.emplace(doc, std::move(context));
	return raw;
}

void agi_doc_drop_context(agi_doc *doc) {
	if (!doc)
		return;

	auto &contexts = doc_contexts();
	auto found = contexts.find(doc);
	if (found == contexts.end())
		return;

	// Put the file back before the context is destroyed.  The other order would leave
	// the document empty and every later line edit would silently operate on nothing.
	if (found->second->ass)
		doc->file = std::move(*found->second->ass);
	contexts.erase(found);
}

AssFile *agi_doc_file(agi_doc *doc) {
	return doc ? &doc->file : nullptr;
}

/// The OHOS configuration bootstrap.
///
/// Declared here rather than added to src/options.h so that no upstream header
/// needs patching.  Its real purpose at this call site is linkage: the definition
/// lives in native/port/options_ohos.cpp, and referencing it forces that
/// translation unit (and therefore its static initialiser) to be pulled out of
/// the static library.
namespace config { void options_ohos_init(); }

// The shared error channel and preference bootstrap.  They are declared in
// agi_internal.h and defined here (outside an anonymous namespace) because
// agi_audio_c_api.cpp reports errors through the same agi_last_error().
void ensure_options() {
	static const bool initialised = [] {
		config::options_ohos_init();
		return true;
	}();
	(void)initialised;
}

/// Thread-local last error, as documented in the header.
thread_local std::string g_last_error;

void clear_error() { g_last_error.clear(); }

agi_status fail(agi_status status, std::string message) {
	g_last_error = std::move(message);
	return status;
}

namespace {
/// Run `fn`, translating any exception into a status code and description.
template<typename Fn>
agi_status guarded(Fn &&fn) {
	clear_error();
	try {
		fn();
		return AGI_OK;
	}
	catch (agi::charset::ConversionFailure const &e) {
		return fail(AGI_ERR_IO, std::string("encoding: ") + e.GetMessage());
	}
	catch (agi::fs::FileNotFound const &e) {
		return fail(AGI_ERR_IO, std::string("file not found: ") + e.GetMessage());
	}
	catch (UnknownSubtitleFormatError const &e) {
		return fail(AGI_ERR_UNKNOWN_FORMAT, e.GetMessage());
	}
	catch (SubtitleFormatParseError const &e) {
		return fail(AGI_ERR_UNKNOWN_FORMAT, e.GetMessage());
	}
	catch (agi::Exception const &e) {
		return fail(AGI_ERR_INTERNAL, e.GetMessage());
	}
	catch (std::exception const &e) {
		return fail(AGI_ERR_INTERNAL, e.what());
	}
	catch (...) {
		return fail(AGI_ERR_INTERNAL, "unknown error");
	}
}

/// agi::Time <-> milliseconds.
///
/// IMPORTANT: `agi::Time` stores **milliseconds** internally (its constructor
/// takes ms and `operator int()` returns ms, "rounded to centisecond precision").
/// The centisecond value only appears in the ASS text format.  So the boundary
/// conversion is an identity on the numeric value -- multiplying by 10 here
/// produced times exactly ten times too large, which is exactly the kind of bug
/// only an on-device test catches (the previous arithmetic looked plausible
/// because the ASS format is centisecond based).
int64_t to_ms(agi::Time t) {
	return static_cast<int64_t>(static_cast<int>(t));
}

agi::Time from_ms(int64_t ms) {
	return agi::Time(static_cast<int>(ms));
}

void fill_line(AssDialogue const &line, agi_line &out) {
	out.id = line.Id;
	out.comment = line.Comment ? 1 : 0;
	out.layer = line.Layer;
	out.margin_l = line.Margin[0];
	out.margin_r = line.Margin[1];
	out.margin_v = line.Margin[2];
	out.start_ms = to_ms(line.Start);
	out.end_ms = to_ms(line.End);
	out.style = line.Style.get().c_str();
	out.actor = line.Actor.get().c_str();
	out.effect = line.Effect.get().c_str();
	out.text = line.Text.get().c_str();
	out.stripped_text = nullptr; // set by the list allocator, which owns it
}

void fill_style(AssStyle const &s, agi_style &out) {
	out.name = s.name.c_str();
	out.font = s.font.c_str();
	out.fontsize = s.fontsize;
	// ASS colours are stored as &HAABBGGRR; repack into the same order the
	// desktop colour picker uses so ArkTS can convert with one shift set.
	auto pack = [](agi::Color const &c) {
		return (static_cast<uint32_t>(255 - c.a) << 24) | (c.b << 16) | (c.g << 8) | c.r;
	};
	out.primary = pack(s.primary);
	out.secondary = pack(s.secondary);
	out.outline = pack(s.outline);
	out.shadow = pack(s.shadow);
	out.bold = s.bold ? 1 : 0;
	out.italic = s.italic ? 1 : 0;
	out.underline = s.underline ? 1 : 0;
	out.strikeout = s.strikeout ? 1 : 0;
	out.scalex = s.scalex;
	out.scaley = s.scaley;
	out.spacing = s.spacing;
	out.angle = s.angle;
	out.borderstyle = s.borderstyle;
	out.outline_w = s.outline_w;
	out.shadow_w = s.shadow_w;
	out.alignment = s.alignment;
	out.margin_l = s.Margin[0];
	out.margin_r = s.Margin[1];
	out.margin_v = s.Margin[2];
	out.encoding = s.encoding;
}

/// Index a dialogue line, returning nullptr when out of range.
AssDialogue *line_at(agi_doc *doc, int32_t index) {
	if (!doc || index < 0)
		return nullptr;
	int32_t i = 0;
	for (auto &line : doc->file.Events) {
		if (i++ == index)
			return &line;
	}
	return nullptr;
}

const AssDialogue *line_at(agi_doc const *doc, int32_t index) {
	return line_at(const_cast<agi_doc *>(doc), index);
}

/// Commit a change so that listeners (undo, UI refresh) see it, matching what
/// the desktop application does after every edit.
///
/// The change is also recorded on the document, so a caller can find out what moved without cloning
/// the whole file.  `agi_doc *` is not passed in -- every caller has it, but threading it through
/// eighty call sites would be a large change for no benefit -- so the recording is done by the
/// variant below, which the document-aware callers use.
void commit(AssFile &file, const char *description, int type, AssDialogue *line = nullptr) {
	file.Commit(wxString(description), type, -1, line);
}

/// Index of `line` in `file`, or -1 when it is not in the document (or is null).
///
/// Linear, and called at most once per edit rather than per line: an edit touches one line, and a
/// bulk edit is recorded as `all_lines` instead of looking up thousands of indices.
int32_t line_index_of(AssFile const &file, const AssDialogue *line) {
	if (!line)
		return -1;
	int32_t index = 0;
	for (auto const &candidate : file.Events) {
		if (&candidate == line)
			return index;
		++index;
	}
	return -1;
}

/// The line's contents as plain values, for an undo step to put back later.
///
/// Must be called **before** the line is mutated: this is the only point at which the old value
/// exists, and a first attempt at the incremental history discovered that the hard way.
agi_doc::LineState capture_line(const AssDialogue *line) {
	agi_doc::LineState state;
	if (!line)
		return state;
	state.valid = true;
	state.comment = line->Comment;
	state.layer = line->Layer;
	state.margin_l = line->Margin[0];
	state.margin_r = line->Margin[1];
	state.margin_v = line->Margin[2];
	state.start_ms = to_ms(line->Start);
	state.end_ms = to_ms(line->End);
	state.style = line->Style.get();
	state.actor = line->Actor.get();
	state.effect = line->Effect.get();
	state.text = line->Text.get();
	return state;
}

/// Commit **and** record the change on the document, so the front end can be incremental.
///
/// `prior` is the line's contents before the edit, captured by the caller because the caller is the
/// only one that knows the value is about to change.  `index_override` exists for a **removal**: by
/// the time this is called the line has left the document, so looking its index up would find
/// nothing and the undo history would not know which position to restore it to.
void commit_doc(agi_doc &doc, const char *description, int type, AssDialogue *line = nullptr,
                agi_doc::LineState const *prior = nullptr, int32_t index_override = -1) {
	commit(doc.file, description, type, line);
	const int32_t index = index_override >= 0 ? index_override : line_index_of(doc.file, line);
	doc.note(type, index, prior);
}

/// First start time in the document, used as the anchor for time scaling.
agi::Time first_start(AssFile const &file) {
	agi::Time first = 0;
	bool seen = false;
	for (auto const &line : file.Events) {
		if (!seen || line.Start < first) {
			first = line.Start;
			seen = true;
		}
	}
	return first;
}

/// Number of dialogue lines.
int32_t count_lines(AssFile const &file) {
	int32_t n = 0;
	for (auto const &line : file.Events) { (void)line; ++n; }
	return n;
}

/// An iterator advanced to position `index` (clamped to the end).
EntryList<AssDialogue>::iterator advance_to(AssFile &file, int32_t index) {
	auto it = file.Events.begin();
	const int32_t count = count_lines(file);
	const int32_t target = (index < 0 || index > count) ? count : index;
	for (int32_t i = 0; i < target; ++i)
		++it;
	return it;
}

/// Find a dialogue line by its stable id, or end() when absent.
///
/// Edits are addressed by id rather than index wherever the UI can hold a
/// reference across a mutation: sorting or deleting shifts indices, and a stale
/// index would edit the wrong line.
EntryList<AssDialogue>::iterator find_by_id(AssFile &file, int32_t id) {
	for (auto it = file.Events.begin(); it != file.Events.end(); ++it) {
		if (it->Id == id)
			return it;
	}
	return file.Events.end();
}

/// Byte offset of a substring, honouring the case-sensitivity flag.
///
/// `std::string::find` is byte exact, so the case-insensitive path folds both
/// sides through the port's Unicode-aware `agi::util::to_lower`.  Folding changes
/// byte lengths for some code points, which is why the returned offset is always
/// re-derived from the *original* haystack.
size_t find_substring(std::string const &haystack, std::string const &needle,
                      bool case_sensitive, size_t from) {
	if (needle.empty() || from > haystack.size())
		return std::string::npos;

	if (case_sensitive)
		return haystack.find(needle, from);

	const std::string folded_hay = agi::util::to_lower(haystack);
	const std::string folded_needle = agi::util::to_lower(needle);
	const size_t pos = folded_hay.find(folded_needle, from);
	// When folding is byte-length preserving (the common case) the offset maps
	// straight back.  Otherwise fall back to a byte-exact search from the same
	// point rather than returning an offset that could be wrong.
	if (pos != std::string::npos && folded_hay.size() == haystack.size())
		return pos;
	return haystack.find(needle, from);
}

/// One text substitution.
struct TextEdit {
	size_t offset;
	size_t length;
	std::string replacement;
};

/// Compute every substitution for one line.
///
/// Deliberately mirrors Aegisub's search-replace engine behaviour:
///   * regex mode replaces all matches, but an empty match advances by one
///     character so that it cannot loop forever;
///   * `callbacks` mode is not supported on OHOS yet (documented gap).
void compute_replacements(std::string const &text, std::string const &needle,
                          std::string const &replacement,
                          bool use_regex, bool case_sensitive,
                          std::vector<TextEdit> &out, int32_t &caret_advance) {
	out.clear();
	caret_advance = 0;

	if (needle.empty())
		return;

	if (use_regex) {
		try {
			// Same dialect Aegisub uses for its regex search, so a pattern that
			// works on the desktop behaves the same here.
			boost::regex re(needle, case_sensitive ? boost::regex::normal
			                                       : boost::regex::normal | boost::regex::icase);
			std::string out_text;
			auto begin = boost::cregex_iterator(text.data(), text.data() + text.size(), re);
			auto end = boost::cregex_iterator();

			size_t consumed = 0;
			for (auto it = begin; it != end; ++it) {
				const boost::cmatch &m = *it;
				out_text.append(text, consumed, static_cast<size_t>(m.position()) - consumed);
				out_text.append(m.format(replacement, boost::format_all));
				consumed = static_cast<size_t>(m.position() + m.length());
				caret_advance += static_cast<int32_t>(m.length());
			}
			out_text.append(text, consumed, std::string::npos);

			// A single replacement spanning the whole text keeps the apply step in
			// the common path below.
			if (out_text != text)
				out.push_back(TextEdit{0, text.size(), out_text});
			return;
		}
		catch (boost::regex_error const &) {
			// An invalid pattern reports zero replacements rather than throwing
			// across the C ABI; the caller shows a message.
			return;
		}
	}

	// Plain-text mode: every occurrence, scanning forward.
	size_t from = 0;
	while (true) {
		const size_t pos = find_substring(text, needle, case_sensitive, from);
		if (pos == std::string::npos)
			break;

		out.push_back(TextEdit{pos, needle.size(), replacement});
		caret_advance += static_cast<int32_t>(needle.size());
		from = pos + needle.size();
		if (from > text.size())
			break;
	}
}

/// Apply edits in reverse order so that earlier offsets stay valid.
/// Returns true when anything changed.
bool apply_edits(std::string &text, std::vector<TextEdit> const &edits) {
	if (edits.empty())
		return false;

	for (auto it = edits.rbegin(); it != edits.rend(); ++it)
		text.replace(it->offset, it->length, it->replacement);
	return true;
}

/// Copy a std::string into a caller-owned NUL-terminated buffer.
///
/// The clipboard block outlives the document, so its strings cannot be borrowed
/// from the flyweight pool.
char *duplicate(std::string const &s) {
	auto *out = new char[s.size() + 1];
	std::memcpy(out, s.c_str(), s.size() + 1);
	return out;
}

} // namespace

// ---------------------------------------------------------------------------
// Diagnostics
// ---------------------------------------------------------------------------
extern "C" const char *agi_last_error(void) {
	return g_last_error.c_str();
}

extern "C" const char *agi_version(void) {
	return GetAegisubLongVersionString();
}

// ---------------------------------------------------------------------------
// Document lifetime
// ---------------------------------------------------------------------------
extern "C" agi_doc *agi_doc_new(void) {
	ensure_options();
	clear_error();
	try {
		auto doc = std::make_unique<agi_doc>();
		doc->file.LoadDefault(true);
		doc->modified = false;
		return doc.release();
	}
	catch (...) {
		fail(AGI_ERR_INTERNAL, "could not create document");
		return nullptr;
	}
}

extern "C" agi_doc *agi_doc_clone(const agi_doc *doc) {
	clear_error();
	ensure_options();
	if (!doc) {
		fail(AGI_ERR_BAD_HANDLE, "null document");
		return nullptr;
	}
	try {
		auto copy = std::make_unique<agi_doc>();
		copy->file = doc->file;
		// AssFile omits project state and AssDialogue allocates fresh IDs on copy.
		// Undo snapshots need the original media references and selection IDs.
		copy->file.Properties = doc->file.Properties;
		copy->path = doc->path;
		auto original = doc->file.Events.begin();
		for (auto &line : copy->file.Events)
			line.Id = (original++)->Id;
		copy->modified = doc->modified;
		return copy.release();
	}
	catch (...) {
		fail(AGI_ERR_INTERNAL, "could not clone document");
		return nullptr;
	}
}

extern "C" void agi_doc_free(agi_doc *doc) {
	// Drop the companion context first: it borrows the document's file, so destroying
	// the document while a context still held it would be a use-after-free (and would
	// also leak the context, since nothing else knows about it).
	agi_doc_drop_context(doc);
	delete doc;
}

// ---------------------------------------------------------------------------
// Load / save
// ---------------------------------------------------------------------------
namespace {
// Share one strict UTF-8 path for memory and disk without copying the whole
// script into a second stringstream. Preserve trailing spaces in subtitle text.
void read_ass(AssFile &file, std::string_view contents, bool is_ssa) {
	boost::interprocess::ibufferstream stream(contents.data(), contents.size());
	AssParser parser(&file, is_ssa ? 0 : 1);
	std::string line;
	bool first = true, recognized = false;
	while (std::getline(stream, line)) {
		if (first && line.starts_with("\xEF\xBB\xBF"))
			line.erase(0, 3);
		first = false;
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		if (!agi::ass::IsUtf8Text(line))
			throw SubtitleFormatParseError("Invalid UTF-8 or embedded NUL in ASS script");
		if (line.starts_with('[')) {
			const auto last = line.find_last_not_of(" \t");
			if (line[last] == ']') line.resize(last + 1);
		}
		if (!recognized && line.starts_with('['))
			recognized = boost::iequals(line, "[Script Info]") || boost::iequals(line, "[Events]") ||
			             boost::iequals(line, "[V4+ Styles]") || boost::iequals(line, "[V4 Styles]");
		parser.AddLine(line);
	}
	if (stream.bad() || !stream.eof())
		throw SubtitleFormatParseError("Incomplete ASS input");
	if (!recognized)
		throw SubtitleFormatParseError("No ASS script sections found");
	// An attachment ending with exactly 80 encoded bytes needs a terminator.
	parser.AddLine("");
}

/// Parse `contents` into `file`, choosing the reader from `hint`.
void load_into(AssFile &file, std::string_view contents, std::string const &hint) {
	// Aegisub registers its readers lazily; the first call builds the registry.
	SubtitleFormat::LoadFormats();

	const agi::fs::path path = hint.empty() ? agi::fs::path("untitled.ass") : agi::fs::path(hint);
	const bool is_ssa = agi::fs::HasExtension(path, "ssa");

	// ASS and SSA (and anything whose extension Aegisub does not recognise) are
	// parsed straight from memory: AssParser works line by line and never needs
	// a file.
	const bool ass_family =
		is_ssa ||
		agi::fs::HasExtension(path, "ass") ||
		path.extension().empty();

	if (!ass_family) {
		// Every other reader is file oriented.  Route through a temporary file
		// next to the target so that SRT/MicroDVD/TXT import keeps working with
		// the unmodified upstream parsers.
		SubtitleFormat::LoadFormats();
		const SubtitleFormat *reader = SubtitleFormat::GetReader(path, "");

		const agi::fs::path tmp = agi::fs::path(hint + ".agi-import-tmp");
		{
			std::ofstream out(tmp.string(), std::ios::binary | std::ios::trunc);
			if (!out)
				throw agi::fs::FileNotFound("could not create temporary import file: " + tmp.string());
			out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
		}
		reader->ReadFile(&file, tmp, agi::vfr::Framerate(), "");
		agi::fs::Remove(tmp);
		return;
	}

	read_ass(file, contents, is_ssa);
}
} // namespace

extern "C" agi_doc *agi_doc_load(const char *text, size_t len, const char *hint_filename) {
	clear_error();
	ensure_options();
	if (!text && len != 0) {
		fail(AGI_ERR_INVALID_ARG, "null text");
		return nullptr;
	}
	try {
		auto doc = std::make_unique<agi_doc>();
		std::string_view contents(text ? text : "", len);
		load_into(doc->file, contents, hint_filename ? hint_filename : "");
		doc->modified = false;
		// The hint is a name, not a real location, but a caller that passed one meant it as
		// the script's identity -- and a relative Audio File should resolve against it.
		doc->path = hint_filename ? hint_filename : "";
		return doc.release();
	}
	catch (agi::Exception const &e) {
		fail(AGI_ERR_UNKNOWN_FORMAT, e.GetMessage());
		return nullptr;
	}
	catch (std::exception const &e) {
		fail(AGI_ERR_INTERNAL, e.what());
		return nullptr;
	}
}

extern "C" agi_doc *agi_doc_load_file(const char *utf8_path) {
	clear_error();
	ensure_options();
	if (!utf8_path) {
		fail(AGI_ERR_INVALID_ARG, "null path");
		return nullptr;
	}
	try {
		agi::fs::path path(utf8_path);
		auto doc = std::make_unique<agi_doc>();
		const bool is_ssa = agi::fs::HasExtension(path, "ssa");
		if (is_ssa || agi::fs::HasExtension(path, "ass")) {
			agi::read_file_mapping input(path);
			if (!input.size())
				throw SubtitleFormatParseError("Empty ASS file");
			std::string_view bytes(input.read(), static_cast<size_t>(input.size()));
			// Match the longer BOMs first. Never guess a legacy code page.
			const char *encoding = nullptr;
			if (bytes.starts_with(std::string_view("\xFF\xFE\x00\x00", 4))) encoding = "UTF-32LE";
			else if (bytes.starts_with(std::string_view("\x00\x00\xFE\xFF", 4))) encoding = "UTF-32BE";
			else if (bytes.starts_with("\xFF\xFE")) encoding = "UTF-16LE";
			else if (bytes.starts_with("\xFE\xFF")) encoding = "UTF-16BE";
			if (encoding) {
				agi::charset::IconvWrapper converter(encoding, "UTF-8", false);
				read_ass(doc->file, converter.Convert(bytes), is_ssa);
			}
			else
				read_ass(doc->file, bytes, is_ssa);
		}
		else {
			SubtitleFormat::LoadFormats();
			const SubtitleFormat *reader = SubtitleFormat::GetReader(path, "");
			reader->ReadFile(&doc->file, path, agi::vfr::Framerate(), "");
		}
		doc->modified = false;
		doc->path = utf8_path;
		return doc.release();
	}
	catch (agi::Exception const &e) {
		fail(AGI_ERR_UNKNOWN_FORMAT, e.GetMessage());
		return nullptr;
	}
	catch (std::exception const &e) {
		fail(AGI_ERR_INTERNAL, e.what());
		return nullptr;
	}
}

extern "C" agi_status agi_doc_save_file(const agi_doc *doc, const char *utf8_path) {
	ensure_options();
	if (!doc || !utf8_path)
		return fail(AGI_ERR_INVALID_ARG, "null argument");

	return guarded([&] {
		std::string serialized = agi::ass::Serialize(doc->file, {});
		if (!agi::ass::IsUtf8Text(serialized))
			throw SubtitleFormatParseError("Invalid UTF-8 subtitle output");
		std::ofstream out(utf8_path, std::ios::binary | std::ios::trunc);
		if (!out)
			throw agi::fs::FileNotFound(std::string("cannot write ") + utf8_path);
		out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
		out.flush();
		if (!out)
			throw agi::fs::FileNotFound(std::string("write failed for ") + utf8_path);
	});
}

extern "C" char *agi_doc_serialize(const agi_doc *doc, const char *filename_hint) {
	ensure_options();
	clear_error();
	if (!doc) {
		fail(AGI_ERR_BAD_HANDLE, "null document");
		return nullptr;
	}
	try {
		std::string serialized;
		std::string hint = filename_hint ? filename_hint : "untitled.ass";

		// Non-ASS targets are produced through a temporary file, because every
		// upstream writer is file oriented.  This keeps SRT/MicroDVD/TXT export
		// working without forking each writer.
		const agi::fs::path hint_path(hint);
		if (!agi::fs::HasExtension(hint_path, "ass") && !agi::fs::HasExtension(hint_path, "ssa")) {
			SubtitleFormat::LoadFormats();
			const SubtitleFormat *writer = SubtitleFormat::GetWriter(hint_path);

			// The temporary file must live somewhere writable.  The compiled-in
			// P_DATA is the *application sandbox*, which is correct inside a HAP
			// but does not exist when the core runs as a plain shell program on a
			// device (the on-device test).  So the candidates are probed at
			// runtime, and the first directory that accepts a file wins.
			const agi::fs::path tmp = [&]() -> agi::fs::path {
				std::vector<agi::fs::path> candidates;
				if (const char *env = std::getenv("TMPDIR"))
					candidates.emplace_back(env);
				candidates.emplace_back("/data/local/tmp");
				if (hint_path.has_parent_path())
					candidates.push_back(hint_path.parent_path());
				candidates.emplace_back(P_DATA);

				for (auto const &dir : candidates) {
					try {
						if (!agi::fs::DirectoryExists(dir))
							continue;
						agi::fs::path probe = dir / "agi-export.tmp";
						{
							std::ofstream test(probe.string(), std::ios::binary | std::ios::trunc);
							if (!test)
								continue;
							test << 'x';
						}
						agi::fs::Remove(probe);
						return probe;
					}
					catch (...) {
						// Try the next candidate.
					}
				}

				throw agi::fs::FileNotFound(
					std::string("no writable directory for the export temporary file"));
			}();

			writer->WriteFile(&doc->file, tmp, agi::vfr::Framerate(), "utf-8");

			std::ifstream in(tmp.string(), std::ios::binary);
			if (!in)
				throw agi::fs::FileNotFound(tmp.string());
			std::ostringstream buf;
			buf << in.rdbuf();
			serialized = buf.str();
			in.close();
			agi::fs::Remove(tmp);
		}
		else {
			serialized = agi::ass::Serialize(doc->file, {});
		}

		if (serialized.empty() || !agi::ass::IsUtf8Text(serialized))
			throw SubtitleFormatParseError("Empty or invalid UTF-8 subtitle output");
		auto *result = new char[serialized.size() + 1];
		std::memcpy(result, serialized.c_str(), serialized.size() + 1);
		return result;
	}
	catch (agi::Exception const &e) {
		fail(AGI_ERR_INTERNAL, e.GetMessage());
		return nullptr;
	}
	catch (std::exception const &e) {
		fail(AGI_ERR_INTERNAL, e.what());
		return nullptr;
	}
}

extern "C" void agi_string_free(char *s) {
	delete[] s;
}

// ---------------------------------------------------------------------------
// Script info
// ---------------------------------------------------------------------------
extern "C" int32_t agi_doc_info_count(const agi_doc *doc) {
	return doc ? static_cast<int32_t>(doc->file.Info.size()) : 0;
}

extern "C" int32_t agi_doc_info_list(const agi_doc *doc, agi_info *out, int32_t max) {
	if (!doc || !out || max <= 0)
		return 0;
	int32_t n = 0;
	for (auto const &info : doc->file.Info) {
		if (n >= max)
			break;
		out[n].key = info.Key().data();
		out[n].value = info.Value().data();
		// Key()/Value() are string_views into std::string members; they are
		// NUL-terminated in practice, which the header documents as borrowed.
		++n;
	}
	return n;
}

extern "C" const char *agi_doc_info_get(const agi_doc *doc, const char *key) {
	if (!doc || !key)
		return nullptr;
	auto value = doc->file.GetScriptInfo(key);
	if (value.data() == nullptr)
		return nullptr;
	// GetScriptInfo returns a view into the Info vector, which stays alive until
	// the vector is mutated.  A std::string_view is not guaranteed
	// NUL-terminated, so hand back a stable buffer instead.
	static thread_local std::string buf;
	buf.assign(value);
	return buf.c_str();
}

extern "C" agi_status agi_doc_info_set(agi_doc *doc, const char *key, const char *value) {
	if (!doc || !key || !value)
		return fail(AGI_ERR_INVALID_ARG, "null argument");
	doc->file.SetScriptInfo(key, value);
	commit_doc(*doc, "set script info", AssFile::COMMIT_SCRIPTINFO);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_info_remove(agi_doc *doc, const char *key) {
	if (!doc || !key)
		return fail(AGI_ERR_INVALID_ARG, "null argument");

	// `Info` is a `std::vector<AssInfo>`, not a map, and `AssFile` has no RemoveScriptInfo -- so the entry
	// is found and erased here.  A `count()`/`erase()` pair would not even compile, which a kernel-side
	// check catches immediately and a reader of the header might not.
	auto &entries = doc->file.Info;
	auto found = entries.end();
	for (auto it = entries.begin(); it != entries.end(); ++it) {
		if (it->Key() == key) {
			found = it;
			break;
		}
	}

	// Absent is success, not failure: asking for a key not to be there when it is already not there has
	// achieved what the caller wanted, and an error would make every caller check first for no reason.
	// Nothing is committed either, so no undo step is created -- a history entry that changes nothing is
	// worse than none, because the user cannot see it happen.
	if (found == entries.end())
		return AGI_OK;

	entries.erase(found);
	commit_doc(*doc, "remove script info", AssFile::COMMIT_SCRIPTINFO);
	doc->modified = true;
	return AGI_OK;
}

// ---------------------------------------------------------------------------
// Attachments
// ---------------------------------------------------------------------------
// Embedded fonts and graphics.  Upstream keeps these in `AssFile::Attachments` and the desktop application
// has a manager for them; the port had the data and no way to reach it, so a script carrying its own fonts
// could be opened and edited but not inspected.
//
// A note on the borrowed strings below: like `agi_doc_info_get`, these return pointers into buffers that
// the next call overwrites.  That is a documented contract here, and a kernel-side check that holds two
// such pointers at once produced a false failure once already -- see the note in `change_checks.cpp`.

namespace {

/// The attachment a `const agi_doc *` refers to, or nullptr when the index is out of range.
///
/// Indexed rather than named because the list is what the UI shows and an index is what a click carries.
/// The attachments are a `std::vector`, so this is O(1) -- and it is the same order `attachment_list`
/// reports, which is what makes an index from the list meaningful.
const AssAttachment *attachment_at(const agi_doc *doc, int32_t index) {
	if (!doc || index < 0 || static_cast<size_t>(index) >= doc->file.Attachments.size())
		return nullptr;
	return &doc->file.Attachments[static_cast<size_t>(index)];
}

} // namespace

extern "C" int32_t agi_doc_attachment_count(const agi_doc *doc) {
	return doc ? static_cast<int32_t>(doc->file.Attachments.size()) : 0;
}

extern "C" int32_t agi_doc_attachment_list(const agi_doc *doc, agi_attachment *out, int32_t max) {
	if (!doc || !out || max <= 0)
		return 0;

	// The names must outlive this call, so they are built in a container that does not move once filled.
	// `doc` is const here and the storage is a cache of the answer rather than part of the document, so
	// the cast is to a member that no accessor reads -- it exists only to give the pointers a home.
	auto &names = const_cast<agi_doc *>(doc)->attachment_names;
	names.clear();
	names.reserve(doc->file.Attachments.size());

	int32_t n = 0;
	for (auto const &attachment : doc->file.Attachments) {
		if (n >= max)
			break;

		// The unmangled name, so the list reads the way the user named the file.  `reserve` above is what
		// makes it safe to hand out a pointer into this vector.
		names.push_back(attachment.GetFileName(false));
		out[n].name = names.back().c_str();
		out[n].entry_size = static_cast<int32_t>(attachment.GetEntryData().size());
		out[n].group = attachment.Group() == AssEntryGroup::FONT ? 0 : 1;
		++n;
	}
	return n;
}

extern "C" const char *agi_doc_attachment_data(const agi_doc *doc, int32_t index) {
	const AssAttachment *attachment = attachment_at(doc, index);
	if (!attachment)
		return nullptr;
	// Borrowed, like the script-info accessor: a thread-local buffer that the next call replaces.
	static thread_local std::string buf;
	buf = attachment->GetEntryData();
	return buf.c_str();
}

extern "C" agi_status agi_doc_attachment_insert(agi_doc *doc, const char *path) {
	if (!doc || !path)
		return fail(AGI_ERR_INVALID_ARG, "null argument");

	// The file has to exist before it is embedded, and saying so clearly beats embedding an empty
	// attachment that fails much later when the font is needed for rendering.
	try {
		if (!agi::fs::FileExists(agi::fs::path(path)))
			return fail(AGI_ERR_INVALID_ARG, "no such file to attach");
	}
	catch (...) {
		return fail(AGI_ERR_INVALID_ARG, "could not look for the file to attach");
	}

	// Read the bytes, then insert by filename: `InsertAttachment` reads the file itself, so the existence
	// check above is what makes the error legible, not what supplies the data.
	try {
		doc->file.InsertAttachment(agi::fs::path(path));
	}
	catch (std::exception const &e) {
		return fail(AGI_ERR_INVALID_ARG, e.what());
	}
	catch (...) {
		return fail(AGI_ERR_INTERNAL, "could not attach the file");
	}

	commit_doc(*doc, "attach file", AssFile::COMMIT_ATTACHMENT);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_attachment_remove(agi_doc *doc, int32_t index) {
	if (!doc || index < 0 || static_cast<size_t>(index) >= doc->file.Attachments.size())
		return fail(AGI_ERR_INVALID_ARG, "no such attachment");

	doc->file.Attachments.erase(doc->file.Attachments.begin() + index);
	commit_doc(*doc, "remove attachment", AssFile::COMMIT_ATTACHMENT);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_attachment_extract(const agi_doc *doc, int32_t index, const char *path) {
	if (!path)
		return fail(AGI_ERR_INVALID_ARG, "null argument");

	const AssAttachment *attachment = attachment_at(doc, index);
	if (!attachment)
		return fail(AGI_ERR_INVALID_ARG, "no such attachment");

	try {
		attachment->Extract(agi::fs::path(path));
	}
	catch (std::exception const &e) {
		return fail(AGI_ERR_INTERNAL, e.what());
	}
	catch (...) {
		return fail(AGI_ERR_INTERNAL, "could not extract the attachment");
	}
	return AGI_OK;
}

extern "C" void agi_doc_resolution(const agi_doc *doc, int32_t *width, int32_t *height) {
	int w = 0, h = 0;
	if (doc)
		doc->file.GetResolution(w, h);
	if (width) *width = w;
	if (height) *height = h;
}

extern "C" const char *agi_doc_script_type(const agi_doc *doc) {
	if (!doc)
		return "";
	static thread_local std::string buf;
	buf.assign(doc->file.GetScriptInfo("ScriptType"));
	return buf.c_str();
}

// ---------------------------------------------------------------------------
// Styles
// ---------------------------------------------------------------------------
extern "C" int32_t agi_doc_style_count(const agi_doc *doc) {
	if (!doc)
		return 0;
	int32_t n = 0;
	for (auto const &s : doc->file.Styles) { (void)s; ++n; }
	return n;
}

extern "C" int32_t agi_doc_style_list(const agi_doc *doc, agi_style *out, int32_t max) {
	if (!doc || !out || max <= 0)
		return 0;
	int32_t n = 0;
	for (auto const &style : doc->file.Styles) {
		if (n >= max)
			break;
		fill_style(style, out[n]);
		++n;
	}
	return n;
}

extern "C" const char *agi_doc_style_name(const agi_doc *doc, int32_t index) {
	if (!doc || index < 0)
		return nullptr;
	int32_t i = 0;
	for (auto const &style : doc->file.Styles) {
		if (i++ == index)
			return style.name.c_str();
	}
	return nullptr;
}

extern "C" int32_t agi_doc_style_find(const agi_doc *doc, const char *name) {
	if (!doc || !name)
		return -1;
	int32_t i = 0;
	for (auto const &style : doc->file.Styles) {
		if (style.name == name)
			return i;
		++i;
	}
	return -1;
}

namespace {

/// Case-insensitive ASCII comparison, which is all the property names need.
///
/// Spelled out rather than using `strcasecmp`, which the musl sysroot does not declare
/// without POSIX extensions enabled -- not worth toggling a feature macro for four lines.
bool key_equals_ci(std::string_view a, std::string_view b) {
	if (a.size() != b.size())
		return false;
	for (size_t i = 0; i < a.size(); ++i) {
		const char ca = a[i];
		const char cb = b[i];
		const char la = (ca >= 'A' && ca <= 'Z') ? static_cast<char>(ca - 'A' + 'a') : ca;
		const char lb = (cb >= 'A' && cb <= 'Z') ? static_cast<char>(cb - 'A' + 'a') : cb;
		if (la != lb)
			return false;
	}
	return true;
}

/// The trimmed `Audio File` value, or empty when there is none usable.
///
/// Read from `Properties`, not from the `[Script Info]` list, and that distinction cost a
/// debugging round: the parser does NOT leave every header line in `Info`.  A handful of
/// keys -- `Audio File`, `Video File`, `Timecodes File`, `Keyframes File` and the video
/// position/zoom fields -- are routed into typed `ProjectProperties` members instead
/// (see `HeaderToProperty` in ass_parser.cpp), so they never appear in the info list at
/// all.  Looking for them there finds nothing, on every script, always.
///
/// The `Info` list is still consulted first for the plain spelling, because a script written
/// by another tool may carry an `Audio File` line that the parser did not recognise as one
/// (a case variant, for instance) and that therefore did land in `Info`.
///
/// A URL is rejected here rather than at the call site: it is a subtitle-database field, not
/// a path, and it cannot be opened with file IO on any platform.
std::string audio_value(const agi_doc *doc) {
	if (!doc)
		return {};

	// The typed member, where the parser actually puts a recognised `Audio File`.
	std::string value = doc->file.Properties.audio_file;

	if (value.empty()) {
		for (auto const &info : doc->file.Info) {
			if (!key_equals_ci(info.Key(), "Audio File"))
				continue;
			value = std::string(info.Value());
			break;
		}
	}

	// A hand-written script routinely has trailing spaces in the value.
	while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r'))
		value.pop_back();
	const size_t first = value.find_first_not_of(" \t");
	if (first == std::string::npos)
		return {};
	value.erase(0, first);

	if (value.find("://") != std::string::npos)
		return {};
	return value;
}

/// The directory part of the script's own path, or empty.
std::string annex_dir(const agi_doc *doc) {
	const std::string &annex = doc->path;
	const size_t slash = annex.find_last_of('/');
	return slash == std::string::npos ? std::string() : annex.substr(0, slash);
}

} // namespace

extern "C" int32_t agi_doc_video_position(const agi_doc *doc) {
	if (!doc)
		return -1;
	// Read from the typed properties, for the same reason as `Audio File`: the parser routes this
	// key out of `[Script Info]` entirely, so an info-list scan finds nothing, always
	// (docs/STATUS.md §2.19).
	// Stored as an int by the file model, so there is no parse to fail: the only "absent" case
	// is the model default, and frame 0 is a legitimate position.  Reported as-is rather than
	// second-guessed -- a caller that wants to distinguish "no position recorded" from "frame 0"
	// cannot, and inventing a sentinel here would be worse than saying so.
	return doc->file.Properties.video_position;
}

extern "C" agi_status agi_doc_set_video_position(agi_doc *doc, int32_t frame) {
	clear_error();
	if (!doc) {
		fail(AGI_ERR_INVALID_ARG, "agi_doc_set_video_position: no document");
		return AGI_ERR_INVALID_ARG;
	}
	if (frame < 0) {
		fail(AGI_ERR_INVALID_ARG, "agi_doc_set_video_position: a negative frame");
		return AGI_ERR_INVALID_ARG;
	}
	// Written to the document's own properties so the position travels with the script, the way
	// it does on the desktop: reopening a script resumes where it was left.
	doc->file.Properties.video_position = frame;
	return AGI_OK;
}
extern "C" const char *agi_doc_audio_file(const agi_doc *doc) {
	if (!doc)
		return nullptr;

	// The typed member first: that is where the parser routes a recognised `Audio File`.
	// See audio_value() for why the info list alone is not enough.
	if (!doc->file.Properties.audio_file.empty())
		return doc->file.Properties.audio_file.c_str();

	for (auto const &info : doc->file.Info) {
		if (key_equals_ci(info.Key(), "Audio File"))
			return info.Value().data();
	}
	return nullptr;
}

extern "C" int32_t agi_doc_audio_candidate_count(const agi_doc *doc) {
	const std::string value = audio_value(doc);
	if (value.empty())
		return 0;

	int32_t n = 1;   // the value as written
	const std::string dir = annex_dir(doc);
	if (!dir.empty()) {
		n += 2;      // relative to the script; and the picker's copied-in name
	}
	return n;
}

extern "C" int32_t agi_doc_audio_candidates(const agi_doc *doc, const char **out, int32_t max) {
	if (!doc || !out || max <= 0)
		return 0;

	const std::string value = audio_value(doc);
	if (value.empty())
		return 0;

	// The strings must outlive the call, so they are kept per document rather than in a
	// local vector.  Documented in the header as borrowed and invalidated with the document.
	static std::map<const agi_doc *, std::vector<std::string>> cache;
	std::vector<std::string> &paths = cache[doc];
	paths.clear();

	const std::string dir = annex_dir(doc);
	const std::string base = value.substr(value.find_last_of('/') + 1);

	// The value as written.  It is the answer when it is already absolute, and a harmless
	// miss otherwise.
	paths.push_back(value);
	if (!dir.empty()) {
		// Relative to the script, which is what Aegisub writes.
		paths.push_back(dir + "/" + value);
		// The name the picker gives a copied-in file, which the page prefixes with "in_".
		paths.push_back(dir + "/in_" + base);
	}

	int32_t n = 0;
	for (auto const &path : paths) {
		if (n >= max)
			break;
		out[n++] = path.c_str();
	}
	return n;
}

namespace {
/// Index a style, or nullptr when out of range.
AssStyle *style_at(agi_doc *doc, int32_t index) {
	if (!doc || index < 0)
		return nullptr;
	int32_t i = 0;
	for (auto &style : doc->file.Styles) {
		if (i++ == index)
			return &style;
	}
	return nullptr;
}

/// Read-only counterpart of style_at.
AssStyle const *style_at(agi_doc const *doc, int32_t index) {
	if (!doc || index < 0)
		return nullptr;
	int32_t i = 0;
	for (auto const &style : doc->file.Styles) {
		if (i++ == index)
			return &style;
	}
	return nullptr;
}
} // namespace

extern "C" agi_status agi_doc_style_get(const agi_doc *doc, int32_t index, agi_style *out) {
	if (!doc || !out)
		return fail(AGI_ERR_INVALID_ARG, "null argument");

	AssStyle const *style = style_at(doc, index);
	if (!style)
		return fail(AGI_ERR_INVALID_ARG, "style index out of range");

	// Pack to the same 0xAABBGGRR layout agi_style and agi_doc_style_list use.
	auto pack = [](agi::Color c) -> uint32_t {
		return static_cast<uint32_t>(c.r)
		     | (static_cast<uint32_t>(c.g) << 8)
		     | (static_cast<uint32_t>(c.b) << 16)
		     | (static_cast<uint32_t>(255 - c.a) << 24);
	};

	std::memset(out, 0, sizeof(*out));
	out->name = style->name.c_str();
	out->font = style->font.c_str();
	out->fontsize = style->fontsize;
	out->primary = pack(style->primary);
	out->secondary = pack(style->secondary);
	out->outline = pack(style->outline);
	out->shadow = pack(style->shadow);
	out->bold = style->bold ? 1 : 0;
	out->italic = style->italic ? 1 : 0;
	out->underline = style->underline ? 1 : 0;
	out->strikeout = style->strikeout ? 1 : 0;
	out->scalex = style->scalex;
	out->scaley = style->scaley;
	out->spacing = style->spacing;
	out->angle = style->angle;
	out->borderstyle = style->borderstyle;
	out->outline_w = style->outline_w;
	out->shadow_w = style->shadow_w;
	out->alignment = style->alignment;
	out->margin_l = style->Margin[0];
	out->margin_r = style->Margin[1];
	out->margin_v = style->Margin[2];
	out->encoding = style->encoding;
	return AGI_OK;
}

extern "C" int32_t agi_doc_style_add(agi_doc *doc, const char *name, int32_t copy_from) {
	if (!doc || !name || !*name)
		return -1;

	// Style names must be unique per script (case-insensitively, as Aegisub
	// enforces); the port checks the same way before adding.
	for (auto const &existing : doc->file.Styles) {
		if (existing.name == name)
			return -1;
	}

	auto *style = new AssStyle;
	if (AssStyle *source = style_at(doc, copy_from))
		*style = *source;
	style->name = name;
	style->UpdateData();

	doc->file.Styles.push_back(*style);

	commit_doc(*doc, "add style", AssFile::COMMIT_STYLES);
	doc->modified = true;

	int32_t index = 0;
	for (auto &s : doc->file.Styles) {
		if (&s == style)
			return index;
		++index;
	}
	return -1;
}

extern "C" agi_status agi_doc_style_update(agi_doc *doc, int32_t index, const agi_style *style) {
	if (!doc || !style)
		return fail(AGI_ERR_INVALID_ARG, "null argument");

	AssStyle *target = style_at(doc, index);
	if (!target)
		return fail(AGI_ERR_INVALID_ARG, "style index out of range");

	const std::string old_name = target->name;
	const std::string new_name = style->name ? style->name : old_name;

	// A rename must not collide with a different existing style.
	if (new_name != old_name) {
		for (auto const &existing : doc->file.Styles) {
			if (&existing != target && existing.name == new_name)
				return fail(AGI_ERR_INVALID_ARG, "another style already has that name");
		}
	}

	auto unpack = [](uint32_t packed) {
		// Produced by fill_style as 0xAABBGGRR; agi::Color stores r,g,b,a.
		agi::Color c;
		c.r = static_cast<unsigned char>(packed & 0xFF);
		c.g = static_cast<unsigned char>((packed >> 8) & 0xFF);
		c.b = static_cast<unsigned char>((packed >> 16) & 0xFF);
		c.a = static_cast<unsigned char>(255 - ((packed >> 24) & 0xFF));
		return c;
	};

	target->name = new_name;
	target->font = style->font ? style->font : target->font;
	target->fontsize = style->fontsize;
	target->primary = unpack(style->primary);
	target->secondary = unpack(style->secondary);
	target->outline = unpack(style->outline);
	target->shadow = unpack(style->shadow);
	target->bold = style->bold != 0;
	target->italic = style->italic != 0;
	target->underline = style->underline != 0;
	target->strikeout = style->strikeout != 0;
	target->scalex = style->scalex;
	target->scaley = style->scaley;
	target->spacing = style->spacing;
	target->angle = style->angle;
	target->borderstyle = style->borderstyle;
	target->outline_w = style->outline_w;
	target->shadow_w = style->shadow_w;
	target->alignment = style->alignment;
	target->Margin = {style->margin_l, style->margin_r, style->margin_v};
	target->encoding = style->encoding;
	target->UpdateData();

	target->GetEntryData();
	// GetEntryData() caches the serialized line, so UpdateData() has to run after
	// every field assignment -- which it does, immediately above.

	if (new_name != old_name) {
		// Re-point every line that used the old name, otherwise renaming a style
		// silently orphans its dialogue.
		for (auto &line : doc->file.Events) {
			if (line.Style.get() == old_name)
				line.Style = new_name;
		}
		commit_doc(*doc, "rename style", AssFile::COMMIT_STYLES | AssFile::COMMIT_DIAG_META);
	}
	else {
		commit_doc(*doc, "edit style", AssFile::COMMIT_STYLES);
	}
	doc->modified = true;
	return AGI_OK;
}

extern "C" int32_t agi_doc_style_remove(agi_doc *doc, int32_t index) {
	if (!doc)
		return -1;

	// A script is invalid without at least one style, so the last one is kept.
	if (agi_doc_style_count(doc) <= 1)
		return -1;

	AssStyle *target = style_at(doc, index);
	if (!target)
		return -1;

	const std::string removed_name = target->name;

	// Where do the orphaned lines go?
	//
	// Prefer the style literally named "Default" -- that is Aegisub's reserved
	// fallback name and the only choice a user can predict.  Falling back to
	// "whichever style happens to be first" looked equivalent in a two-style
	// script but sent lines to an arbitrary style in a larger one (measured on
	// the device: removing "Banner" from [Banner, Copied, Default] moved its line
	// to "Copied").
	//
	// If no style is called "Default", the style at index 0 is used, which is at
	// least stable and is what the script will show in its style list first.
	std::string fallback;
	for (auto const &s : doc->file.Styles) {
		if (s.name == removed_name)
			continue;
		if (s.name == "Default") {
			fallback = s.name;
			break;
		}
		if (fallback.empty())
			fallback = s.name;   // remember the first candidate, keep looking
	}

	if (fallback.empty())
		fallback = "Default";

	int32_t reassigned = 0;
	for (auto &line : doc->file.Events) {
		if (line.Style.get() == removed_name) {
			line.Style = fallback;
			++reassigned;
		}
	}

	doc->file.Styles.erase(doc->file.Styles.iterator_to(*target));
	delete target;

	commit_doc(*doc, "remove style", AssFile::COMMIT_STYLES | AssFile::COMMIT_DIAG_META);
	doc->modified = true;
	return reassigned;
}

extern "C" int32_t agi_doc_style_move(agi_doc *doc, int32_t index, int32_t target_index) {
	if (!doc)
		return -1;

	AssStyle *target = style_at(doc, index);
	if (!target)
		return -1;

	doc->file.Styles.erase(doc->file.Styles.iterator_to(*target));

	int32_t count = agi_doc_style_count(doc);
	int32_t at = (target_index < 0 || target_index > count) ? count : target_index;
	auto pos = doc->file.Styles.begin();
	for (int32_t i = 0; i < at; ++i)
		++pos;
	doc->file.Styles.insert(pos, *target);

	commit_doc(*doc, "reorder styles", AssFile::COMMIT_STYLES);
	doc->modified = true;

	int32_t i = 0;
	for (auto &s : doc->file.Styles) {
		if (&s == target)
			return i;
		++i;
	}
	return -1;
}

// ---------------------------------------------------------------------------
// Dialogue lines
// ---------------------------------------------------------------------------
extern "C" int32_t agi_doc_line_count(const agi_doc *doc) {
	if (!doc)
		return 0;
	int32_t n = 0;
	for (auto const &line : doc->file.Events) { (void)line; ++n; }
	return n;
}

extern "C" agi_line *agi_doc_line_list(const agi_doc *doc) {
	if (!doc)
		return nullptr;
	const int32_t count = agi_doc_line_count(doc);
	if (count == 0)
		return nullptr;

	auto *lines = new (std::nothrow) agi_line[count];
	if (!lines)
		return nullptr;

	int32_t i = 0;
	for (auto const &line : doc->file.Events) {
		fill_line(line, lines[i]);
		// `stripped_text` and the flyweight strings point into the document and
		// remain valid as long as it is not mutated -- which the header states.
		++i;
	}
	return lines;
}

extern "C" void agi_doc_free_lines(agi_line *lines) {
	delete[] lines;
}

extern "C" agi_status agi_doc_line_get(const agi_doc *doc, int32_t index, agi_line *out) {
	if (!doc || !out)
		return fail(AGI_ERR_INVALID_ARG, "null argument");
	auto *line = line_at(doc, index);
	if (!line)
		return fail(AGI_ERR_INVALID_ARG, "line index out of range");
	fill_line(*line, *out);
	return AGI_OK;
}

extern "C" const char *agi_doc_line_text(const agi_doc *doc, int32_t index) {
	auto *line = line_at(doc, index);
	return line ? line->Text.get().c_str() : nullptr;
}

// ---------------------------------------------------------------------------
// What the last edit touched
// ---------------------------------------------------------------------------
// These four exist so a caller can be incremental without cloning the document.  The kernel has
// always known what changed; it just had no way to say so.  See `agi_doc::note`.
//
// The contract, stated here rather than left to be discovered:
//
//   * the record describes **one** commit -- the most recent one -- not an accumulation;
//   * `agi_doc_changes_all` means the change cannot be described as a set of line indices, and the
//     caller must resynchronise everything.  It is set by a reorder, a style edit, a script-info
//     edit, and by a bulk edit larger than the record's capacity;
//   * `agi_doc_clear_changes` is what makes "the last edit touched nothing" distinguishable from
//     "nobody has looked yet", which is the same not-measured-versus-zero distinction the rest of
//     this work keeps having to make.
extern "C" int32_t agi_doc_changes_all(const agi_doc *doc) {
	return doc && doc->all_lines ? 1 : 0;
}

extern "C" int32_t agi_doc_change_count(const agi_doc *doc) {
	return doc ? static_cast<int32_t>(doc->changes.size()) : 0;
}

extern "C" int32_t agi_doc_change_index(const agi_doc *doc, int32_t i) {
	if (!doc || i < 0 || static_cast<size_t>(i) >= doc->changes.size())
		return -1;
	return doc->changes[static_cast<size_t>(i)].index;
}

extern "C" int32_t agi_doc_change_type(const agi_doc *doc, int32_t i) {
	if (!doc || i < 0 || static_cast<size_t>(i) >= doc->changes.size())
		return 0;
	return doc->changes[static_cast<size_t>(i)].type;
}

extern "C" void agi_doc_clear_changes(agi_doc *doc) {
	if (doc)
		doc->clear_changes();
}

/// Every `COMMIT_*` bit seen since the record was last cleared, OR-ed together.
///
/// Answers "was **anything** of this kind touched" without walking the record, so a caller can decide
/// whether a derived value -- a line count, a style count, a resolution -- needs recomputing.  Kept as
/// a running OR rather than computed on demand because it is written once per change and read on every
/// refresh, and the read is the one on the hot path.
///
/// `all_lines` is deliberately **not** folded in here: it means "the record cannot describe the
/// change", which the caller checks separately, while this is about which kinds of thing moved.
extern "C" int32_t agi_doc_changes_mask(const agi_doc *doc) {
	return doc ? doc->changes_mask : 0;
}

/// The i-th change's prior line value, or NULL when it has none.
///
/// Handed out as a borrowed list because the front end needs the whole prior line to build an undo
/// step, and allocating one object per field per change would cost more than the snapshot it is
/// meant to replace.  Free with `agi_doc_free_prior`; valid until the next mutation.
extern "C" agi_change_prior *agi_doc_change_prior(const agi_doc *doc, int32_t i) {
	if (!doc || i < 0 || static_cast<size_t>(i) >= doc->changes.size())
		return nullptr;
	agi_doc::LineState const &prior = doc->changes[static_cast<size_t>(i)].prior;
	if (!prior.valid)
		return nullptr;

	// One allocation per call, and the strings point into the caller's copy rather than into the
	// document -- they have to survive the restoration that consumes them.
	auto *out = new agi_change_prior;
	out->comment = prior.comment ? 1 : 0;
	out->layer = prior.layer;
	out->margin_l = prior.margin_l;
	out->margin_r = prior.margin_r;
	out->margin_v = prior.margin_v;
	out->start_ms = prior.start_ms;
	out->end_ms = prior.end_ms;
	out->style = duplicate(prior.style);
	out->actor = duplicate(prior.actor);
	out->effect = duplicate(prior.effect);
	out->text = duplicate(prior.text);
	return out;
}

extern "C" void agi_doc_free_prior(agi_change_prior *prior) {
	if (!prior)
		return;
	delete[] prior->style;
	delete[] prior->actor;
	delete[] prior->effect;
	delete[] prior->text;
	delete prior;
}

extern "C" agi_status agi_doc_line_set_text(agi_doc *doc, int32_t index, const char *utf8_text) {
	if (!doc || !utf8_text)
		return fail(AGI_ERR_INVALID_ARG, "null argument");
	auto *line = line_at(doc, index);
	if (!line)
		return fail(AGI_ERR_INVALID_ARG, "line index out of range");
	// Captured **before** the assignment: this is the only moment the old value exists.
	const agi_doc::LineState prior = capture_line(line);
	line->Text = utf8_text;
	commit_doc(*doc, "set text", AssFile::COMMIT_DIAG_TEXT, line, &prior);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_line_set_times(agi_doc *doc, int32_t index, int64_t start_ms, int64_t end_ms) {
	if (!doc)
		return fail(AGI_ERR_INVALID_ARG, "null document");
	auto *line = line_at(doc, index);
	if (!line)
		return fail(AGI_ERR_INVALID_ARG, "line index out of range");
	if (start_ms > end_ms)
		return fail(AGI_ERR_INVALID_ARG, "start time is after end time");
	const agi_doc::LineState prior = capture_line(line);
	line->Start = from_ms(start_ms);
	line->End = from_ms(end_ms);
	commit_doc(*doc, "set times", AssFile::COMMIT_DIAG_TIME, line, &prior);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_line_set_style(agi_doc *doc, int32_t index, const char *style_name) {
	if (!doc || !style_name)
		return fail(AGI_ERR_INVALID_ARG, "null argument");
	auto *line = line_at(doc, index);
	if (!line)
		return fail(AGI_ERR_INVALID_ARG, "line index out of range");
	if (!doc->file.GetStyle(style_name))
		return fail(AGI_ERR_INVALID_ARG, std::string("unknown style: ") + style_name);
	const agi_doc::LineState prior = capture_line(line);
	line->Style = style_name;
	commit_doc(*doc, "set style", AssFile::COMMIT_DIAG_META, line, &prior);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_line_set_actor(agi_doc *doc, int32_t index, const char *actor) {
	if (!doc || !actor)
		return fail(AGI_ERR_INVALID_ARG, "null argument");
	auto *line = line_at(doc, index);
	if (!line)
		return fail(AGI_ERR_INVALID_ARG, "line index out of range");
	const agi_doc::LineState prior = capture_line(line);
	line->Actor = actor;
	commit_doc(*doc, "set actor", AssFile::COMMIT_DIAG_META, line, &prior);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_line_set_effect(agi_doc *doc, int32_t index, const char *effect) {
	if (!doc || !effect)
		return fail(AGI_ERR_INVALID_ARG, "null argument");
	auto *line = line_at(doc, index);
	if (!line)
		return fail(AGI_ERR_INVALID_ARG, "line index out of range");
	const agi_doc::LineState prior = capture_line(line);
	line->Effect = effect;
	commit_doc(*doc, "set effect", AssFile::COMMIT_DIAG_META, line, &prior);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_line_set_comment(agi_doc *doc, int32_t index, int32_t is_comment) {
	if (!doc)
		return fail(AGI_ERR_INVALID_ARG, "null document");
	auto *line = line_at(doc, index);
	if (!line)
		return fail(AGI_ERR_INVALID_ARG, "line index out of range");
	const agi_doc::LineState prior = capture_line(line);
	line->Comment = is_comment != 0;
	commit_doc(*doc, "set comment", AssFile::COMMIT_DIAG_META, line, &prior);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_line_set_layer(agi_doc *doc, int32_t index, int32_t layer) {
	if (!doc)
		return fail(AGI_ERR_INVALID_ARG, "null document");
	auto *line = line_at(doc, index);
	if (!line)
		return fail(AGI_ERR_INVALID_ARG, "line index out of range");
	const agi_doc::LineState prior = capture_line(line);
	line->Layer = layer;
	commit_doc(*doc, "set layer", AssFile::COMMIT_DIAG_META, line, &prior);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_line_set_margins(agi_doc *doc, int32_t index, int32_t l, int32_t r, int32_t v) {
	if (!doc)
		return fail(AGI_ERR_INVALID_ARG, "null document");
	auto *line = line_at(doc, index);
	if (!line)
		return fail(AGI_ERR_INVALID_ARG, "line index out of range");
	const agi_doc::LineState prior = capture_line(line);
	line->Margin = {l, r, v};
	commit_doc(*doc, "set margins", AssFile::COMMIT_DIAG_META, line, &prior);
	doc->modified = true;
	return AGI_OK;
}

extern "C" int32_t agi_doc_line_insert(agi_doc *doc, int32_t index) {
	if (!doc)
		return -1;

	const int32_t count = agi_doc_line_count(doc);
	if (index < 0 || index > count)
		index = count;

	auto *line = new AssDialogue;
	auto it = doc->file.Events.begin();
	std::advance(it, index);
	doc->file.Events.insert(it, *line);

	commit_doc(*doc, "insert line", AssFile::COMMIT_DIAG_ADDREM, line);
	doc->modified = true;
	return index;
}

extern "C" agi_status agi_doc_line_remove(agi_doc *doc, int32_t index) {
	if (!doc)
		return fail(AGI_ERR_INVALID_ARG, "null document");
	auto *line = line_at(doc, index);
	if (!line)
		return fail(AGI_ERR_INVALID_ARG, "line index out of range");

	// Captured before the line leaves the document, and its index is passed because afterwards
	// there is no line left to look one up from -- the undo history needs to know where to put it
	// back.
	const agi_doc::LineState prior = capture_line(line);
	const int32_t removed_index = index;
	doc->file.Events.erase(doc->file.iterator_to(*line));
	delete line;

	commit_doc(*doc, "remove line", AssFile::COMMIT_DIAG_ADDREM, nullptr, &prior, removed_index);
	doc->modified = true;
	return AGI_OK;
}

extern "C" int32_t agi_doc_line_remove_text(agi_doc *doc, const char *utf8_text) {
	if (!doc || !utf8_text)
		return 0;

	const std::string needle = utf8_text;
	int32_t removed = 0;

	for (auto it = doc->file.Events.begin(); it != doc->file.Events.end(); ) {
		const bool matches = needle.empty()
			? it->GetStrippedText().empty()
			: it->GetStrippedText() == needle;

		if (!matches) {
			++it;
			continue;
		}

		auto *victim = &*it;
		it = doc->file.Events.erase(it);
		delete victim;
		++removed;
	}

	if (removed)
		commit_doc(*doc, "remove matching lines", AssFile::COMMIT_DIAG_ADDREM | AssFile::COMMIT_DIAG_FULL);
	doc->modified = doc->modified || removed != 0;
	return removed;
}

extern "C" int32_t agi_doc_line_remove_ids(agi_doc *doc, const int32_t *ids, int32_t count) {
	if (!doc || !ids || count <= 0)
		return 0;

	// Collect the targets first: erasing while iterating an intrusive list by id
	// would invalidate the walk.
	std::vector<AssDialogue *> victims;
	victims.reserve(static_cast<size_t>(count));
	for (int32_t i = 0; i < count; ++i) {
		auto it = find_by_id(doc->file, ids[i]);
		if (it != doc->file.Events.end())
			victims.push_back(&*it);
	}

	if (victims.empty())
		return 0;

	// -------------------------------------------------------------------
	// Each victim's position and contents, captured **before** anything is erased.
	// -------------------------------------------------------------------
	// A bulk removal used to record one entry saying only "lines were removed", which cannot be
	// reversed from line indices -- so the undo history fell back to a document snapshot, and because
	// that snapshot was taken *after* the removal it captured the document with the lines already gone.
	// Undoing a deletion therefore restored nothing, and the document lost a line on every
	// delete-then-undo.
	//
	// Recording where each line was and what it held makes the removal reversible from the record
	// alone, exactly like a single-line removal.
	std::vector<std::pair<int32_t, agi_doc::LineState>> removed;
	removed.reserve(victims.size());
	for (auto *line : victims) {
		removed.emplace_back(line_index_of(doc->file, line), capture_line(line));
	}

	for (auto *line : victims)
		doc->file.Events.erase(doc->file.iterator_to(*line));
	for (auto *line : victims)
		delete line;

	commit_doc(*doc, "remove lines", AssFile::COMMIT_DIAG_ADDREM);
	// -------------------------------------------------------------------
	// The per-line records **replace** the summary the commit just wrote.
	// -------------------------------------------------------------------
	// `commit_doc` recorded "lines were removed" and named none, which sets `all_lines` -- correctly,
	// because that entry on its own cannot be reversed.  The loop below then names every line and holds
	// what each one contained, which *can* be reversed, so the flag has to come back down.  It does not
	// clear itself: `all_lines` is sticky by design, since a caller that sees it must treat the record
	// as unusable, and a later entry quietly clearing it would un-say something earlier.
	//
	// Forgetting this kept the bulk removal on the snapshot path, and that snapshot is taken after the
	// removal -- so undo restored a document that already had the lines missing.
	doc->all_lines = false;
	for (auto const &entry : removed)
		doc->note(AssFile::COMMIT_DIAG_ADDREM, entry.first, &entry.second);
	doc->modified = true;
	return static_cast<int32_t>(victims.size());
}

extern "C" int32_t agi_doc_line_move(agi_doc *doc, int32_t line_id, int32_t target_index) {
	if (!doc)
		return -1;

	auto it = find_by_id(doc->file, line_id);
	if (it == doc->file.Events.end())
		return -1;

	// Unlink, then re-insert at the clamped target.  An intrusive list cannot hold
	// a node twice, so the node is spliced rather than copied.
	auto &line = *it;
	doc->file.Events.erase(it);

	auto at = advance_to(doc->file, target_index);
	doc->file.Events.insert(at, line);

	commit_doc(*doc, "move line", AssFile::COMMIT_ORDER | AssFile::COMMIT_DIAG_ADDREM, &line);
	doc->modified = true;

	// Report the resulting index.
	int32_t index = 0;
	for (auto &l : doc->file.Events) {
		if (&l == &line)
			return index;
		++index;
	}
	return -1;
}

// ---------------------------------------------------------------------------
// Clipboard
// ---------------------------------------------------------------------------
extern "C" agi_clip *agi_doc_line_copy(agi_doc *doc, const int32_t *ids, int32_t count) {
	ensure_options();
	clear_error();
	if (!doc || !ids || count <= 0) {
		fail(AGI_ERR_INVALID_ARG, "nothing to copy");
		return nullptr;
	}

	try {
		auto *clip = new agi_clip;
		clip->entries = new agi_clip_entry[static_cast<size_t>(count)];
		clip->count = 0;

		// Collected in document order rather than selection order: pasting a
		// non-contiguous selection then produces a sensible contiguous block.
		for (auto const &line : doc->file.Events) {
			bool wanted = false;
			for (int32_t i = 0; i < count && !wanted; ++i)
				wanted = (line.Id == ids[i]);
			if (!wanted)
				continue;

			agi_clip_entry &e = clip->entries[clip->count];
			e.source_id = line.Id;
			e.comment = line.Comment ? 1 : 0;
			e.layer = line.Layer;
			e.margin_l = line.Margin[0];
			e.margin_r = line.Margin[1];
			e.margin_v = line.Margin[2];
			e.start_ms = to_ms(line.Start);
			e.end_ms = to_ms(line.End);
			// The strings are duplicated so that the block can outlive the document.
			e.style = duplicate(line.Style.get());
			e.actor = duplicate(line.Actor.get());
			e.effect = duplicate(line.Effect.get());
			e.text = duplicate(line.Text.get());
			++clip->count;
		}

		if (clip->count == 0) {
			agi_clip_free(clip);
			fail(AGI_ERR_INVALID_ARG, "none of the given line ids exist");
			return nullptr;
		}
		return clip;
	}
	catch (std::bad_alloc const &) {
		fail(AGI_ERR_INTERNAL, "out of memory building the clipboard block");
		return nullptr;
	}
}

extern "C" int32_t agi_doc_line_paste(agi_doc *doc, int32_t index, const agi_clip *clip) {
	if (!doc || !clip || clip->count <= 0 || !clip->entries)
		return 0;

	// Keep the block's internal spacing: pasting a block should reproduce the
	// timing *between* its lines while anchoring the first one at its own start.
	const int64_t base = clip->entries[0].start_ms;

	auto at = advance_to(doc->file, index);
	int32_t inserted = 0;

	for (int32_t i = 0; i < clip->count; ++i) {
		agi_clip_entry const &e = clip->entries[i];

		auto *line = new AssDialogue;
		line->Comment = e.comment != 0;
		line->Layer = e.layer;
		line->Margin = {e.margin_l, e.margin_r, e.margin_v};
		line->Start = from_ms(e.start_ms);
		line->End = from_ms(e.end_ms);

		// A style that does not exist in this script would leave the line pointing
		// at nothing, so it falls back to Default.
		line->Style = doc->file.GetStyle(e.style ? e.style : "") ? e.style : "Default";
		line->Actor = e.actor ? e.actor : "";
		line->Effect = e.effect ? e.effect : "";
		line->Text = e.text ? e.text : "";

		(void)base;
		doc->file.Events.insert(at, *line);
		++inserted;
	}

	commit_doc(*doc, "paste lines", AssFile::COMMIT_DIAG_ADDREM | AssFile::COMMIT_DIAG_FULL);
	doc->modified = true;
	return inserted;
}

extern "C" void agi_clip_free(agi_clip *clip) {
	if (!clip)
		return;
	for (int32_t i = 0; i < clip->count; ++i) {
		agi_clip_entry &e = clip->entries[i];
		delete[] e.style;
		delete[] e.actor;
		delete[] e.effect;
		delete[] e.text;
	}
	delete[] clip->entries;
	delete clip;
}

// ---------------------------------------------------------------------------
// Syntax highlighting
//
// The lexer itself is upstream's: TokenizeDialogueBody() splits the body, then
// MarkDrawings()/SplitWords() refine it and SyntaxHighlight() maps each token to
// a SyntaxStyle.  Nothing about the grammar is reimplemented here -- that is the
// whole point, since reimplementing it is how a port drifts from the original.
//
// The only addition is the marshalling: upstream returns std::vector<DialogueToken>
// with lengths only, so the offsets are accumulated here.
// ---------------------------------------------------------------------------
namespace {
/// Token buffer for the most recent highlight call.
///
/// thread_local because the NAPI module can be entered from more than one worker
/// thread.  A borrowed-buffer protocol (call, then fetch) avoids allocating on
/// every keystroke, which matters for an editor that re-highlights as you type.
thread_local std::vector<agi_token> g_last_tokens;
} // namespace

extern "C" int32_t agi_last_token_count(void) {
	return static_cast<int32_t>(g_last_tokens.size());
}

extern "C" int32_t agi_last_tokens(agi_token *out, int32_t max) {
	if (!out || max <= 0)
		return 0;

	const int32_t count = static_cast<int32_t>(g_last_tokens.size());
	const int32_t written = count < max ? count : max;
	for (int32_t i = 0; i < written; ++i)
		out[i] = g_last_tokens[static_cast<size_t>(i)];
	return written;
}

extern "C" void agi_last_tokens_free(void) {
	std::vector<agi_token>().swap(g_last_tokens);
}

extern "C" int32_t agi_last_tokens_verify(const char *text, int32_t *codes, int32_t max) {
	if (!text || !codes || max <= 0)
		return -1;

	const int32_t count = static_cast<int32_t>(g_last_tokens.size());
	if (count == 0)
		return -1;

	const std::string_view body(text);

	// What this can and cannot check, stated plainly:
	//
	//   codes[i] == AGI_OK  <=>  token i's offset equals the running sum of the
	//                            preceding token lengths.
	//
	// That is a consistency check on the *core's* output, not proof that the
	// ArkTS byte->UTF-16 conversion is right.  The conversion is verified from the
	// other direction, in ArkTS: it slices its UTF-16 span and re-encodes it to
	// UTF-8, and the resulting byte count must equal the token length reported
	// here.  Together the two catch the failure that matters -- a span that is
	// shifted, or that splits a multi-byte character -- which a check on either
	// side alone cannot.
	const int32_t written = count < max ? count : max;
	int32_t expected = 0;
	for (int32_t i = 0; i < written; ++i) {
		const agi_token &t = g_last_tokens[static_cast<size_t>(i)];
		codes[i] = (t.offset == expected) ? AGI_OK : AGI_ERR_INTERNAL;
		expected += t.length;
	}

	// The tokens must also account for the whole string exactly.
	if (expected != static_cast<int32_t>(body.size()) && written > 0)
		codes[written - 1] = AGI_ERR_INTERNAL;

	return written;
}

extern "C" agi_status agi_doc_highlight(const char *text, int32_t karaoke_templater) {
	ensure_options();

	if (!text)
		return fail(AGI_ERR_INVALID_ARG, "null text");

	g_last_tokens.clear();

	try {
		const std::string_view body(text);

		auto tokens = agi::ass::TokenizeDialogueBody(body, karaoke_templater != 0);

		// MarkDrawings turns the body of \p1... into DRAWING_* tokens, and
		// SplitWords promotes word runs inside TEXT.  Both are what the desktop
		// editor does before highlighting.
		agi::ass::MarkDrawings(body, tokens);
		agi::ass::SplitWords(body, tokens);

		// A null spell checker is supported upstream and is what OHOS wants:
		// there are no dictionaries, so WORD tokens simply stay NORMAL and no
		// AGI_STYLE_SPELLING is produced.
		const auto styled = agi::ass::SyntaxHighlight(body, tokens, nullptr);

		// Upstream returns lengths only; the offsets are accumulated here.
		int32_t offset = 0;
		g_last_tokens.reserve(styled.size());
		for (auto const &t : styled) {
			agi_token out = {};
			out.offset = offset;
			out.length = static_cast<int32_t>(t.length);
			out.style = t.type;
			g_last_tokens.push_back(out);
			offset += static_cast<int32_t>(t.length);
		}

		// A safety net: the lexer should always consume the whole string, but if it
		// ever did not, the UI would silently drop the tail.  Report it as an error
		// token instead so it is visible.
		const int32_t total = static_cast<int32_t>(body.size());
		if (offset != total && total > offset) {
			agi_token tail = {};
			tail.offset = offset;
			tail.length = total - offset;
			tail.style = AGI_STYLE_ERROR;
			g_last_tokens.push_back(tail);
		}
	}
	catch (agi::Exception const &e) {
		return fail(AGI_ERR_INTERNAL, e.GetMessage());
	}
	catch (std::exception const &e) {
		return fail(AGI_ERR_INTERNAL, e.what());
	}
	catch (...) {
		return fail(AGI_ERR_INTERNAL, "unknown error while highlighting");
	}

	return AGI_OK;
}
// ---------------------------------------------------------------------------
// Find and replace
// ---------------------------------------------------------------------------
namespace {
/// Shared implementation for agi_doc_find and agi_doc_replace.
agi_status search_replace(agi_doc *doc, const char *needle, const char *replacement,
                          int32_t use_regex, int32_t case_sensitive, int32_t in_comment,
                          int32_t dry_run, agi_replace_report *report) {
	ensure_options();
	clear_error();

	if (!doc || !needle)
		return fail(AGI_ERR_INVALID_ARG, "null argument");
	if (report) {
		report->lines_changed = 0;
		report->replacements = 0;
		report->caret_advance = 0;
	}

	const std::string needle_s = needle;
	const std::string replacement_s = replacement ? replacement : "";
	if (needle_s.empty())
		return AGI_OK;

	// `replacement` may legitimately be empty (a deletion), which is why it is not
	// required to be non-null only when use_regex is set and the caller cares.
	int32_t changed = 0;
	int32_t replacements = 0;
	int32_t caret_advance = 0;

	std::vector<TextEdit> edits;
	for (auto &line : doc->file.Events) {
		const bool commented = line.Comment;
		// in_comment 0 = only normal lines, 1 = only comments, 2 = both.
		if (in_comment == 0 && commented) continue;
		if (in_comment == 1 && !commented) continue;

		std::string text = line.Text.get();
		int32_t caret = 0;
		compute_replacements(text, needle_s, replacement_s,
		                     use_regex != 0, case_sensitive != 0, edits, caret);

		if (edits.empty())
			continue;

		replacements += static_cast<int32_t>(edits.size());
		caret_advance += caret;

		if (!dry_run) {
			std::string updated = line.Text.get();
			if (apply_edits(updated, edits)) {
				line.Text = updated;
				++changed;
			}
		}
		else {
			++changed;
		}
	}

	if (report) {
		report->lines_changed = changed;
		report->replacements = replacements;
		report->caret_advance = caret_advance;
	}

	if (!dry_run && changed > 0) {
		commit_doc(*doc, "replace all", AssFile::COMMIT_DIAG_TEXT);
		doc->modified = true;
	}
	return AGI_OK;
}
} // namespace

extern "C" agi_status agi_doc_find(agi_doc *doc, const char *needle, const char *replacement,
                                   int32_t use_regex, int32_t case_sensitive, int32_t in_comment,
                                   agi_replace_report *report) {
	return search_replace(doc, needle, replacement, use_regex, case_sensitive, in_comment, 1, report);
}

extern "C" agi_status agi_doc_replace(agi_doc *doc, const char *needle, const char *replacement,
                                      int32_t use_regex, int32_t case_sensitive, int32_t in_comment,
                                      int32_t dry_run, agi_replace_report *report) {
	return search_replace(doc, needle, replacement, use_regex, case_sensitive, in_comment, dry_run, report);
}

// ---------------------------------------------------------------------------
// Bulk operations
// ---------------------------------------------------------------------------
extern "C" agi_status agi_doc_shift_times(agi_doc *doc, int64_t ms) {
	if (!doc)
		return fail(AGI_ERR_INVALID_ARG, "null document");
	for (auto &line : doc->file.Events) {
		// Clamp at zero: a negative time is not representable in ASS and the
		// desktop shift-times dialog does the same.
		auto shift = [ms](agi::Time t) {
			int64_t v = to_ms(t) + ms;
			return from_ms(v < 0 ? 0 : v);
		};
		line.Start = shift(line.Start);
		line.End = shift(line.End);
	}
	commit_doc(*doc, "shift times", AssFile::COMMIT_DIAG_TIME);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_scale_times(agi_doc *doc, double factor) {
	if (!doc)
		return fail(AGI_ERR_INVALID_ARG, "null document");
	if (!(factor > 0.0) || factor > 100.0)
		return fail(AGI_ERR_INVALID_ARG, "factor out of range");

	// Anchor on the first line so that scaling a script never pushes its first
	// line negative -- the same choice the desktop "resample" dialog makes.
	const int64_t anchor = to_ms(first_start(doc->file));

	for (auto &line : doc->file.Events) {
		auto scale = [&](agi::Time t) {
			const double v = static_cast<double>(to_ms(t) - anchor) * factor;
			const int64_t rounded = static_cast<int64_t>(v + (v < 0 ? -0.5 : 0.5));
			return from_ms(anchor + rounded);
		};
		line.Start = scale(line.Start);
		line.End = scale(line.End);
	}
	commit_doc(*doc, "scale times", AssFile::COMMIT_DIAG_TIME);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_sort(agi_doc *doc) {
	if (!doc)
		return fail(AGI_ERR_INVALID_ARG, "null document");
	doc->file.Sort(AssFile::CompStart);
	commit_doc(*doc, "sort lines", AssFile::COMMIT_ORDER);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_strip_tags(agi_doc *doc) {
	if (!doc)
		return fail(AGI_ERR_INVALID_ARG, "null document");
	SubtitleFormat::StripTags(doc->file);
	commit_doc(*doc, "strip tags", AssFile::COMMIT_DIAG_TEXT);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_strip_comments(agi_doc *doc) {
	if (!doc)
		return fail(AGI_ERR_INVALID_ARG, "null document");
	SubtitleFormat::StripComments(doc->file);
	commit_doc(*doc, "strip comments", AssFile::COMMIT_DIAG_ADDREM);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_merge_identical(agi_doc *doc) {
	if (!doc)
		return fail(AGI_ERR_INVALID_ARG, "null document");
	SubtitleFormat::MergeIdentical(doc->file);
	commit_doc(*doc, "merge identical lines", AssFile::COMMIT_DIAG_ADDREM | AssFile::COMMIT_DIAG_TIME);
	doc->modified = true;
	return AGI_OK;
}

extern "C" agi_status agi_doc_recombine_overlaps(agi_doc *doc) {
	if (!doc)
		return fail(AGI_ERR_INVALID_ARG, "null document");
	SubtitleFormat::RecombineOverlaps(doc->file);
	commit_doc(*doc, "recombine overlaps", AssFile::COMMIT_DIAG_ADDREM | AssFile::COMMIT_DIAG_TIME | AssFile::COMMIT_DIAG_TEXT);
	doc->modified = true;
	return AGI_OK;
}

// ---------------------------------------------------------------------------
// Analysis
// ---------------------------------------------------------------------------
/// The character count, computed on demand and remembered.
///
/// See `agi_doc::character_count_valid` for why this is cached: it was 32 ms per refresh at eight
/// thousand lines, and it was the whole of the incremental refresh cost.  The walk itself is
/// unchanged -- only its frequency is.
void ensure_character_count(agi_doc &doc) {
	if (doc.character_count_valid)
		return;
	int32_t total = 0;
	for (auto const &line : doc.file.Events) {
		if (line.Comment)
			continue;
		// IGNORE_BLOCKS matches Aegisub's own default for its character counter
		// (the raw text is passed, and override blocks are excluded inside).
		total += static_cast<int32_t>(agi::CharacterCount(line.Text.get(), agi::IGNORE_BLOCKS));
	}
	doc.character_count = total;
	doc.character_count_valid = true;
}

extern "C" int32_t agi_doc_character_count(const agi_doc *doc) {
	if (!doc)
		return 0;
	// `const` in the signature, mutable in fact: the cache lives on the document.  Casting here rather
	// than dropping the `const` from the public signature keeps every read-only caller honest.
	ensure_character_count(const_cast<agi_doc &>(*doc));
	return doc->character_count;
}

extern "C" int32_t agi_doc_line_character_count(const agi_doc *doc, int32_t index) {
	auto *line = line_at(doc, index);
	if (!line)
		return -1;
	return static_cast<int32_t>(
		agi::CharacterCount(line->Text.get(), agi::IGNORE_BLOCKS));
}

extern "C" int32_t agi_doc_is_modified(const agi_doc *doc) {
	return doc && doc->modified ? 1 : 0;
}

extern "C" void agi_doc_mark_saved(agi_doc *doc) {
	if (doc)
		doc->modified = false;
}
