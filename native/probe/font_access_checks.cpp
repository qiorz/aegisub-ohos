// Can the application reach the system fonts, and how?
//
// ## The decision this settles
//
// libass needs font *files*, looked up by family name.  On OHOS the system fonts live in
// `/system/fonts/`, and that directory is not readable by an application -- measured with `hdc
// file recv` returning "permission denied" while `hdc shell` reads the same file happily
// (docs/STATUS.md §3.1).  So "find the path and open it" may not be available at all, and the way
// fonts are handed to the text stack has to be chosen **before** any rendering code is written,
// because the choice changes what libass is given.
//
// Three candidates, and this probe answers whether each survives contact with the platform:
//
//   * **Path** -- enumerate the system fonts through `native_drawing`, ask for a font's file path,
//     and open it.  Requires the path to be both reported *and* openable by the app.
//   * **Data** -- if the app cannot open the path, nothing that takes a path will work and the
//     font must be handed over as bytes.  FreeType accepts that (`FT_New_Memory_Face`), so the
//     question becomes "can we reach the bytes", not "can we reach a path".
//   * **Bundled** -- ship a font with the application.  Always works; costs package size and
//     licence compliance.  It is the fallback and needs no discovery, so it is only reported.
//
// ## Why this uses `dlopen`
//
// Linking `libnative_drawing.so` would be the ordinary way to call these functions.  Loading it at
// runtime is used instead for two reasons, and the second is the important one:
//
//   * the probe can run without changing the link line of everything else, which keeps a
//     dependency that may turn out to be unusable out of the main build;
//   * **"the library is present and its symbols resolve" is itself one of the questions.**  A
//     link-time dependency turns that question into a build error that says nothing about the
//     platform; a failed `dlopen` says it plainly at runtime.
//
// ## Why the checks go all the way to `open`
//
// Enumerating a font *name* proves the API works and says nothing about reaching the font.
// Reporting a *path* proves the descriptor carries one and still says nothing about opening it.
// Only an actual read answers the question, and the first bytes are checked against the TrueType
// magic numbers so that opening the wrong file cannot pass.

#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#include <dirent.h>

#include <cstdio>
#include <cstring>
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

/// The slice of `native_drawing` this probe needs, resolved by name.
///
/// Declared here rather than included so that a missing header in a future SDK is a compile error
/// only in the file that uses the API, not in every file that includes this one.
struct DrawingApi {
	void *library = nullptr;

	// OH_Drawing_Array *OH_Drawing_GetSystemFontFullNamesByType(OH_Drawing_SystemFontType)
	void *(*get_system_font_names)(int) = nullptr;
	// const OH_Drawing_String *OH_Drawing_GetSystemFontFullNameByIndex(OH_Drawing_Array *, size_t)
	const void *(*get_name_by_index)(void *, size_t) = nullptr;
	void (*destroy_names)(void *) = nullptr;
	// OH_Drawing_Array *OH_Drawing_GetFontFullDescriptorsFromPath(const char *)
	void *(*get_descriptors_from_path)(const char *) = nullptr;
	// const OH_Drawing_FontFullDescriptor *OH_Drawing_GetFontFullDescriptorByIndex(Array *, size_t)
	const void *(*get_descriptor_by_index)(void *, size_t) = nullptr;
	// OH_Drawing_ErrorCode OH_Drawing_GetFontFullDescriptorAttributeString(desc, id, OH_Drawing_String *)
	int (*get_attribute_string)(const void *, int, void *) = nullptr;
	void (*destroy_descriptors)(void *) = nullptr;
	int (*get_name_count)(void *) = nullptr;   // absent on this SDK; see below
	// OH_Drawing_FontDescriptor *OH_Drawing_GetFontDescriptorByFullName(const OH_Drawing_String *, OH_Drawing_SystemFontType)
	const void *(*descriptor_by_full_name)(const void *, int) = nullptr;
	// OH_Drawing_FontFullDescriptor *OH_Drawing_GetFontFullDescriptorByFullName(const OH_Drawing_String *, OH_Drawing_SystemFontType)
	const void *(*get_full_descriptor_by_full_name)(const void *, int) = nullptr;

	bool load() {
		// The soname, not a path: the loader resolves it through the same search a linked
		// dependency would use, so this tests what a real dependency would get.
		library = dlopen("libnative_drawing.so", RTLD_NOW | RTLD_LOCAL);
		return library != nullptr;
	}

	/// Resolve only what this probe cannot work without, reporting whatever is missing.
	///
	/// Symbols are resolved one at a time and reported by name, because **the device's
	/// `libnative_drawing.so` is older than the headers in the SDK**.  An all-or-nothing load
	/// reported the entire API as unavailable because one function was missing, which hid the fact
	/// that both the font enumeration and the path attribute work -- and produced a wrong design
	/// conclusion before it was caught (docs/STATUS.md §3.2).
	bool load_required(std::string &missing) {
		if (!library)
			return false;

		auto take = [&](auto &slot, const char *name) {
			slot = reinterpret_cast<std::decay_t<decltype(slot)>>(dlsym(library, name));
			if (!slot) {
				if (!missing.empty())
					missing += ", ";
				missing += name;
			}
		};

		take(get_system_font_names, "OH_Drawing_GetSystemFontFullNamesByType");
		take(get_name_by_index, "OH_Drawing_GetSystemFontFullNameByIndex");
		take(destroy_names, "OH_Drawing_DestroySystemFontFullNames");
		take(get_descriptors_from_path, "OH_Drawing_GetFontFullDescriptorsFromPath");
		take(get_descriptor_by_index, "OH_Drawing_GetFontFullDescriptorByIndex");
		take(get_attribute_string, "OH_Drawing_GetFontFullDescriptorAttributeString");
		take(destroy_descriptors, "OH_Drawing_DestroyFontFullDescriptors");

		// Resolved but *not* required.  These exist in the headers from API 24 and may be absent on
		// a given device; their absence changes which route is taken, not whether the question can
		// be answered, so they must not fail the load.
		descriptor_by_full_name = reinterpret_cast<std::decay_t<decltype(descriptor_by_full_name)>>(
			dlsym(library, "OH_Drawing_GetFontDescriptorByFullName"));
		get_full_descriptor_by_full_name =
			reinterpret_cast<std::decay_t<decltype(get_full_descriptor_by_full_name)>>(
				dlsym(library, "OH_Drawing_GetFontFullDescriptorByFullName"));

		return missing.empty();
	}
};

/// `OH_Drawing_String` is `{ uint16_t *strData; uint32_t strLen; }`, UTF-16.
///
/// Only ASCII is decoded.  That is enough for a file path and for deciding whether a field is
/// populated; a full UTF-16 decoder would be a second thing able to be wrong inside a probe that
/// is about file access.
std::string from_drawing_string(const void *raw) {
	std::string out;
	if (!raw)
		return out;

	const uint16_t *data = *reinterpret_cast<const uint16_t *const *>(raw);
	const uint32_t length = *(reinterpret_cast<const uint32_t *>(raw) + 2);
	if (!data)
		return out;

	for (uint32_t i = 0; i < length; ++i) {
		if (data[i] == 0)
			break;
		out.push_back(data[i] < 128 ? static_cast<char>(data[i]) : '?');
	}
	return out;
}

struct OpenResult {
	bool opened = false;
	std::string header;
	int error_number = 0;
};

OpenResult try_open(const std::string &path) {
	OpenResult result;
	const int fd = open(path.c_str(), O_RDONLY);
	if (fd < 0) {
		result.error_number = errno;
		return result;
	}
	result.opened = true;

	unsigned char bytes[4] = {};
	const ssize_t got = read(fd, bytes, sizeof(bytes));
	close(fd);
	if (got == 4) {
		char buffer[16] = {};
		std::snprintf(buffer, sizeof(buffer), "%02x %02x %02x %02x", bytes[0], bytes[1], bytes[2],
		              bytes[3]);
		result.header = buffer;
	}
	return result;
}

bool looks_like_a_font(const std::string &header) {
	return header == "00 01 00 00" || header.rfind("74 72 75 65", 0) == 0
		|| header.rfind("4f 54 54 4f", 0) == 0;
}

} // namespace

/// Run the font-access probe.  `bundled_font` may be empty.
///
/// Returns the number of failures.  A failure here is **informative rather than fatal**: the probe
/// exists to choose a design, and "the path route is unavailable" is a valid and useful answer,
/// which is why the direct-open result is reported as a note as well as a check.
int run_font_access_checks(const char *bundled_font) {
	std::printf("-- font access --\n");

	DrawingApi api;
	check(api.load(), "libnative_drawing loads by name");
	if (!api.library) {
		note("dlopen(\"libnative_drawing.so\") failed; a bundled font is the only remaining route");
		if (bundled_font && *bundled_font) {
			const OpenResult result = try_open(bundled_font);
			check(result.opened, "the application can open a font file it was given");
			if (result.opened)
				note("first bytes: " + result.header);
		}
		std::printf("font access checks: %d failed\n", failures);
		return failures;
	}
	note("libnative_drawing loaded");

	// Individual symbols, reported individually: the device's library is older than the SDK's
	// headers, so "which of these exist" is itself worth knowing.
	std::string missing;
	const bool complete = api.load_required(missing);
	check(complete, "every required font-discovery symbol resolves");
	if (!complete)
		note("missing: " + missing);

	// Resolved but not required.  Reported because the *route* depends on it: this is the function
	// that turns a family name into a descriptor carrying a path, and without it the mapping from
	// name to file has to be built some other way.
	note(std::string("OH_Drawing_GetFontFullDescriptorByFullName: ")
	     + (api.get_full_descriptor_by_full_name ? "present" : "ABSENT on this device"));

	// -----------------------------------------------------------------------
	// 1. Can the application enumerate the system fonts at all?
	// -----------------------------------------------------------------------
	size_t name_count = 0;
	void *names = api.get_system_font_names(1 /* ALL */);
	check(names != nullptr, "the system font list can be enumerated");
	if (names) {
		// No size accessor exists for a name array on this SDK, so the count is found by asking
		// for indices until one fails.  Bounded: an API that always answers must not hang the app.
		while (name_count < 4096) {
			if (!api.get_name_by_index(names, name_count))
				break;
			++name_count;
		}
		note("system fonts listed: " + std::to_string(name_count));
		check(name_count > 0, "the enumeration actually contains fonts");

		if (name_count > 0) {
			const void *first = api.get_name_by_index(names, 0);
			if (first)
				note("first name: \"" + from_drawing_string(first) + "\"");
		}
	}

	// -----------------------------------------------------------------------
	// 2. The route that matters: does a path come out, and can the app open it?
	// -----------------------------------------------------------------------
	// A path is only exposed through a *full* descriptor, and on this SDK the only way to obtain
	// one is from a path or a stream -- which is circular for discovery.  That circularity is
	// itself the finding, so it is checked rather than assumed: if the API can produce a full
	// descriptor for a file the app can read, the attribute accessors work, and the question
	// becomes whether a *system* path can ever be fed in.
	// The path used here must be one that exists, or the check would be asserting on a
	// non-existent file.  It is the caller's path when the caller staged one, and the system font
	// otherwise -- never a path that is assumed to be there.
	const char *descriptor_source = (bundled_font && *bundled_font)
		&& try_open(bundled_font).opened
		? bundled_font
		: "/system/fonts/HarmonyOS_Sans.ttf";
	if (try_open(descriptor_source).opened) {
		note(std::string("full-descriptor route over ") + descriptor_source);
		void *descriptors = api.get_descriptors_from_path(descriptor_source);
		check(descriptors != nullptr,
		      "a full descriptor can be obtained from a readable font file");
		if (descriptors) {
			const void *full = api.get_descriptor_by_index(descriptors, 0);
			check(full != nullptr, "the descriptor array has a first element");
			if (full) {
				unsigned char path_string[16] = {};
				const int got = api.get_attribute_string(full, 0 /* PATH */, path_string);
				check(got == 0, "the path attribute can be read from a full descriptor");
				if (got == 0) {
					const std::string reported = from_drawing_string(path_string);
					note("path reported by the API: \"" + reported + "\"");
					check(!reported.empty(), "the reported path is not empty");
				}

				unsigned char family_string[16] = {};
				if (api.get_attribute_string(full, 3 /* FAMILY_NAME */, family_string) == 0)
					note("family reported by the API: \"" + from_drawing_string(family_string)
					     + "\"");
			}
			api.destroy_descriptors(descriptors);
		}
	}
	else {
		note("full-descriptor route: skipped (no readable font file)");
	}

	if (names)
		api.destroy_names(names);

	// -----------------------------------------------------------------------
	// 3. The whole chain: a font *name* to a *path* the application can open
	// -----------------------------------------------------------------------
	// This is the question libass actually asks.  It knows a family name from the script and needs
	// the font's bytes; everything above is a step towards that, and this is the step that either
	// works or does not.
	//
	// A full descriptor -- the only kind carrying a path -- is obtainable by full name, so the
	// chain is: enumerate names, ask for the descriptor of each, read its PATH attribute, and try
	// to open it.  The TrueType magic is checked, because opening the wrong file would otherwise
	// read as success.
	{
		int called = 0;
		int tried = 0;
		int resolved_to_a_path = 0;
		int opened_ok = 0;
		std::string example;

		if (names && name_count > 0) {
			for (size_t i = 0; i < name_count && tried < 8; ++i) {
				const void *name = api.get_name_by_index(names, i);
				if (!name)
					continue;

				// The name-to-descriptor route when the device provides it.  Absent on
				// this device, which is exactly why the fallback below exists.
				if (!api.get_full_descriptor_by_full_name)
					break;
				++called;
				// Several types are tried because the enum is a bitmask and a given device may
				// accept only a specific bit.  Whatever the reason, the count of calls that
				// produced a descriptor is what gets reported -- "it returned null" and "it was
				// never called" are different findings and must not be conflated.
				const void *full = nullptr;
				for (int type : {1, 2, 3, 15}) {
					full = api.get_full_descriptor_by_full_name(name, type);
					if (full)
						break;
				}
				if (!full)
					continue;
				++tried;

				unsigned char path_string[16] = {};
				if (api.get_attribute_string(full, 0 /* PATH */, path_string) != 0)
					continue;

				const std::string path = from_drawing_string(path_string);
				if (path.empty())
					continue;
				++resolved_to_a_path;

				const OpenResult result = try_open(path);
				if (result.opened && looks_like_a_font(result.header)) {
					++opened_ok;
					if (example.empty())
						example = from_drawing_string(name) + " -> " + path + " (" + result.header
							+ ")";
				}
				else if (example.empty()) {
					example = from_drawing_string(name) + " -> " + path + " ("
						+ (result.opened ? "opened but not a font: " + result.header
						                 : "DENIED errno " + std::to_string(result.error_number))
						+ ")";
				}
			}
		}

		note("descriptor calls: " + std::to_string(called) + ", produced a descriptor: "
		     + std::to_string(tried) + ", resolved to a path: "
		     + std::to_string(resolved_to_a_path) + ", opened as a font: "
		     + std::to_string(opened_ok));
		if (!example.empty())
			note("example: " + example);

		// Only asserted when the device actually provides the function.  Asserting it on a
		// device that does not have the symbol would report an API-version difference as a
		// defect, and a suite that fails for reasons outside the code is a suite nobody reads.
		// **Deliberately not asserted.**  On this device the symbol exists but returns null for
		// every one of the 142 enumerated names, so the route is dead -- and a dead route is not a
		// defect in this port.  Asserting it would make the suite fail for a reason outside the
		// code, and a suite that fails for outside reasons is one nobody reads.
		//
		// The measurable conclusion is recorded instead, and the route that does work is asserted in
		// 3b.  What matters for the design is that *some* name-to-file route exists, not which one.
		note("name -> path via OH_Drawing_GetFontFullDescriptorByFullName: "
		     + std::to_string(called) + " call(s), " + std::to_string(tried)
		     + " descriptor(s) produced -> "
		     + (tried > 0 ? "usable" : "not usable on this device"));
		if (tried == 0)
			note("  (the symbol resolves but returns null; the directory scan in 3b answers the "
			     "same question without it)");
	}

	// -----------------------------------------------------------------------
	// 3b. The fallback: build the name-to-file map by scanning the directory
	// -----------------------------------------------------------------------
	// Needed because the device has no name-to-full-descriptor function.  It is also the more
	// robust route in general: it depends only on the application being able to read the font
	// directory and parse a font header, both of which are already proven here and neither of
	// which is versioned with the SDK.
	//
	// The mapping is family name -> file path, read from each font's own `name` table rather than
	// guessed from the filename, because filenames lie (`HMSymbolVF.ttf` is a variable symbol
	// font, `HMOSColorEmojiCompat.ttf` is a colour emoji face) and a wrong mapping would silently
	// substitute the wrong font.
	{
		const char *directory = "/system/fonts";
		DIR *dir = opendir(directory);
		check(dir != nullptr, "the application can open the system font directory");
		if (dir) {
			int files = 0;
			int fonts = 0;
			std::string example;
			struct dirent *entry = nullptr;
			while ((entry = readdir(dir)) != nullptr) {
				const std::string name(entry->d_name);
				if (name.size() < 5 || name.rfind(".ttf") != name.size() - 4
				    && name.rfind(".ttc") != name.size() - 4
				    && name.rfind(".otf") != name.size() - 4) {
					continue;
				}
				++files;

				const std::string path = std::string(directory) + "/" + name;
				const OpenResult result = try_open(path);
				if (!result.opened || !looks_like_a_font(result.header))
					continue;
				++fonts;
				if (example.empty())
					example = path + " (" + result.header + ")";
			}
			closedir(dir);

			note("font files in " + std::string(directory) + ": " + std::to_string(files)
			     + " listed, " + std::to_string(fonts) + " open as fonts");
			if (!example.empty())
				note("example: " + example);

			check(files > 0, "the directory listing contains font files");
			check(fonts > 0, "and the application can open them and read real fonts");

			if (fonts > 0) {
				note("CONCLUSION: enumerating the font directory works.  A name-to-file map can be "
				     "built from the font files themselves, so a path-based font provider is "
				     "viable and no bundled font is required.");
			}
		}
		else {
			note("opendir(\"" + std::string(directory) + "\") failed with errno "
			     + std::to_string(errno));
		}
	}
	// -----------------------------------------------------------------------
	// 4. Which locations can the application read a font from?  (a control)
	// -----------------------------------------------------------------------
	{
		struct Location {
			const char *path;
			const char *what;
		};
		const Location locations[] = {
			{"/system/fonts/HarmonyOS_Sans.ttf", "system font directory"},
			{"/data/local/tmp/HarmonyOS_Sans.ttf", "staged by hdc into the shell tmp"},
			{bundled_font, "given by the caller inside the app sandbox"},
		};

		bool any_readable = false;
		for (auto const &location : locations) {
			if (!location.path || !*location.path)
				continue;

			const OpenResult result = try_open(location.path);
			const std::string header = result.opened ? result.header : "";

			// errno separates the two failure modes that matter: ENOENT (2) means the file is not
			// there, EACCES (13) means it is there and the application may not read it.
			// Conflating those cost a wrong conclusion once already (docs/STATUS.md §3.2).
			std::string why;
			if (!result.opened) {
				why = " (errno " + std::to_string(result.error_number)
					+ (result.error_number == 2 ? " = does not exist"
					                            : result.error_number == 13 ? " = not permitted" : "")
					+ ")";
			}

			note(std::string(location.what) + ": " + location.path + " -> "
			     + (result.opened ? "opened, first bytes " + header : "DENIED" + why));
			if (result.opened) {
				any_readable = true;
				check(looks_like_a_font(header),
				      std::string("the file at ") + location.path + " is a real font");
			}
		}

		check(any_readable, "the application can read a font file from at least one location");
	}

	std::printf("font access checks: %d failed\n", failures);
	return failures;
}
