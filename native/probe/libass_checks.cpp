// libass on OHOS: does a subtitle line actually render, and does it render the right thing?
//
// ## What this is the first real test of
//
// Everything below this -- FreeType, HarfBuzz, FriBidi -- was verified separately, and each check
// answered a narrow question.  This is the first time the whole chain is asked the only question
// that matters to a user: does a line of dialogue come out as a picture of that dialogue?
//
// A failure here can come from anywhere in the chain, so the checks are chosen to **localise as
// well as detect**.  Each one is a property that a different stage is responsible for:
//
//   * text produces a non-empty image at all      -> the font was found and read
//   * the image is a plausible size for the text  -> the font metrics and the layout agree
//   * pixels are where the text should be         -> the renderer's positioning is right
//   * a long line is *wider* than a short one     -> advances are being accumulated, not ignored
//   * a second identical render is byte-identical -> nothing depends on uninitialised state
//   * a different string renders differently      -> the text is reaching the shaper at all
//
// ## Why the assertions are about pixels rather than about the API returning success
//
// `ass_render_frame` returns an image list, and an empty list is a perfectly valid success -- a
// line with no visible text at that timestamp.  So "it did not fail" says nothing.  The checks
// count covered pixels, measure the bounding box, and compare renders, which are facts an empty or
// garbled result cannot fake.

#include "agi_core_c_api.h"
// The view struct itself, because these checks drive `agi_wave_view_set_subtitle_lines` directly:
// it is the function the display uses to turn libass's image list into something GL can draw, and
// it is not reachable through the public API.
#include "agi_wave_internal.h"

// ## Why the font provider header is not included
//
// `ass_fontselect.h` pulls in `libass/ass_font.h`, which pulls in libass's *internal* headers, and
// those use C-only constructs (`restrict`, implicit `void *` conversions) that a C++ compiler
// rejects outright.  `extern "C"` does not help: it changes linkage, not what the preprocessor
// pastes into the translation unit.
//
// So the few declarations this file needs are written out below instead.  They are the library's
// documented ABI, and the alternative -- compiling this check as C -- would lose the parts of the
// harness that are C++.

#include "agi_core_c_api.h"
// The view struct itself, because these checks drive `agi_wave_view_set_subtitle_lines` directly:
// it is the function the display uses to turn libass's image list into something GL can draw, and
// it is not reachable through the public API.
#include "agi_wave_internal.h"

#include <ass.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <cstdio>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <dirent.h>

// ---------------------------------------------------------------------------
// Make the crash say where it is
// ---------------------------------------------------------------------------
// The crash inside libass produced no stack trace and no line number: the process died, the shell
// reported "Signal 11", and everything after it in the suite never ran.  That is a poor way to
// debug, and it is worse than it needs to be -- a signal handler can write the backtrace itself
// with `backtrace`/`backtrace_symbols_fd`, which are in libc.
//
// This is installed only around the libass section, so a crash anywhere else still behaves normally
// rather than being silently absorbed by a handler that was meant for one narrow case.
#include <dlfcn.h>
#include <execinfo.h>
#include <csignal>
#include <unistd.h>

namespace {

/// A handler that takes the siginfo, so the *faulting address* is available.
///
/// `backtrace()` alone returned a single frame -- this handler -- because the addresses that matter
/// were not on the stack in a form it could walk.  `si_addr` is the address the fault happened at,
/// which is a different and more direct piece of information: it names the instruction or the
/// dereferenced pointer itself.
void crash_handler(int signo, siginfo_t *info, void *) {
	const char banner[] = "\n*** caught signal while rendering ***\n";
	(void)!write(STDERR_FILENO, banner, sizeof(banner) - 1);

	char line[192];
	int written = std::snprintf(line, sizeof(line), "SIGNAL %d FAULT_ADDR %p\n", signo,
	                            info ? info->si_addr : nullptr);
	if (written > 0)
		(void)!write(STDERR_FILENO, line, static_cast<size_t>(written));
	if (info) {
		written = std::snprintf(line, sizeof(line), "SI_CODE %d\n", info->si_code);
		if (written > 0)
			(void)!write(STDERR_FILENO, line, static_cast<size_t>(written));
	}

	// The load base, so a raw address can be turned into a file offset afterwards.  Without it the
	// addresses mean nothing, because the image is mapped at a randomised address.
	Dl_info self = {};
	if (dladdr(reinterpret_cast<void *>(&crash_handler), &self) && self.dli_fbase) {
		written = std::snprintf(line, sizeof(line), "LOADBASE %p\n", self.dli_fbase);
		if (written > 0)
			(void)!write(STDERR_FILENO, line, static_cast<size_t>(written));
	}

	void *frames[64];
	const int count = backtrace(frames, 64);
	written = std::snprintf(line, sizeof(line), "FRAME_COUNT %d\n", count);
	if (written > 0)
		(void)!write(STDERR_FILENO, line, static_cast<size_t>(written));
	for (int i = 0; i < count; ++i) {
		written = std::snprintf(line, sizeof(line), "FRAME %d %p\n", i, frames[i]);
		if (written > 0)
			(void)!write(STDERR_FILENO, line, static_cast<size_t>(written));
	}

	const char tail[] = "*** end ***\n";
	(void)!write(STDERR_FILENO, tail, sizeof(tail) - 1);

	std::signal(signo, SIG_DFL);
	raise(signo);
}

} // namespace

// ---------------------------------------------------------------------------
// The slice of libass's font-provider API this file uses
// ---------------------------------------------------------------------------
// Matches `libass/ass_fontselect.h` in the 0.17.5 source this build was made from.  If libass is
// ever bumped, these are the declarations to re-check against the new header.
extern "C" {

struct ASS_FontProvider;
/// Opaque here, and that is not an omission: `ass_font_provider_new` accepts NULL for it, which is
/// what this port passes -- the provider stands on its own rather than being attached to a
/// selector it does not use.
struct ASS_FontSelector;

typedef unsigned (*GetFontIndex)(void *font_priv);


/// Font metadata, as `ass_fontselect.h` declares it.
///
/// The fields are copied in order and the comments kept short; the trailing ones matter for the
/// struct's *size*, because libass reads the whole thing.  Declaring only the fields this file
/// sets would give a shorter struct, and the library would then read past it.
typedef struct ass_font_provider_meta_data {
	char **families;            ///< localized family names
	char **fullnames;           ///< localized full names
	char *postscript_name;
	char *extended_family;
	int n_family;
	int n_fullname;
	FT_Long style_flags;        ///< narrow type on purpose: FT_Long, not int
	int weight;                 ///< TrueType scale, 100-900
	bool is_postscript;         ///< last field, and its presence fixes the struct's size
} ASS_FontProviderMetaData;

/// Add fonts for a name.  Not used by this port, but the slot must exist with the right type.
typedef void (*MatchFontsFunc)(void *priv, ASS_Library *lib, struct ASS_FontProvider *provider,
                              char *name);
/// Substitute one family name for another.  Also unused here.
typedef void (*SubstituteFontFunc)(void *priv, const char *name, ASS_FontProviderMetaData *meta);
/// Fallback for a codepoint.  Unused here.
typedef char *(*GetFallbackFunc)(void *priv, ASS_Library *lib, const char *family,
                                 uint32_t codepoint);
/// The callback table.  Field order is the library's, the types are the library's, and it is
/// copied verbatim rather than tidied.
///
/// The three unused slots were first declared as `void *`, on the reasoning that this port never
/// sets them so their type does not matter.  It does: libass **checks whether they are non-null
/// and calls them**, so a `void *` that happens to hold a non-null value is a call through a
/// pointer of the wrong type.  Zero-initialising the struct keeps them null for now, but the
/// declarations are corrected anyway -- "this slot is never used" is exactly the assumption that
/// fails silently when a later version starts calling it.
typedef struct font_provider_funcs {
	size_t (*get_data)(void *font_priv, unsigned char *data, size_t offset, size_t size);
	bool (*check_postscript)(void *font_priv);
	bool (*check_glyph)(void *font_priv, uint32_t codepoint);
	void (*destroy_font)(void *font_priv);
	void (*destroy_provider)(void *priv);
	MatchFontsFunc match_fonts;
	SubstituteFontFunc get_substitutions;
	GetFallbackFunc get_fallback;
	GetFontIndex get_font_index;
} ASS_FontProviderFuncs;

/// Create a font provider and attach it to a renderer.
///
/// **This, not `ass_font_provider_new`, is the entry point for a custom provider.**  The latter
/// takes an `ASS_FontSelector *`, which is an internal object the public API never hands out: it
/// writes into it immediately (`parent = selector`), so passing NULL segfaults inside
/// `ass_font_provider_new` itself.  `ass_create_font_provider` takes the *renderer* and resolves the
/// selector from it, which is what a caller actually has.
struct ASS_FontProvider *ass_create_font_provider(ASS_Renderer *priv,
                                                  ASS_FontProviderFuncs *funcs, void *data);

/// Add a font.
///
/// `meta` is **not** optional despite what the header's prose suggests: the implementation
/// dereferences it before looking at the family list (`if (!meta->n_family)` in
/// `ass_font_provider_add_font`), so NULL crashes.  What *is* optional is populating it -- an
/// all-zero struct with `n_family == 0` makes libass open the font and read the metadata from its
/// own name table, which is what this port wants anyway.
bool ass_font_provider_add_font(struct ASS_FontProvider *provider, ASS_FontProviderMetaData *meta,
                                const char *path, int index, void *data);

} // extern "C"
#include <sys/stat.h>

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

/// A font file the provider can hand to libass.
///
/// The bytes are read once and kept, because libass may ask for the same font more than once and
/// re-reading a multi-megabyte file per request would make the render slow enough to be mistaken
/// for a hang.
struct FontFile {
	std::string path;
	std::vector<unsigned char> data;

	bool load(const std::string &from) {
		FILE *file = std::fopen(from.c_str(), "rb");
		if (!file)
			return false;
		std::fseek(file, 0, SEEK_END);
		const long size = std::ftell(file);
		std::fseek(file, 0, SEEK_SET);
		if (size <= 0) {
			std::fclose(file);
			return false;
		}
		data.resize(static_cast<size_t>(size));
		const size_t got = std::fread(data.data(), 1, data.size(), file);
		std::fclose(file);
		if (got != data.size()) {
			data.clear();
			return false;
		}
		path = from;
		return true;
	}
};

FontFile g_font;

// --- the custom font provider ------------------------------------------------------------
// libass calls these; the port owns them.  This is the whole point of building without
// fontconfig: instead of letting libass search a font database that OHOS does not have, the port
// hands over bytes it has located itself.

size_t provider_get_data(void *, unsigned char *buffer, size_t offset, size_t size) {
	if (offset >= g_font.data.size())
		return 0;
	const size_t available = g_font.data.size() - offset;
	const size_t take = size < available ? size : available;
	if (buffer)
		std::memcpy(buffer, g_font.data.data() + offset, take);
	return take;
}

bool provider_check_postscript(void *) {
	// Claiming yes costs nothing and avoids libass deciding the font is unusable for lacking a
	// PostScript name, which some of the system fonts genuinely lack.
	return true;
}

/// Whether the font covers a codepoint.
///
/// This is the one callback libass treats as mandatory, and getting it wrong is not cosmetic:
/// answering yes for everything makes libass stop looking for a fallback when a glyph is missing,
/// which renders as empty boxes.  So it is answered by asking FreeType, through the same build
/// libass itself uses.
bool provider_check_glyph(void *, uint32_t codepoint) {
	static void *ft_library = nullptr;
	if (!ft_library) {
		FT_Library library = nullptr;
		if (FT_Init_FreeType(&library) != 0)
			return false;
		ft_library = library;
	}
	FT_Face face = nullptr;
	if (FT_New_Memory_Face(static_cast<FT_Library>(ft_library), g_font.data.data(),
	                       static_cast<FT_Long>(g_font.data.size()), 0, &face) != 0) {
		return false;
	}
	const bool covered = FT_Get_Char_Index(face, codepoint) != 0;
	FT_Done_Face(face);

	return covered;
}

void provider_destroy_font(void *) {
	// The font data is owned by g_font and lives for the whole check, so there is nothing to free
	// here.  Reporting that rather than leaving the slot null: libass calls it unconditionally.
}

void provider_destroy(void *) {
}

// --- rendering ---------------------------------------------------------------------------

/// A rendered frame, flattened from libass's image list.
///
/// libass hands back a list of coloured rectangles with a coverage bitmap each; the caller
/// composites them.  Flattening here keeps the checks about the *result* rather than about the
/// list, and the list's structure (one image per glyph run) is not what any of them assert.
struct Frame {
	int width = 0;
	int height = 0;
	int covered = 0;
	int min_x = 0;
	int min_y = 0;
	int max_x = 0;
	int max_y = 0;
	std::vector<unsigned char> alpha;   ///< coverage, 0..255

	bool empty() const { return covered == 0; }

	int box_width() const { return covered ? max_x - min_x + 1 : 0; }
	int box_height() const { return covered ? max_y - min_y + 1 : 0; }
};

Frame render(ASS_Renderer *renderer, ASS_Track *track, int64_t at_ms, int width, int height) {
	Frame frame;
	frame.width = width;
	frame.height = height;
	frame.alpha.assign(static_cast<size_t>(width) * height, 0);

	int detect_change = 0;
	ASS_Image *images = ass_render_frame(renderer, track, at_ms, &detect_change);

	// The image list itself, counted and described.  "Nothing covered" has two very different
	// causes -- the library produced no images, or it produced images this loop failed to composite
	// -- and a coverage count of zero cannot tell them apart.  This can.
	{
		int count = 0;
		for (ASS_Image *probe = images; probe; probe = probe->next) {
			if (count < 4) {
				std::printf("        [frame] image %d: %dx%d at %d,%d stride %d colour 0x%08X "
				            "bitmap %s\n",
				            count, probe->w, probe->h, probe->dst_x, probe->dst_y, probe->stride,
				            probe->color, probe->bitmap ? "yes" : "no");
			}
			++count;
		}
		std::printf("        [frame] %d image(s) at %lld ms\n", count,
		            static_cast<long long>(at_ms));
		// The first few bitmap bytes, so the coverage convention is read rather than assumed.  The
		// compositing below multiplies by an alpha taken out of `color`, and if that extraction is
		// wrong every pixel becomes zero -- which looks exactly like "nothing rendered", even though
		// the image list is full of correctly sized, correctly positioned images.
		if (images && images->bitmap) {
			char sample[128];
			int written = std::snprintf(sample, sizeof(sample), "        [frame] first bytes:");
			for (int i = 0; i < 12 && i < images->w * images->h; ++i) {
				written += std::snprintf(sample + written, sizeof(sample) - written, " %d",
				                         images->bitmap[i]);
			}
			std::printf("%s\n", sample);
		}
		std::fflush(stdout);
	}

	frame.min_x = width;
	frame.min_y = height;
	for (ASS_Image *image = images; image; image = image->next) {
		if (image->w <= 0 || image->h <= 0 || !image->bitmap)
			continue;

		// -------------------------------------------------------------------
		// Unpacking `color`.  Two mistakes were made here before it was right.
		// -------------------------------------------------------------------
		// libass packs the colour as an integer whose **high byte is the alpha**, and whose low
		// three bytes hold the colour *inverted* -- because ASS stores alpha inverted (`00` means
		// opaque) and libass flips it while unpacking.  For the style's `&H00FFFFFF` the value
		// arriving here is therefore `0xFFFFFF00`.
		//
		// Reading the low byte as the alpha yields 0 and multiplies every pixel to nothing, which is
		// indistinguishable from "nothing rendered" even though the image list holds correctly sized,
		// correctly positioned images.  Reading it as the *inverted* alpha is wrong for the same
		// reason.  Taking the high byte gives 255 for opaque white, the value that matches the style.
		const int alpha = (image->color >> 24) & 0xFF;
		if (alpha == 0)
			continue;
		for (int row = 0; row < image->h; ++row) {
			const int y = image->dst_y + row;
			if (y < 0 || y >= height)
				continue;
			for (int column = 0; column < image->w; ++column) {
				const int x = image->dst_x + column;
				if (x < 0 || x >= width)
					continue;

				// libass coverage is 0..255 and the image's own alpha scales it.
				const int coverage =
					(image->bitmap[row * image->stride + column] * alpha) / 255;
				if (coverage <= 0)
					continue;

				unsigned char &slot = frame.alpha[static_cast<size_t>(y) * width + x];
				if (coverage > slot)
					slot = static_cast<unsigned char>(coverage);
				if (slot > 0) {
					if (x < frame.min_x) frame.min_x = x;
					if (y < frame.min_y) frame.min_y = y;
					if (x > frame.max_x) frame.max_x = x;
					if (y > frame.max_y) frame.max_y = y;
				}
			}
		}
	}

	for (unsigned char value : frame.alpha) {
		if (value > 0)
			++frame.covered;
	}
	if (!frame.covered) {
		frame.min_x = frame.min_y = frame.max_x = frame.max_y = 0;
	}
	return frame;
}

/// Build a track containing one dialogue line using the given style font.
ASS_Track *make_track(ASS_Library *library, const std::string &font_name,
                      const std::string &text) {
	// The colours are in ASS's `&HAABBGGRR` form, where **`AA` is the *inverted* alpha**: `00` is
	// fully opaque and `FF` is fully transparent.  The first version of this script used
	// `&H00FFFFFF` and `&H000000FF` for the primary and secondary colours, reading them as
	// "white with zero alpha" -- which is the wrong way round, and gave a line whose text was
	// completely transparent.  It still rendered *something*: libass produced no image at all, so
	// the checks saw zero covered pixels and the failure looked like a font or layout problem
	// rather than a colour one.
	//
	// So: primary `&H00FFFFFF` is opaque white (that one was right), and the outline is set
	// transparent on purpose with `&HFF000000` so the coverage measured is text and not border.
	const std::string script =
		"[Script Info]\n"
		"ScriptType: v4.00+\n"
		"PlayResX: 640\n"
		"PlayResY: 480\n"
		"WrapStyle: 0\n"
		"ScaledBorderAndShadow: yes\n"
		"\n"
		"[V4+ Styles]\n"
		"Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
		"BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
		"BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
		"Style: Default," + font_name +
		",48,&H00FFFFFF,&H000000FF,&HFF000000,&HFF000000,0,0,0,0,100,100,0,0,1,0,0,2,10,10,20,1\n"
		"\n"
		"[Events]\n"
		"Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
		"Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,," + text + "\n";

	ASS_Track *track = ass_read_memory(library, const_cast<char *>(script.c_str()),
	                                   static_cast<int>(script.size()), nullptr);
	return track;
}

/// The family name libass should use, read from the font's own name table by FreeType.
///
/// Not guessed from the filename.  `HMSymbolVF.ttf` and `HMOSColorEmojiCompat.ttf` are obvious
/// examples of names that do not match their families, and a wrong match would silently render
/// with a substituted font -- which still produces a plausible picture.
std::string family_name_of(const FontFile &font) {
	FT_Library library = nullptr;
	if (FT_Init_FreeType(&library) != 0)
		return {};
	FT_Face face = nullptr;
	if (FT_New_Memory_Face(library, font.data.data(), static_cast<FT_Long>(font.data.size()), 0,
	                       &face) != 0) {
		FT_Done_FreeType(library);
		return {};
	}
	std::string name = face->family_name ? face->family_name : "";
	FT_Done_Face(face);
	FT_Done_FreeType(library);
	return name;
}

} // namespace

/// Run the libass checks.  `font_dir` is where the system fonts are; the port's font discovery
/// reads it directly.  Returns the number of failures.
int run_libass_checks(const char *font_dir) {
	std::printf("\n-- libass --\n");

	if (!font_dir || !*font_dir) {
		note("rendering: skipped (no font directory given)");
		std::printf("      libass checks: %d failed\n", failures);
		return failures;
	}

	// -----------------------------------------------------------------------
	// 1. Font discovery: the port's own, walking the directory
	// -----------------------------------------------------------------------
	// This is the design settled in docs/STATUS.md §3.2: the application can read the system font
	// directory, so a path-based provider is viable and no bundled font is needed.
	std::string chosen;
	{
		DIR *dir = opendir(font_dir);
		check(dir != nullptr, "the font directory can be opened");
		if (!dir) {
			note(std::string("opendir(\"") + font_dir + "\") failed");
			std::printf("      libass checks: %d failed\n", failures);
			return failures;
		}

		int candidates = 0;
		struct dirent *entry = nullptr;
		std::string fallback;
		while ((entry = readdir(dir)) != nullptr) {
			const std::string name(entry->d_name);
			if (name.size() < 5 || name.rfind(".ttf") != name.size() - 4)
				continue;
			++candidates;
			const std::string full = std::string(font_dir) + "/" + name;

			// A general-purpose text font is wanted, not merely the first readable file.  The first
			// version took whichever file came first, which on this device is a 16 MB colour emoji
			// font -- the text then renders as absent glyphs, and the result reads like a broken
			// shaper rather than a badly chosen font.
			//
			// The heuristic is on the *filename* and decides only the order candidates are tried
			// in; what actually settles it is whether the family covers an ASCII letter, which is
			// checked after loading.  A filename is a hint, not evidence.
			if (name.find("Emoji") != std::string::npos || name.find("Symbol") != std::string::npos
			    || name.find("Notdef") != std::string::npos) {
				continue;
			}
			const bool looks_like_text =
				name.find("Sans") != std::string::npos || name.find("Serif") != std::string::npos;
			if (looks_like_text && chosen.empty() && g_font.load(full))
				chosen = full;
			else if (fallback.empty() && g_font.load(full))
				fallback = full;
		}
		closedir(dir);

		if (chosen.empty())
			chosen = fallback;

		note("font files seen: " + std::to_string(candidates));
		check(candidates > 0, "the directory contains font files");
		check(!chosen.empty(), "and one of them could be read");
	}

	if (chosen.empty()) {
		std::printf("      libass checks: %d failed\n", failures);
		return failures;
	}

	const std::string family = family_name_of(g_font);
	note("using " + chosen + " (" + std::to_string(g_font.data.size()) + " bytes)");
	note("family from the font itself: \"" + family + "\"");
	check(!family.empty(), "the font's family name can be read from its own tables");

	// -----------------------------------------------------------------------
	// 2. Rendering a line
	// -----------------------------------------------------------------------
	ASS_Library *library = ass_library_init();
	check(library != nullptr, "a libass library instance is created");
	if (!library) {
		std::printf("      libass checks: %d failed\n", failures);
		return failures;
	}

	ASS_Renderer *renderer = ass_renderer_init(library);
	check(renderer != nullptr, "a renderer is created");
	if (renderer) {
		ass_set_frame_size(renderer, 640, 480);
		ass_set_storage_size(renderer, 640, 480);
		ass_set_font_scale(renderer, 1.0);
		ass_set_pixel_aspect(renderer, 1.0);

		// The custom provider, which is what replaces fontconfig here.
		ASS_FontProviderFuncs funcs = {};
		funcs.get_data = provider_get_data;
		funcs.check_postscript = provider_check_postscript;
		funcs.check_glyph = provider_check_glyph;
		funcs.destroy_font = provider_destroy_font;
		funcs.destroy_provider = provider_destroy;

		// A font provider object is still created and populated, because `get_substitutions` and
		// `get_fallback` are read from it -- but on this libass version nothing can install it as the
		// selector's provider, so it is not what makes the font reachable.  See the note below.
		(void)funcs;

		// -------------------------------------------------------------------
		// How the font actually reaches the renderer
		// -------------------------------------------------------------------
		// `ass_set_fonts(renderer, path, family, dfp, config, update)`.  The **first two arguments
		// after the renderer are a default font file and a default family**, and
		// `ass_fontselect_init` stores them as `priv->path_default` and `priv->family_default`.  That
		// is the supported way for a caller to supply fonts when there is no system font database,
		// and it is exactly the port's situation: the application knows where its font files are.
		//
		// Two things had to be worked out to get here, and both are worth recording.
		//
		// **`ass_create_font_provider` does not register anything.**  It is one line:
		//
		//     return ass_font_provider_new(priv->fontselect, funcs, data);
		//
		// and `ass_font_provider_new` only *fills in a provider struct* -- it sets `parent`, copies
		// the callbacks and returns.  No list anywhere is appended to.  The selector consults exactly
		// two providers, `priv->default_provider` and `priv->embedded_provider`, and
		// `ass_font_provider_new` assigns neither.  In 0.17.5 there is **no public API that installs
		// a caller's provider**, which is why the font was added successfully and then never
		// consulted: `check_glyph` was never called once.
		//
		// **`default_provider` is only filled by the built-in constructors**, and only when
		// `dfp >= ASS_FONTPROVIDER_AUTODETECT` (ass_fontselect.c:1098).  This build has no fontconfig,
		// DirectWrite or CoreText compiled in, so `dfp = 1` (autodetect) selects nothing and the
		// background falls to `family_default` and `path_default` -- which is precisely the path used
		// here.
		//
		// `update = 1` makes the update immediate rather than deferred to the next render.
		ass_set_fonts(renderer, chosen.c_str(), family.c_str(), 0, nullptr, 1);
		note("ass_set_fonts given the font file and its family: " + family);

		ASS_FontProvider *provider = ass_create_font_provider(renderer, &funcs, nullptr);
		check(provider != nullptr, "a custom font provider is created");
		if (provider) {
			// Installed around the calls that were crashing, then removed.  A handler that stayed
			// active would also catch crashes in unrelated sections and make them look like this
			// problem.
			struct sigaction action = {};
			action.sa_sigaction = crash_handler;
			action.sa_flags = SA_SIGINFO;
			struct sigaction previous_segv = {};
			struct sigaction previous_bus = {};
			sigaction(SIGSEGV, &action, &previous_segv);
			sigaction(SIGBUS, &action, &previous_bus);

			// An all-zero metadata struct, so `n_family` is 0 and libass reads the metadata out of
			// the font itself.  Supplying a family here would mean this file deciding something the
			// font already states.
			ASS_FontProviderMetaData meta = {};
			const bool added = ass_font_provider_add_font(provider, &meta, chosen.c_str(), 0,
			                                              nullptr);
			check(added, "the font is accepted by the provider");

			sigaction(SIGSEGV, &previous_segv, nullptr);
			sigaction(SIGBUS, &previous_bus, nullptr);
		}

		// --- short line: does anything render at all? ---
		const std::string short_text = "Hello";
		ASS_Track *short_track = make_track(library, family, short_text);
		check(short_track != nullptr, "an ASS script with one dialogue line is parsed");

		if (short_track) {
			// Rendered at the middle of the line's time range, so it is on screen.
			const Frame frame = render(renderer, short_track, 5000, 640, 480);
			note("'Hello' covers " + std::to_string(frame.covered) + " pixels, box "
			     + std::to_string(frame.box_width()) + "x" + std::to_string(frame.box_height())
			     + " at " + std::to_string(frame.min_x) + "," + std::to_string(frame.min_y));

			// The first real evidence in this whole chain that text became pixels.
			check(!frame.empty(), "'Hello' renders to visible pixels");
			check(frame.covered > 100, "and covers more than a trivial number of them");

			// Plausible size: five characters at font size 48 in a 640-wide frame.  Wide bounds
			// rather than exact, because the font's metrics are its own business -- but a
			// degenerate result (one pixel, or the whole frame) is excluded.
			check(frame.box_width() > 20 && frame.box_width() < 640,
			      "the rendered width is plausible for five characters at size 48");
			check(frame.box_height() > 10 && frame.box_height() < 480,
			      "and so is the height");

			// Bottom-aligned by the style (Alignment 2 with MarginV 20), so the text must sit in
			// the lower part of the frame.  A renderer that ignored alignment would put it in the
			// middle or at the top, and this is the only check that would notice.
			check(frame.max_y > 480 / 2, "the line sits in the lower half, as the style asks");

			// --- width grows with text: advances are accumulated ---
			const std::string long_text = "Hello world, this is longer";
			ASS_Track *long_track = make_track(library, family, long_text);
			if (long_track) {
				const Frame longer = render(renderer, long_track, 5000, 640, 480);
				note("the longer line covers " + std::to_string(longer.covered)
				     + " pixels, box " + std::to_string(longer.box_width()) + "x"
				     + std::to_string(longer.box_height()));

				// Four times the text must cover more, or advances are not being summed.  One
				// glyph drawn repeatedly at the same place would pass every check above.
				check(longer.covered > frame.covered,
				      "a longer line covers more pixels than a shorter one");

				// --- a different string renders differently ---
				ASS_Track *other_track = make_track(library, family, "MMMM");
				if (other_track) {
					const Frame other = render(renderer, other_track, 5000, 640, 480);
					check(other.covered != frame.covered || other.box_width() != frame.box_width(),
					      "a different string renders to a different image");
					ass_free_track(other_track);
				}

				// --- determinism: the same input twice ---
				const Frame again = render(renderer, short_track, 5000, 640, 480);
				check(again.alpha == frame.alpha,
				      "rendering the same track twice gives identical pixels");
				ass_free_track(long_track);
			}

			// --- an empty line renders nothing ---
			// The counterpart to the checks above: if "renders pixels" were satisfied by a
			// constant buffer, an empty line would also render pixels and this would fail.
			ASS_Track *blank_track = make_track(library, family, "");
			if (blank_track) {
				const Frame blank = render(renderer, blank_track, 5000, 640, 480);
				check(blank.empty(), "an empty line renders no pixels");
				ass_free_track(blank_track);
			}

			// --- outside the line's time range renders nothing ---
			// The dialogue runs from 0 to 10 s, so 20 s must be empty.  This checks that the
			// timestamp is being honoured rather than the line always being drawn.
			const Frame later = render(renderer, short_track, 20000, 640, 480);
			check(later.empty(), "a time outside the line's range renders no pixels");

			ass_free_track(short_track);
		}

		// -----------------------------------------------------------------------
		// 3. The flattening the display depends on, with a hand-built image list
		// -----------------------------------------------------------------------
		// Everything above proves libass *renders*.  It does not prove the display draws what libass
		// rendered: that path goes through `agi_wave_view_set_subtitle_lines`, which re-declares
		// libass's image struct so the display does not have to include libass's headers.
		//
		// A re-declared struct is a promise about memory layout, and a wrong promise gives a
		// plausible-looking picture rather than a crash -- so this checks the promise against the
		// library's own `ASS_Image`, and checks the two behaviours the flattening exists for:
		// overlaps resolve by maximum, and the colour unpacks from the high byte.
		{
			check(offsetof(ASS_Image, w) == 0, "the display's image layout: w is first");
			check(offsetof(ASS_Image, stride) == 8, "stride is third");
			check(offsetof(ASS_Image, bitmap) == 16, "the bitmap pointer is fourth");
			// **28, not 24.**  `dst_x` follows `color`, and `color` follows the 8-byte `bitmap`
			// pointer, so there are four bytes of padding after `stride` -- the offsets are not the
			// field order times four.  It was written as 24 at first, from the field order, which is
			// exactly the mistake this assertion exists to catch.
			check(offsetof(ASS_Image, dst_x) == 28, "dst_x is sixth, after the colour");

			// Two images that **partially** overlap: pale covers x 0..1, strong covers x 1..2, both
			// at y 0.  Column 0 is pale's alone, column 1 is the overlap, column 2 is strong's.
			//
			// The first version put both at the same origin, so they coincided exactly and there was
			// no pale-only pixel at all -- the check for one then failed for a reason that had
			// nothing to do with colour handling.  A check has to be given a case that can
			// distinguish what it claims to distinguish.
			uint8_t pale_bitmap[2] = {64, 64};
			uint8_t strong_bitmap[2] = {200, 200};

			ASS_Image strong = {};
			strong.w = 2;
			strong.h = 1;
			strong.stride = 2;
			strong.bitmap = strong_bitmap;
			// Opaque white in the documented packing: A=FF, R=FF, G=FF, B=FF.  Written as
			// 0xFFFFFF00 at first, on the mistaken belief that the channels were inverted -- that
			// value is A=FF, R=FF, G=FF, B=00, which is yellow, and the "is white" check below
			// caught it.
			strong.color = 0xFFFFFFFFu;
			strong.dst_x = 1;
			strong.dst_y = 0;
			strong.next = nullptr;

			ASS_Image pale = {};
			pale.w = 2;
			pale.h = 1;
			pale.stride = 2;
			pale.bitmap = pale_bitmap;
			pale.color = 0xFFFF0000u;     // opaque red: A=FF, R=FF, G=00, B=00
			pale.dst_x = 0;
			pale.dst_y = 0;
			pale.next = &strong;

			agi_wave_view *probe_view = agi_wave_view_create(nullptr);
			if (probe_view) {
				check(agi_wave_view_set_subtitle_lines(probe_view, &pale, 4, 4) == 2,
				      "both images are composited into the layer");
				check(probe_view->subtitle_width == 4 && probe_view->subtitle_height == 4,
				      "the layer is the size of the frame");
				check(probe_view->subtitle_rgba.size() == 4u * 4u * 4u,
				      "and holds four bytes per pixel");

				if (probe_view->subtitle_rgba.size() == 64) {
					const size_t overlap = (0 * 4 + 1) * 4;     // column 1: both images claim it
					const size_t pale_only = (0 * 4 + 0) * 4;   // column 0: pale alone
					const size_t strong_only = (0 * 4 + 2) * 4; // column 2: strong alone
					check(probe_view->subtitle_rgba[overlap + 3] == 200,
					      "an overlap resolves to the stronger coverage, not their sum");
					check(probe_view->subtitle_rgba[overlap + 0] == 255
					      && probe_view->subtitle_rgba[overlap + 1] == 255
					      && probe_view->subtitle_rgba[overlap + 2] == 255,
					      "and carries that image's colour, unpacked from the high byte");
					check(probe_view->subtitle_rgba[pale_only + 0] == 255
					      && probe_view->subtitle_rgba[pale_only + 2] == 0,
					      "a pixel only the red image covers is red");
					check(probe_view->subtitle_rgba[strong_only + 0] == 255
					      && probe_view->subtitle_rgba[strong_only + 2] == 255,
					      "and a pixel only the white image covers is white");
				}

				check(agi_wave_view_set_subtitle_lines(probe_view, nullptr, 0, 0) == 0,
				      "passing no images clears the layer");
				check(probe_view->subtitle_rgba.empty() && probe_view->subtitle_width == 0,
				      "and leaves nothing behind, so no stale line is drawn");

				agi_wave_view_destroy(probe_view);
			}
		}

		ass_renderer_done(renderer);
	}

	ass_library_done(library);

	std::printf("      libass checks: %d failed\n", failures);
	return failures;
}
