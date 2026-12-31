// Aegisub on OHOS -- rendering a subtitle line into a layer the display can draw.
//
// ## Where this sits
//
// `docs/STATUS.md` §3.6 established that libass renders correctly here, and §3.7 that the GL layer
// draws a flattened RGBA layer correctly.  This file is what connects the two inside the
// application: it owns a libass renderer, keeps it between calls, and hands the display a finished
// layer.
//
// ## Why the renderer is kept, not rebuilt
//
// Building a libass renderer means finding a font, reading its name table and rasterising a first
// glyph -- far too much to repeat per frame.  But an `ASS_Track` is bound to one script, so a
// *different* script does need a new track.  So the two have different lifetimes:
//
//   * the library and renderer live for the life of the module;
//   * the track is rebuilt only when the script text changes, compared by content rather than by
//     pointer, because the caller may pass a fresh string each time.
//
// ## Why libass is driven from C++ rather than from ArkTS
//
// The provider's font handling, the image list's layout and the flattening are all things ArkTS
// would have to reproduce exactly, in a language with no way to check them.  Instead ArkTS passes
// text in and gets pixels back.

#include "agi_core_c_api.h"
#include "agi_subtitle_render.h"
#include "agi_font_store.h"
#include "agi_wave_internal.h"

#include <ass.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <dirent.h>

#include <algorithm>
#include <strings.h>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {

struct LocalFace { std::string name; std::string path; };

/// Everything the renderer needs kept between frames.
struct SubtitleRender {
	ASS_Library *library = nullptr;
	ASS_Renderer *renderer = nullptr;
	/// The track for `script`, valid only while `script` is unchanged.
	ASS_Track *track = nullptr;
	std::string script;
	/// Where the font files are, as chosen by the caller.
	std::string font_dir;
	/// The font handed to libass, and the family name read out of the font itself.
	std::string font_path;
	std::string family;
	std::vector<LocalFace> fonts;
	font_store::Store imported;
	std::vector<std::string> registered;
	agi_wave_view *view = nullptr;
	/// The frame size last given to libass, so it is only reset when it actually changes.
	int32_t frame_width = 0;
	int32_t frame_height = 0;

	std::mutex mutex;
};

SubtitleRender g_subtitle;

/// Read a whole file, returning false when it cannot be read.
bool read_file(const std::string &path, std::vector<unsigned char> &out) {
	FILE *file = std::fopen(path.c_str(), "rb");
	if (!file)
		return false;
	std::fseek(file, 0, SEEK_END);
	const long size = std::ftell(file);
	std::fseek(file, 0, SEEK_SET);
	if (size <= 0 || size > 64 * 1024 * 1024) {
		std::fclose(file);
		return false;
	}
	out.resize(static_cast<size_t>(size));
	const size_t got = std::fread(out.data(), 1, out.size(), file);
	std::fclose(file);
	return got == out.size();
}

// Build a catalogue from actual scalable faces, not file names. Keep the
// Chinese fallback first so the UI can explain substitution without editing ASS.
int priority(const std::string &file) {
	static const char *order[] = { "HarmonyOS_Sans_SC.ttf", "FZKaiT-SC.ttf", "FZFangS-SC.ttf",
		"FZHeiT-SC-Regular.ttf", "FZYuanT-SC-Regular.ttf", "KaiT-SC.ttf", "HarmonyOS_Sans.ttf" };
	int i = 0;
	for (auto name : order) { if (file == name) return i; ++i; }
	return file.find("Regular") == std::string::npos ? i + 1 : i;
}

void scan_fonts(SubtitleRender &state) {
	if (!state.fonts.empty()) return;
	const std::string dir = state.font_dir.empty() ? "/system/fonts" : state.font_dir;
	DIR *handle = opendir(dir.c_str());
	std::vector<std::string> files;
	while (auto entry = handle ? readdir(handle) : nullptr) {
		std::string name(entry->d_name);
		if ((name.ends_with(".ttf") || name.ends_with(".otf") || name.ends_with(".ttc")) &&
			name.find("Emoji") == std::string::npos && name.find("Symbol") == std::string::npos)
			files.push_back(name);
	}
	if (handle) closedir(handle);
	std::sort(files.begin(), files.end(), [](auto const &a, auto const &b) {
		return priority(a) != priority(b) ? priority(a) < priority(b) : a < b;
	});
	FT_Library ft = nullptr;
	if (FT_Init_FreeType(&ft)) return;
	std::vector<LocalFace> latin;
	for (auto const &file : files) {
		const std::string path = dir + "/" + file;
		FT_Face face = nullptr;
		if (FT_New_Face(ft, path.c_str(), 0, &face)) continue;
		// Noto CJK collections usually put Japanese first; prefer the Simplified Chinese face.
		if (file.ends_with(".ttc") && face->num_faces > 1) {
			const FT_Long count = std::min<FT_Long>(face->num_faces, 32);
			for (FT_Long i = 1; i < count; ++i) {
				FT_Face candidate = nullptr;
				if (FT_New_Face(ft, path.c_str(), i, &candidate)) continue;
				if (candidate->family_name && std::string(candidate->family_name).ends_with(" CJK SC") &&
				    FT_Get_Char_Index(candidate, 0x4E2D)) {
					FT_Done_Face(face);
					face = candidate;
					break;
				}
				FT_Done_Face(candidate);
			}
		}
		if (face->family_name && FT_IS_SCALABLE(face) && FT_Get_Char_Index(face, 'A') &&
			!(face->style_flags & (FT_STYLE_FLAG_BOLD | FT_STYLE_FLAG_ITALIC))) {
			std::string family(face->family_name);
			if (!family.empty() && family.find_first_of(",\r\n") == std::string::npos) {
				if (FT_Get_Char_Index(face, 0x4E2D) && FT_Get_Char_Index(face, 0x6587))
					state.fonts.push_back({family, path});
				else if (FT_Get_Char_Index(face, 'z'))
					latin.push_back({family, path});
			}
		}
		FT_Done_Face(face);
	}
	FT_Done_FreeType(ft);
	state.fonts.insert(state.fonts.end(), latin.begin(), latin.end());
	for (const auto &copy : state.imported.copies) {
		if (!copy.name.empty()) state.fonts.push_back({copy.name, copy.path});
	}
	if (!state.fonts.empty()) {
		state.font_path = state.fonts.front().path;
		state.family = state.fonts.front().name;
	}
}

void clear_renderer(SubtitleRender &s) {
	if (s.renderer) ass_renderer_done(s.renderer);
	s.renderer = nullptr;
	if (s.library) ass_clear_fonts(s.library);
	s.registered.clear();
	s.frame_width = s.frame_height = 0;
}

// Load the selected families only. Releasing old fonts requires disposing of
// the renderer first, as its FreeType faces point into library-owned memory.
bool prepare_fonts(SubtitleRender &s) {
	scan_fonts(s);
	if (s.fonts.empty()) return false;
	std::vector<std::string> required { s.font_path };
	for (int i = 0; i < s.track->n_styles; ++i) {
		const char *name = s.track->styles[i].FontName;
		if (!name || !*name) continue;
		if (*name == '@') ++name;
		for (const auto &font : s.fonts) {
			if (strcasecmp(name, font.name.c_str()) != 0) continue;
			if (std::find(required.begin(), required.end(), font.path) == required.end())
				required.push_back(font.path);
			break;
		}
	}
	// Also honor explicit inline font tags when they name known local faces.
	for (const auto &font : s.fonts) {
		if (s.script.find("\\fn" + font.name) == std::string::npos) continue;
		if (std::find(required.begin(), required.end(), font.path) == required.end()) required.push_back(font.path);
	}
	if (s.renderer && required == s.registered) return true;
	clear_renderer(s);
	std::vector<unsigned char> bytes;
	size_t budget = 160 * 1024 * 1024;
	for (const auto &path : required) {
		if (!s.imported.dir.empty() && path.starts_with(s.imported.dir + "/")) {
			const auto &copies = s.imported.copies;
			auto it = std::find_if(copies.begin(), copies.end(), [&path](const auto &copy) { return copy.path == path; });
			if (it == copies.end() || !s.imported.read_slot(it->slot, budget, bytes)) return false;
		} else if (!read_file(path, bytes) || bytes.size() > budget) return false;
		budget -= bytes.size();
		ass_add_font(s.library, path.c_str(), reinterpret_cast<const char *>(bytes.data()), static_cast<int>(bytes.size()));
	}
	s.renderer = ass_renderer_init(s.library);
	if (!s.renderer) return false;
	ass_set_pixel_aspect(s.renderer, 1.0);
	ass_set_fonts(s.renderer, s.font_path.c_str(), s.family.c_str(), ASS_FONTPROVIDER_NONE, nullptr, 1);
	s.registered = std::move(required);
	return true;
}

bool ensure_ready(SubtitleRender &s, const char *script, std::string &error) {
	if (!s.library) s.library = ass_library_init();
	if (!s.library) { error = "font engine initialization failed"; return false; }
	if (s.track && s.renderer && s.script == script) return true;
	ASS_Track *next = ass_read_memory(s.library, const_cast<char *>(script), std::strlen(script), nullptr);
	if (!next) { error = "the script could not be parsed"; return false; }
	if (s.track) ass_free_track(s.track);
	s.track = next;
	s.script = script;
	if (!prepare_fonts(s)) { error = "could not prepare subtitle fonts"; return false; }
	return true;
}

void invalidate_fonts(SubtitleRender &s) {
	clear_renderer(s);
	s.fonts.clear();
	s.font_path.clear();
	s.family.clear();
}

} // namespace

// First line: +[new family] or -error. Rows: slot TAB family. An invalid
// private copy has an empty family; it can be removed but never rendered.
const char *agi_subtitle_font_store(const char *base, const char *action, int32_t value) try {
	auto &s = g_subtitle;
	std::lock_guard<std::mutex> lock(s.mutex);
	auto &store = s.imported;
	const bool first = store.dir.empty();
	if (!base || !action || !store.open_dir(base)) return "-无法打开应用字体目录";
	if (first && !store.copies.empty()) invalidate_fonts(s);
	static thread_local std::string result;
	result = "+";
	if (!strcmp(action, "add")) {
		std::vector<unsigned char> bytes;
		if (!font_store::read_bytes(value, font_store::single, bytes)) return "-文件无法读取或超过 32 MiB";
		auto name = font_store::inspect_face(bytes);
		if (name.empty()) return "-无效或不支持的 TTF / OTF 字体";
		scan_fonts(s);
		for (const auto &font : s.fonts)
			if (!strcasecmp(font.name.c_str(), name.c_str())) return "-本机已有同名字体，请直接选择或先移除旧副本";
		size_t total = bytes.size();
		for (const auto &copy : store.copies) total += copy.size;
		if (store.copies.size() >= font_store::slots || total > font_store::quota)
			return "-字体库上限为 16 个、共 96 MiB，请先移除部分副本";
		if (!store.save(bytes, name)) return "-无法保存字体，请检查可用空间";
		invalidate_fonts(s);
		result += name;
	} else if (!strcmp(action, "remove")) {
		if (!store.remove(value)) return "-无法移除字体副本";
		invalidate_fonts(s);
	} else if (strcmp(action, "list")) return "-未知字体操作";
	for (const auto &copy : store.copies)
		result += "\n" + std::to_string(copy.slot) + "\t" + copy.name;
	return result.c_str();
} catch (...) {
	return "-字体操作失败";
}

const char *agi_subtitle_font_names() {
	std::lock_guard<std::mutex> lock(g_subtitle.mutex);
	scan_fonts(g_subtitle);
	static thread_local std::string result;
	result.clear();
	for (const auto &font : g_subtitle.fonts) {
		if (!result.empty()) result += '\n';
		result += font.name;
	}
	return result.c_str();
}

int32_t agi_subtitle_render_available(void) {
	return g_subtitle.library != nullptr ? 1 : 0;
}

int32_t agi_subtitle_render_frame(const char *script, int64_t at_ms, int32_t width, int32_t height) {
	if (!script || !*script)
		return -1;
	if (width <= 0 || height <= 0)
		return -1;

	std::lock_guard<std::mutex> lock(g_subtitle.mutex);

	std::string error;
	if (!ensure_ready(g_subtitle, script, error)) {
		std::printf("[subtitle] %s\n", error.c_str());
		std::fflush(stdout);
		return -1;
	}

	// The frame size can change (rotation), and it costs nothing to keep it current.
	if (g_subtitle.frame_width != width || g_subtitle.frame_height != height) {
		ass_set_frame_size(g_subtitle.renderer, width, height);
		ass_set_storage_size(g_subtitle.renderer, width, height);
		g_subtitle.frame_width = width;
		g_subtitle.frame_height = height;
	}

	if (!g_subtitle.view)
		g_subtitle.view = agi_wave_view_create(nullptr);
	if (!g_subtitle.view)
		return -1;

	int detect_change = 0;
	ASS_Image *images = ass_render_frame(g_subtitle.renderer, g_subtitle.track, at_ms,
	                                     &detect_change);

	// libass returns RRGGBBTT (0 = opaque), in back-to-front paint order.
	// ArkUI PixelMap with PREMUL expects premultiplied RGBA. Source-over keeps
	// antialiasing, outline and shadow distinct, including inline colour changes.
	auto &view = *g_subtitle.view;
	auto &layer = view.subtitle_rgba;
	view.subtitle_width = images ? width : 0;
	view.subtitle_height = images ? height : 0;
	if (!images) { layer.clear(); return 0; }
	layer.assign(static_cast<size_t>(width) * height * 4, 0);
	int count = 0;
	for (auto im = images; im; im = im->next) {
		if (!im->bitmap || im->w <= 0 || im->h <= 0) continue;
		++count;
		const unsigned opacity = 255 - (im->color & 255);
		const unsigned rgb[] = { im->color >> 24, (im->color >> 16) & 255, (im->color >> 8) & 255 };
		for (int row = 0; row < im->h; ++row) {
			const int y = im->dst_y + row;
			if (y < 0 || y >= height) continue;
			const auto *mask = im->bitmap + static_cast<size_t>(row) * im->stride;
			for (int col = 0; col < im->w; ++col) {
				const int x = im->dst_x + col;
				if (x < 0 || x >= width || !mask[col]) continue;
				const unsigned a = (mask[col] * opacity + 127) / 255;
				auto *dst = &layer[(static_cast<size_t>(y) * width + x) * 4];
				for (int i = 0; i < 3; ++i)
					dst[i] = (rgb[i] * a + dst[i] * (255 - a) + 127) / 255;
				dst[3] = a + (dst[3] * (255 - a) + 127) / 255;
			}
		}
	}
	return count;
}

const uint8_t *agi_subtitle_layer_data(int32_t *width, int32_t *height) {
	if (width)
		*width = 0;
	if (height)
		*height = 0;
	if (!g_subtitle.view || g_subtitle.view->subtitle_rgba.empty())
		return nullptr;
	if (width)
		*width = g_subtitle.view->subtitle_width;
	if (height)
		*height = g_subtitle.view->subtitle_height;
	return g_subtitle.view->subtitle_rgba.data();
}

const char *agi_subtitle_font_family(void) {
	return g_subtitle.family.empty() ? nullptr : g_subtitle.family.c_str();
}

int32_t agi_subtitle_layer_measure(int32_t *covered, int32_t *min_x, int32_t *min_y, int32_t *max_x,
                                   int32_t *max_y) {
	if (covered)
		*covered = 0;
	if (min_x)
		*min_x = 0;
	if (min_y)
		*min_y = 0;
	if (max_x)
		*max_x = 0;
	if (max_y)
		*max_y = 0;

	if (!g_subtitle.view)
		return 0;
	const std::vector<uint8_t> &layer = g_subtitle.view->subtitle_rgba;
	const int32_t width = g_subtitle.view->subtitle_width;
	const int32_t height = g_subtitle.view->subtitle_height;
	if (layer.empty() || width <= 0 || height <= 0)
		return 0;

	int32_t count = 0;
	int32_t lo_x = width;
	int32_t lo_y = height;
	int32_t hi_x = -1;
	int32_t hi_y = -1;
	for (int32_t y = 0; y < height; ++y) {
		for (int32_t x = 0; x < width; ++x) {
			// Alpha is the coverage: colour is in RGB, so a pixel with colour but no coverage must
			// not count, or the measurement would report text everywhere the white background sits.
			if (layer[(static_cast<size_t>(y) * width + x) * 4 + 3] == 0)
				continue;
			++count;
			if (x < lo_x) lo_x = x;
			if (y < lo_y) lo_y = y;
			if (x > hi_x) hi_x = x;
			if (y > hi_y) hi_y = y;
		}
	}

	if (count > 0) {
		if (min_x) *min_x = lo_x;
		if (min_y) *min_y = lo_y;
		if (max_x) *max_x = hi_x;
		if (max_y) *max_y = hi_y;
	}
	if (covered)
		*covered = count;
	return count;
}

int32_t agi_subtitle_layer_dump(const char *path) {
	if (!path || !*path || !g_subtitle.view)
		return 0;
	const std::vector<uint8_t> &layer = g_subtitle.view->subtitle_rgba;
	const int32_t width = g_subtitle.view->subtitle_width;
	const int32_t height = g_subtitle.view->subtitle_height;
	if (layer.empty() || width <= 0 || height <= 0)
		return 0;

	// A plain PGM: header plus one byte per pixel.  No encoder, and any viewer reads it.
	//
	// Written because the *contents* of the layer were the one thing never looked at directly.  The
	// measurement says how many pixels are covered and where they are, which is enough to prove text
	// exists -- but not enough to tell white-on-transparent from black-on-transparent, and a fully
	// black layer would satisfy every count while drawing nothing visible.
	FILE *file = std::fopen(path, "wb");
	if (!file)
		return 0;
	std::fprintf(file, "P5\n%d %d\n255\n", width, height);
	for (size_t i = 0; i < layer.size(); i += 4)
		std::fputc(layer[i + 3], file);
	std::fclose(file);
	return 1;
}

void agi_subtitle_render_set_font_dir(const char *dir) {
	std::lock_guard<std::mutex> lock(g_subtitle.mutex);
	const std::string next = dir ? dir : "";
	if (next == g_subtitle.font_dir)
		return;
	// A different directory invalidates the chosen font, so it is re-chosen on the next frame.
	g_subtitle.font_dir = next;
	invalidate_fonts(g_subtitle);
}
