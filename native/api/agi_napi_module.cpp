// Aegisub on OHOS -- NAPI module exposing the subtitle core to ArkTS.
//
// This is the only file that knows about both NAPI and the C API, and it is
// intentionally thin: every entry point marshals arguments, calls one
// agi_* function, and converts the result.  All subtitle logic stays in C++.
//
// The module is registered as "libaegisub_ohos.so" (see CMakeLists.txt) and
// imported from ArkTS as:
//
//     import aegisub from 'libaegisub_ohos.so';
//
// Document handles stay on the UI thread. Isolated decodePeaks and serialized
// renderSubtitleLine jobs exchange only values and pixel or peak buffers.

#include "agi_core_c_api.h"
#include "provider_avcodec.h"

/// Declared in api/agi_font_selftest.cpp.  Declared here rather than in the public header because
/// it is a diagnostic entry point, not part of the API the application programs against.
char *agi_font_access_report(const char *scratch_dir, const char *bundled_font);
#include "agi_audio_selftest.h"
#include "agi_video_selftest.h"
// The libass-backed renderer.  A narrow C interface on purpose: this file is the only one that has
// to know libass exists, and even it does not include libass's headers.
#include "agi_subtitle_render.h"
#include "agi_gl_probe.h"
#include "agi_wave_internal.h"

// Declared here rather than in a header because it exists only for the probe bisect inside
// `agi_wave_render_draw`, and a header entry would suggest it is part of the renderer API.
extern "C" void agi_wave_render_set_probe_frame(int64_t frame);
extern "C" void agi_wave_render_set_subtitle_geometry(int32_t on);

// For OH_NativeXComponent and OH_ArkUI_GetNodeHandleFromNapiValue, which is how the
// waveform view reaches its surface.
#include <ace/xcomponent/native_interface_xcomponent.h>
#include <arkui/native_node_napi.h>
#include "log_ohos.h"

#include <napi/native_api.h>

#include <cstdio>
#include <memory>
#include <cstring>
#include <string>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// Small NAPI helpers
// ---------------------------------------------------------------------------

// Include space for the terminator and reject truncated conversions instead of
// silently treating a failed read as an empty document or a default extension.
bool read_string(napi_env env, napi_value value, std::string &out, bool optional = false) {
	if (!value) return optional;
	napi_valuetype type = napi_undefined;
	if (napi_typeof(env, value, &type) != napi_ok) return false;
	if (type == napi_undefined || type == napi_null) return optional;
	if (type != napi_string) return false;

	size_t len = 0;
	if (napi_get_value_string_utf8(env, value, nullptr, 0, &len) != napi_ok || len >= out.max_size())
		return false;
	try {
		out.resize(len + 1, '\0');
	}
	catch (...) {
		return false;
	}
	size_t written = 0;
	if (napi_get_value_string_utf8(env, value, out.data(), out.size(), &written) != napi_ok || written != len)
		return false;
	out.resize(written);
	return out.find('\0') == std::string::npos;
}

/// Read a string argument, or return "" when it is absent/undefined/null.
std::string get_string(napi_env env, napi_value value) {
	std::string out;
	if (!read_string(env, value, out)) return {};
	return out;
}

/// Read a numeric argument, falling back when it is missing or of the wrong type.
///
/// CRITICAL: napi_get_value_int32()/int64()/double() **segfault on `undefined`**
/// on this platform -- they do not return an error the way the documentation
/// suggests.  ArkTS passes `undefined` for every omitted optional argument, so a
/// `if (!value)` guard is not enough: `undefined` is not null.  That was a real
/// crash measured on the emulator (SIGSEGV through
/// napi_get_value_int32 -> JSValueRef::GetValueInt32, reason "Cpp Crash"), and it
/// affected every optional parameter in the module, not just the one call site.
///
/// The type is therefore always checked before the value is read.
bool is_number(napi_env env, napi_value value) {
	if (!value)
		return false;
	napi_valuetype type = napi_undefined;
	if (napi_typeof(env, value, &type) != napi_ok)
		return false;
	return type == napi_number;
}

int32_t get_int32(napi_env env, napi_value value, int32_t fallback = 0) {
	if (!is_number(env, value))
		return fallback;
	int32_t out = fallback;
	if (napi_get_value_int32(env, value, &out) != napi_ok)
		return fallback;
	return out;
}

int64_t get_int64(napi_env env, napi_value value, int64_t fallback = 0) {
	if (!is_number(env, value))
		return fallback;
	int64_t out = fallback;
	if (napi_get_value_int64(env, value, &out) != napi_ok)
		return fallback;
	return out;
}

double get_double(napi_env env, napi_value value, double fallback = 0.0) {
	if (!is_number(env, value))
		return fallback;
	double out = fallback;
	if (napi_get_value_double(env, value, &out) != napi_ok)
		return fallback;
	return out;
}

/// Booleans need their own reader: napi_get_value_int32() fails on a JS boolean,
/// so using it for `bold`/`italic`/... would silently always report false.
bool get_bool(napi_env env, napi_value value, bool fallback = false) {
	if (!value)
		return fallback;

	napi_valuetype type = napi_undefined;
	if (napi_typeof(env, value, &type) != napi_ok)
		return fallback;

	if (type == napi_boolean) {
		bool out = fallback;
		if (napi_get_value_bool(env, value, &out) != napi_ok)
			return fallback;
		return out;
	}

	// Tolerate numbers and strings so that a caller passing 1/0 or "true" works.
	if (type == napi_number)
		return get_int32(env, value) != 0;

	std::string text = get_string(env, value);
	return text == "true" || text == "1";
}

napi_value make_string(napi_env env, const char *s) {
	napi_value out = nullptr;
	napi_create_string_utf8(env, s ? s : "", NAPI_AUTO_LENGTH, &out);
	return out;
}

napi_value make_int32(napi_env env, int32_t v) {
	napi_value out = nullptr;
	napi_create_int32(env, v, &out);
	return out;
}

napi_value make_int64(napi_env env, int64_t v) {
	napi_value out = nullptr;
	napi_create_int64(env, v, &out);
	return out;
}

napi_value make_double(napi_env env, double v) {
	napi_value out = nullptr;
	napi_create_double(env, v, &out);
	return out;
}

napi_value make_bool(napi_env env, bool v) {
	napi_value out = nullptr;
	napi_get_boolean(env, v, &out);
	return out;
}

void set(napi_env env, napi_value obj, const char *key, napi_value value) {
	napi_set_named_property(env, obj, key, value);
}

void set_string(napi_env env, napi_value obj, const char *key, const char *value) {
	set(env, obj, key, make_string(env, value));
}

void set_int32(napi_env env, napi_value obj, const char *key, int32_t value) {
	set(env, obj, key, make_int32(env, value));
}

void set_int64(napi_env env, napi_value obj, const char *key, int64_t value) {
	set(env, obj, key, make_int64(env, value));
}

void set_double(napi_env env, napi_value obj, const char *key, double value) {
	set(env, obj, key, make_double(env, value));
}

void set_bool(napi_env env, napi_value obj, const char *key, bool value) {
	set(env, obj, key, make_bool(env, value));
}

/// Build the { ok, error } envelope used by every mutating entry point.
napi_value make_status(napi_env env, agi_status status) {
	napi_value out = nullptr;
	napi_create_object(env, &out);
	const bool ok = status == AGI_OK;
	set_bool(env, out, "ok", ok);
	set_int32(env, out, "code", static_cast<int32_t>(status));
	set_string(env, out, "error", ok ? "" : agi_last_error());
	return out;
}

/// Unwrap a document handle.  Throws a JS error when the argument is not one.
agi_doc *unwrap_doc(napi_env env, napi_value value, bool required = true) {
	void *data = nullptr;
	if (napi_unwrap(env, value, &data) != napi_ok || data == nullptr) {
		if (required) {
			napi_throw_type_error(env, nullptr, "argument is not an Aegisub document");
		}
		return nullptr;
	}
	return static_cast<agi_doc *>(data);
}

/// Wrap a freshly created document, taking ownership.
napi_value wrap_doc(napi_env env, agi_doc *doc) {
	if (!doc) {
		napi_throw_error(env, nullptr, agi_last_error()[0] ? agi_last_error() : "could not create document");
		return nullptr;
	}

	napi_value obj = nullptr;
	if (napi_create_object(env, &obj) != napi_ok ||
	    napi_wrap(env, obj, doc,
	              [](napi_env, void *data, void *) { agi_doc_free(static_cast<agi_doc *>(data)); },
	              nullptr, nullptr) != napi_ok) {
		agi_doc_free(doc);
		napi_throw_error(env, nullptr, "无法创建字幕文档句柄");
		return nullptr;
	}
	return obj;
}

// ---------------------------------------------------------------------------
// Module-level functions
// ---------------------------------------------------------------------------

napi_value js_version(napi_env env, napi_callback_info) {
	return make_string(env, agi_version());
}

/// lastError(): why the last call that reports failure failed.
///
/// The C API documents `agi_last_error()` as the companion of every null or negative return, and nothing
/// was exposing it.  The cost showed up on a real device: opening a video the platform cannot decode
/// returns null, and with no way to ask why, the interface could only say that nothing happened -- which is
/// what the report from the device said.  A failure the user cannot read is a failure that looks like the
/// application ignoring them.
napi_value js_last_error(napi_env env, napi_callback_info) {
	return make_string(env, agi_last_error() ? agi_last_error() : "");
}

/// create(): an empty document with Aegisub's default style.
napi_value js_create(napi_env env, napi_callback_info) {
	return wrap_doc(env, agi_doc_new());
}

/// clone(doc): deep copy, for the undo stack.
napi_value js_clone(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	return wrap_doc(env, agi_doc_clone(unwrap_doc(env, argv[0])));
}

/// load(text: string, hint?: string): parse a script held in memory.
napi_value js_load(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	std::string text, hint;
	if (!read_string(env, argv[0], text) || !read_string(env, argv[1], hint, true)) {
		napi_throw_error(env, nullptr, "无法完整读取字幕文本或文件名");
		return nullptr;
	}
	return wrap_doc(env, agi_doc_load(text.c_str(), text.size(), hint.empty() ? nullptr : hint.c_str()));
}

/// loadFile(path: string): parse a script from disk.
napi_value js_load_file(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	std::string path;
	if (!read_string(env, argv[0], path) || path.empty()) {
		napi_throw_error(env, nullptr, "无效的字幕文件路径");
		return nullptr;
	}
	return wrap_doc(env, agi_doc_load_file(path.c_str()));
}

/// saveFile(doc, path): write the script to disk.
napi_value js_save_file(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	const std::string path = get_string(env, argv[1]);
	if (!doc) return nullptr;

	const agi_status status = agi_doc_save_file(doc, path.c_str());
	if (status == AGI_OK)
		agi_doc_mark_saved(doc);
	return make_status(env, status);
}

/// serialize(doc, hint?): render the script as a string.
napi_value js_serialize(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	std::string hint;
	if (!read_string(env, argv[1], hint, true)) {
		napi_throw_error(env, nullptr, "无法读取字幕导出格式");
		return nullptr;
	}
	char *text = agi_doc_serialize(doc, hint.empty() ? nullptr : hint.c_str());
	if (!text) {
		napi_throw_error(env, nullptr, agi_last_error());
		return nullptr;
	}
	napi_value out = nullptr;
	const auto status = napi_create_string_utf8(env, text, std::strlen(text), &out);
	agi_string_free(text);
	if (status != napi_ok || !out) {
		napi_throw_error(env, nullptr, "无法生成完整的字幕文本");
		return nullptr;
	}
	return out;
}

/// summary(doc): everything the list screen needs in one call.
napi_value js_summary(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	int32_t width = 0, height = 0;
	agi_doc_resolution(doc, &width, &height);

	napi_value out = nullptr;
	napi_create_object(env, &out);
	set_int32(env, out, "lineCount", agi_doc_line_count(doc));
	set_int32(env, out, "styleCount", agi_doc_style_count(doc));
	set_int32(env, out, "infoCount", agi_doc_info_count(doc));
	set_int32(env, out, "characterCount", agi_doc_character_count(doc));
	set_int32(env, out, "resolutionWidth", width);
	set_int32(env, out, "resolutionHeight", height);
	set_string(env, out, "scriptType", agi_doc_script_type(doc));
	set_bool(env, out, "modified", agi_doc_is_modified(doc) != 0);
	return out;
}

/// clearChanges(doc): forget the change record, so the next edit can be scoped to itself.
napi_value js_clear_changes(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	agi_doc_clear_changes(doc);
	return make_bool(env, true);
}

/// changeMask(doc): every `COMMIT_*` bit seen since the record was cleared, OR-ed together.
///
/// What it is for: the front end refreshes six pieces of chrome after every edit, and several of them
/// are derived values that only move for certain kinds of edit -- a line count changes when lines are
/// added or removed, a style count when styles change, a resolution when script info changes.  Without
/// this the only way to know was to fetch each one and compare, which is what the refresh did.
///
/// The mask is not a substitute for the value: it says which **kind** of thing moved, not what it moved
/// to, so a caller still fetches when the answer is yes.  It is only ever used to **skip** work.
napi_value js_change_mask(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	return make_int32(env, agi_doc_changes_mask(doc));
}

/// changesAll(doc): whether the last change is describable as line indices.
///
/// Asked separately from `changes()` because it is the answer a caller must have **before** acting on
/// the list: a truncated or unordered change set cannot be applied incrementally, and a caller that
/// discovers this after the fact has already refreshed the wrong rows.
napi_value js_changes_all(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	return make_bool(env, agi_doc_changes_all(doc) != 0);
}

/// changePriors(doc): one object per change, holding the line as it was **before** the edit, or null
/// where there was nothing before it (an insertion).
///
/// **This is what makes an incremental undo history possible at all.**  The old value exists only
/// inside the kernel, at the moment the setter runs.  A first attempt at the history tried to read it
/// from here after the edit and found it already overwritten, so every step recorded nothing and undo
/// silently did nothing -- worse than the memory cost it was meant to remove.
///
/// All changes in one call rather than one call per change: a single-line edit is the common case and
/// one crossing is right for it, while a bulk edit would otherwise cost a crossing per line.
napi_value js_change_priors(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	const int32_t count = agi_doc_change_count(doc);
	napi_value array = nullptr;
	napi_create_array_with_length(env, static_cast<size_t>(count), &array);

	for (int32_t i = 0; i < count; ++i) {
		agi_change_prior *prior = agi_doc_change_prior(doc, i);
		napi_value entry = nullptr;
		if (!prior) {
			// Null, not an empty object: "there was nothing here before" must be distinguishable from
			// "there was an empty line here before", because the two inverses differ.
			napi_get_null(env, &entry);
		}
		else {
			napi_create_object(env, &entry);
			set_int32(env, entry, "comment", prior->comment);
			set_int32(env, entry, "layer", prior->layer);
			set_int32(env, entry, "marginL", prior->margin_l);
			set_int32(env, entry, "marginR", prior->margin_r);
			set_int32(env, entry, "marginV", prior->margin_v);
			set_int64(env, entry, "start", prior->start_ms);
			set_int64(env, entry, "end", prior->end_ms);
			set_string(env, entry, "style", prior->style);
			set_string(env, entry, "actor", prior->actor);
			set_string(env, entry, "effect", prior->effect);
			set_string(env, entry, "text", prior->text);
			agi_doc_free_prior(prior);
		}
		napi_set_element(env, array, static_cast<uint32_t>(i), entry);
	}
	return array;
}

/// changes(doc): the changed lines as a flat Int32Array, `[index, type, index, type, ...]`.
///
/// **Flat and typed, not an array of objects.**  This is read after every edit, so the shape shows up
/// directly in how a keystroke feels: one buffer allocation and a memcpy, against one JavaScript
/// object per changed line.  A single-line edit -- the common case by far -- is two integers.
///
/// The `type` values are the kernel's `COMMIT_*` bits, passed through rather than translated, so a
/// caller that needs to tell "the text changed" from "the times changed" can, and a caller that only
/// cares which rows to rebuild can ignore them.
napi_value js_changes(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	const int32_t count = agi_doc_change_count(doc);
	const size_t values = static_cast<size_t>(count) * 2;

	// -------------------------------------------------------------------
	// A zero-length buffer is **valid**, and its data pointer is null.
	// -------------------------------------------------------------------
	// The first version checked `!owned` and threw.  `napi_create_arraybuffer(env, 0, ...)` is a
	// legitimate call that returns a null pointer for an empty buffer, so the check fired on the most
	// ordinary state there is: **no changes recorded**, which is what every freshly opened document
	// reports.  Opening a script then failed on its first refresh.
	//
	// The failure was invisible for several rounds because it was thrown inside `changes()`, caught by
	// `refresh()`'s own `catch`, and turned into an empty list and a zero-millisecond measurement --
	// which reads exactly like a broken incremental branch.  `owned` is therefore only required when
	// there is something to put in it.
	void *owned = nullptr;
	napi_value buffer = nullptr;
	if (napi_create_arraybuffer(env, values * sizeof(int32_t), &owned, &buffer) != napi_ok
	    || (values > 0 && !owned)) {
		napi_throw_error(env, nullptr, "changes: could not allocate the buffer");
		return nullptr;
	}
	auto *out = static_cast<int32_t *>(owned);
	for (int32_t i = 0; i < count; ++i) {
		out[i * 2] = agi_doc_change_index(doc, i);
		out[i * 2 + 1] = agi_doc_change_type(doc, i);
	}

	napi_value typed = nullptr;
	if (napi_create_typedarray(env, napi_int32_array, values, buffer, 0, &typed) != napi_ok) {
		napi_throw_error(env, nullptr, "changes: could not create the typed array");
		return nullptr;
	}
	return typed;
}

/// lineAt(doc, index): one line object, or null when the index is out of range.
///
/// lineCount(doc): how many lines, without building an object per line.
///
/// A binding rather than a read of `summary().lineCount`, and the reason is cost: `summary()` builds
/// an object and walks the script for two counts, which is right once per refresh and wrong inside
/// the undo path, where it runs on every edit.
///
/// It exists because `lineCount` was already the name of a **property** on the summary object, so a
/// call of that name did not fail to compile -- it was simply `undefined`, and the resulting throw
/// from inside `mutateValue` stopped the whole startup path while looking like a hang.  A missing
/// binding is an error; a name collision with a property is a silence.
napi_value js_line_count(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_int32(env, agi_doc_line_count(doc));
}

/// lineAt(doc, index): one line object, or null when the index is out of range.
/// **This is what keeps the undo history incremental.**  `lines()` builds a JavaScript object for
/// every line in the document, which is right for the list and wrong for an edit: recording the
/// inverse of a one-line edit needs one line, and reading ten thousand to get it made every edit
/// O(document) instead of O(changed).  With a bulk paste of two hundred and fifty lines that turned
/// into six figures of object allocations per call, and the probe that measures all this appeared to
/// hang -- the measurement was O(n^2) because of the very thing it was measuring.
napi_value js_line_at(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	const int32_t count = agi_doc_line_count(doc);
	const int32_t index = get_int32(env, argv[1], -1);
	if (index < 0 || index >= count) {
		napi_value null_value = nullptr;
		napi_get_null(env, &null_value);
		return null_value;
	}

	agi_line *lines = agi_doc_line_list(doc);
	if (!lines || !lines[index].text) {
		// A borrowed list for the whole document, to read one entry: the C API offers no per-index
		// accessor, and adding one would mean touching the layer that every other caller uses.
		// It is still O(document) in the kernel but allocates **nothing** on the JavaScript side,
		// which is where the cost was.
		napi_value null_value = nullptr;
		napi_get_null(env, &null_value);
		return null_value;
	}

	napi_value obj = nullptr;
	napi_create_object(env, &obj);
	agi_line const &line = lines[index];
	set_int32(env, obj, "id", line.id);
	set_bool(env, obj, "comment", line.comment != 0);
	set_int32(env, obj, "layer", line.layer);
	set_int32(env, obj, "marginL", line.margin_l);
	set_int32(env, obj, "marginR", line.margin_r);
	set_int32(env, obj, "marginV", line.margin_v);
	set_int64(env, obj, "start", line.start_ms);
	set_int64(env, obj, "end", line.end_ms);
	set_string(env, obj, "style", line.style);
	set_string(env, obj, "actor", line.actor);
	set_string(env, obj, "effect", line.effect);
	set_string(env, obj, "text", line.text);
	agi_doc_free_lines(lines);
	return obj;
}

/// lines(doc): array of line objects.
napi_value js_lines(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	const int32_t count = agi_doc_line_count(doc);
	napi_value array = nullptr;
	napi_create_array_with_length(env, static_cast<size_t>(count), &array);

	if (count == 0)
		return array;

	agi_line *lines = agi_doc_line_list(doc);
	if (!lines) {
		napi_throw_error(env, nullptr, "could not allocate line list");
		return nullptr;
	}

	for (int32_t i = 0; i < count; ++i) {
		agi_line const &line = lines[i];
		napi_value obj = nullptr;
		napi_create_object(env, &obj);
		set_int32(env, obj, "id", line.id);
		set_bool(env, obj, "comment", line.comment != 0);
		set_int32(env, obj, "layer", line.layer);
		set_int32(env, obj, "marginL", line.margin_l);
		set_int32(env, obj, "marginR", line.margin_r);
		set_int32(env, obj, "marginV", line.margin_v);
		set_int64(env, obj, "start", line.start_ms);
		set_int64(env, obj, "end", line.end_ms);
		set_string(env, obj, "style", line.style);
		set_string(env, obj, "actor", line.actor);
		set_string(env, obj, "effect", line.effect);
		set_string(env, obj, "text", line.text);
		napi_set_element(env, array, static_cast<uint32_t>(i), obj);
	}

	agi_doc_free_lines(lines);
	return array;
}

/// styles(doc): array of style objects.
namespace {
/// JS `null`.
napi_value make_null(napi_env env) {
	napi_value out = nullptr;
	napi_get_null(env, &out);
	return out;
}

/// Marshal one agi_style into the object shape NativeTypes.ets declares.
///
/// Extracted from js_styles so that js_get_style produces byte-identical objects:
/// if the two ever drifted, the style editor would read fields the list view does
/// not, or vice versa.
napi_value style_to_js(napi_env env, agi_style const &s) {
	napi_value obj = nullptr;
	napi_create_object(env, &obj);
	set_string(env, obj, "name", s.name);
	set_string(env, obj, "font", s.font);
	set_double(env, obj, "fontsize", s.fontsize);
	set_int32(env, obj, "primary", static_cast<int32_t>(s.primary));
	set_int32(env, obj, "secondary", static_cast<int32_t>(s.secondary));
	set_int32(env, obj, "outline", static_cast<int32_t>(s.outline));
	set_int32(env, obj, "shadow", static_cast<int32_t>(s.shadow));
	set_bool(env, obj, "bold", s.bold != 0);
	set_bool(env, obj, "italic", s.italic != 0);
	set_bool(env, obj, "underline", s.underline != 0);
	set_bool(env, obj, "strikeout", s.strikeout != 0);
	set_double(env, obj, "scalex", s.scalex);
	set_double(env, obj, "scaley", s.scaley);
	set_double(env, obj, "spacing", s.spacing);
	set_double(env, obj, "angle", s.angle);
	set_int32(env, obj, "borderstyle", s.borderstyle);
	set_double(env, obj, "outlineWidth", s.outline_w);
	set_double(env, obj, "shadowWidth", s.shadow_w);
	set_int32(env, obj, "alignment", s.alignment);
	set_int32(env, obj, "marginL", s.margin_l);
	set_int32(env, obj, "marginR", s.margin_r);
	set_int32(env, obj, "marginV", s.margin_v);
	set_int32(env, obj, "encoding", s.encoding);
	return obj;
}
} // namespace

/// styles(doc): array of styles.
napi_value js_styles(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	const int32_t count = agi_doc_style_count(doc);
	napi_value array = nullptr;
	napi_create_array_with_length(env, static_cast<size_t>(count), &array);
	if (count == 0)
		return array;

	std::vector<agi_style> styles(static_cast<size_t>(count));
	const int32_t written = agi_doc_style_list(doc, styles.data(), count);

	for (int32_t i = 0; i < written; ++i) {
		napi_set_element(env, array, static_cast<uint32_t>(i),
		                 style_to_js(env, styles[static_cast<size_t>(i)]));
	}
	return array;
}

/// getStyle(doc, index): the whole style, or null when out of range.
///
/// The style editor needs one style's worth of fields; agi_doc_style_list() would
/// make it read the entire list to edit a single entry.
napi_value js_get_style(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	agi_style style = {};
	if (agi_doc_style_get(doc, get_int32(env, argv[1]), &style) != AGI_OK)
		return make_null(env);

	return style_to_js(env, style);
}

/// setInfo(doc, key, value): set one `[Script Info]` entry, or add it.
///
/// The kernel has had `agi_doc_info_set` all along -- `agi_core_c_api.cpp` calls `SetScriptInfo` and
/// commits it as `COMMIT_SCRIPTINFO` -- so the roadmap's note that a **write API was missing** was
/// wrong.  What was missing is this binding and a screen that uses it, which is worth stating because
/// the roadmap entry would otherwise send the next person to write a function that already exists.
napi_value js_set_info(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	const std::string key = get_string(env, argv[1]);
	const std::string value = get_string(env, argv[2]);
	return make_status(env, agi_doc_info_set(doc, key.c_str(), value.c_str()));
}

/// removeInfo(doc, key): drop one `[Script Info]` entry.
///
/// Removal is a separate operation rather than "set it to empty", because the two mean different things
/// in an ASS file: an empty `Title` is a title that is blank, while no `Title` line at all is absent --
/// and the file the user wrote is the one that comes back.
napi_value js_remove_info(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	const std::string key = get_string(env, argv[1]);
	return make_status(env, agi_doc_info_remove(doc, key.c_str()));
}

/// attachments(doc): array of embedded fonts and graphics.
///
/// `name` is the unmangled file name, `entrySize` the size of the stored uuencoded entry -- larger than
/// the file it represents -- and `isFont` tells a font from a graphic, because a list is more useable
/// when the two are distinguished.
///
/// The names become JavaScript strings **inside** the loop, and that matters: the C API hands out pointers
/// into storage that lives on the document but only until the document is next asked for its list.
/// Building the JavaScript array here means nothing borrowed outlives the call.
napi_value js_attachments(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	const int32_t count = agi_doc_attachment_count(doc);
	napi_value array = nullptr;
	napi_create_array_with_length(env, static_cast<size_t>(count), &array);
	if (count == 0)
		return array;

	std::vector<agi_attachment> entries(static_cast<size_t>(count));
	const int32_t written = agi_doc_attachment_list(doc, entries.data(), count);
	for (int32_t i = 0; i < written; ++i) {
		napi_value obj = nullptr;
		napi_create_object(env, &obj);
		const agi_attachment &entry = entries[static_cast<size_t>(i)];
		set_string(env, obj, "name", entry.name ? entry.name : "");
		set_int32(env, obj, "entrySize", entry.entry_size);
		set_bool(env, obj, "isFont", entry.group == 0);
		napi_set_element(env, array, static_cast<uint32_t>(i), obj);
	}
	return array;
}

/// attachmentInsert(doc, path): embed the file at `path`.
///
/// A failure is expected in normal use -- the user can pick a file that has moved or cannot be read -- so
/// the status is returned rather than thrown, and the caller decides how to say so.
napi_value js_attachment_insert(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	const std::string path = get_string(env, argv[1]);
	return make_status(env, agi_doc_attachment_insert(doc, path.c_str()));
}

/// attachmentRemove(doc, index)
napi_value js_attachment_remove(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	int32_t index = -1;
	napi_get_value_int32(env, argv[1], &index);
	return make_status(env, agi_doc_attachment_remove(doc, index));
}

/// attachmentExtract(doc, index, path): write an attachment out, decoded.
napi_value js_attachment_extract(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	int32_t index = -1;
	napi_get_value_int32(env, argv[1], &index);
	const std::string path = get_string(env, argv[2]);
	return make_status(env, agi_doc_attachment_extract(doc, index, path.c_str()));
}

/// info(doc): array of [Script Info] entries.
napi_value js_info(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	const int32_t count = agi_doc_info_count(doc);
	napi_value array = nullptr;
	napi_create_array_with_length(env, static_cast<size_t>(count), &array);
	if (count == 0)
		return array;

	std::vector<agi_info> entries(static_cast<size_t>(count));
	const int32_t written = agi_doc_info_list(doc, entries.data(), count);
	for (int32_t i = 0; i < written; ++i) {
		napi_value obj = nullptr;
		napi_create_object(env, &obj);
		set_string(env, obj, "key", entries[static_cast<size_t>(i)].key);
		set_string(env, obj, "value", entries[static_cast<size_t>(i)].value);
		napi_set_element(env, array, static_cast<uint32_t>(i), obj);
	}
	return array;
}

// ---------------------------------------------------------------------------
// Editing operations
// ---------------------------------------------------------------------------
/// setLineText(doc, index, text)
napi_value js_set_line_text(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	std::string text;
	if (!read_string(env, argv[2], text)) {
		napi_throw_error(env, nullptr, "无法完整读取字幕行文本");
		return nullptr;
	}
	return make_status(env, agi_doc_line_set_text(doc, get_int32(env, argv[1]), text.c_str()));
}

/// setLineTimes(doc, index, startMs, endMs)
napi_value js_set_line_times(napi_env env, napi_callback_info info) {
	size_t argc = 4;
	napi_value argv[4] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_status(env, agi_doc_line_set_times(
		doc, get_int32(env, argv[1]), get_int64(env, argv[2]), get_int64(env, argv[3])));
}

/// setLineStyle(doc, index, name)
napi_value js_set_line_style(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	const std::string name = get_string(env, argv[2]);
	return make_status(env, agi_doc_line_set_style(doc, get_int32(env, argv[1]), name.c_str()));
}

/// setLineComment(doc, index, isComment)
napi_value js_set_line_comment(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_status(env, agi_doc_line_set_comment(doc, get_int32(env, argv[1]), get_int32(env, argv[2])));
}

/// setLineActor / setLineEffect / setLineLayer / setLineMargins.
///
/// These four were missing, and their absence had two consequences worth naming.  A user could not
/// edit a line's actor, effect, layer or margins at all -- the kernel has supported all four since
/// the port began, and no binding existed, so the feature was **silently absent** rather than
/// visibly broken.
///
/// The second consequence is why they were written here: restoring a whole line needs every field,
/// and the undo history restores lines.  An inverse edit that put back the text and the times but
/// not the actor would look correct until someone edited an actor and pressed undo.
napi_value js_set_line_actor(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	const std::string actor = get_string(env, argv[2]);
	return make_status(env, agi_doc_line_set_actor(doc, get_int32(env, argv[1]), actor.c_str()));
}

napi_value js_set_line_effect(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	const std::string effect = get_string(env, argv[2]);
	return make_status(env, agi_doc_line_set_effect(doc, get_int32(env, argv[1]), effect.c_str()));
}

napi_value js_set_line_layer(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_status(env, agi_doc_line_set_layer(doc, get_int32(env, argv[1]),
	                                               get_int32(env, argv[2])));
}

napi_value js_set_line_margins(napi_env env, napi_callback_info info) {
	size_t argc = 5;
	napi_value argv[5] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_status(env, agi_doc_line_set_margins(doc, get_int32(env, argv[1]),
	                                                 get_int32(env, argv[2]),
	                                                 get_int32(env, argv[3]),
	                                                 get_int32(env, argv[4])));
}

/// insertLine(doc, index): returns the new line's index.
napi_value js_insert_line(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_int32(env, agi_doc_line_insert(doc, get_int32(env, argv[1], -1)));
}

/// removeLine(doc, index)
napi_value js_remove_line(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_status(env, agi_doc_line_remove(doc, get_int32(env, argv[1])));
}

/// removeLinesWithText(doc, text): returns how many lines were removed.
napi_value js_remove_lines_with_text(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	const std::string text = get_string(env, argv[1]);
	return make_int32(env, agi_doc_line_remove_text(doc, text.c_str()));
}

/// shiftTimes(doc, ms)
napi_value js_shift_times(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_status(env, agi_doc_shift_times(doc, get_int64(env, argv[1])));
}

/// scaleTimes(doc, factor)
napi_value js_scale_times(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_status(env, agi_doc_scale_times(doc, get_double(env, argv[1], 1.0)));
}

/// sortLines(doc)
napi_value js_sort_lines(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_status(env, agi_doc_sort(doc));
}

/// stripTags(doc)
napi_value js_strip_tags(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_status(env, agi_doc_strip_tags(doc));
}

/// stripComments(doc)
napi_value js_strip_comments(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_status(env, agi_doc_strip_comments(doc));
}

/// mergeIdentical(doc)
napi_value js_merge_identical(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_status(env, agi_doc_merge_identical(doc));
}

/// recombineOverlaps(doc)
napi_value js_recombine_overlaps(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_status(env, agi_doc_recombine_overlaps(doc));
}

// ---------------------------------------------------------------------------
// Selection / multi-line editing
// ---------------------------------------------------------------------------

/// Read an Int32Array argument into a vector.  Returns false when absent.
bool get_int32_array(napi_env env, napi_value value, std::vector<int32_t> &out) {
	out.clear();
	if (!value)
		return false;

	bool is_array = false;
	if (napi_is_array(env, value, &is_array) != napi_ok || !is_array)
		return false;

	uint32_t length = 0;
	napi_get_array_length(env, value, &length);
	out.reserve(length);
	for (uint32_t i = 0; i < length; ++i) {
		napi_value element = nullptr;
		if (napi_get_element(env, value, i, &element) != napi_ok)
			continue;
		// A sparse or heterogeneous array can contain undefined/holes, which must
		// not reach napi_get_value_int32 (see is_number above).
		if (!is_number(env, element))
			continue;
		int32_t v = 0;
		if (napi_get_value_int32(env, element, &v) == napi_ok)
			out.push_back(v);
	}
	return true;
}

/// removeLines(doc, ids: number[]): how many were removed.
napi_value js_remove_lines(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	std::vector<int32_t> ids;
	get_int32_array(env, argv[1], ids);
	return make_int32(env, agi_doc_line_remove_ids(doc, ids.data(), static_cast<int32_t>(ids.size())));
}

/// moveLine(doc, lineId, targetIndex): the new index, or -1.
napi_value js_move_line(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_int32(env, agi_doc_line_move(doc, get_int32(env, argv[1]), get_int32(env, argv[2])));
}

// ---------------------------------------------------------------------------
// Clipboard block
// ---------------------------------------------------------------------------
namespace {
/// Build the ArkTS representation of a clip block, then release the C one.
napi_value clip_to_js(napi_env env, agi_clip *clip) {
	napi_value array = nullptr;
	napi_create_array_with_length(env, static_cast<size_t>(clip->count), &array);

	for (int32_t i = 0; i < clip->count; ++i) {
		agi_clip_entry const &e = clip->entries[i];
		napi_value obj = nullptr;
		napi_create_object(env, &obj);
		set_int32(env, obj, "sourceId", e.source_id);
		set_bool(env, obj, "comment", e.comment != 0);
		set_int32(env, obj, "layer", e.layer);
		set_int32(env, obj, "marginL", e.margin_l);
		set_int32(env, obj, "marginR", e.margin_r);
		set_int32(env, obj, "marginV", e.margin_v);
		set_int64(env, obj, "start", e.start_ms);
		set_int64(env, obj, "end", e.end_ms);
		set_string(env, obj, "style", e.style);
		set_string(env, obj, "actor", e.actor);
		set_string(env, obj, "effect", e.effect);
		set_string(env, obj, "text", e.text);
		napi_set_element(env, array, static_cast<uint32_t>(i), obj);
	}

	agi_clip_free(clip);
	return array;
}

/// Read an array of clip entries back into a C block.  The strings point into the
/// JS objects, which stay alive for the duration of the call.
agi_clip *js_to_clip(napi_env env, napi_value value, std::vector<std::string> &storage) {
	bool is_array = false;
	if (!value || napi_is_array(env, value, &is_array) != napi_ok || !is_array)
		return nullptr;

	uint32_t length = 0;
	napi_get_array_length(env, value, &length);
	if (length == 0)
		return nullptr;

	auto *clip = new agi_clip;
	clip->entries = new agi_clip_entry[length];
	clip->count = static_cast<int32_t>(length);

	// Strings are kept in `storage` so the pointers stay valid until the call ends.
	storage.reserve(static_cast<size_t>(length) * 4);

	for (uint32_t i = 0; i < length; ++i) {
		napi_value obj = nullptr;
		if (napi_get_element(env, value, i, &obj) != napi_ok)
			continue;

		auto prop = [&](const char *name) -> napi_value {
			napi_value v = nullptr;
			napi_get_named_property(env, obj, name, &v);
			return v;
		};
		auto str = [&](const char *name) -> const char * {
			storage.push_back(get_string(env, prop(name)));
			return storage.back().c_str();
		};

		agi_clip_entry &e = clip->entries[i];
		e.source_id = get_int32(env, prop("sourceId"));
		e.comment = get_int32(env, prop("comment")) ? 1 : 0;
		e.layer = get_int32(env, prop("layer"));
		e.margin_l = get_int32(env, prop("marginL"));
		e.margin_r = get_int32(env, prop("marginR"));
		e.margin_v = get_int32(env, prop("marginV"));
		e.start_ms = get_int64(env, prop("start"));
		e.end_ms = get_int64(env, prop("end"));
		e.style = str("style");
		e.actor = str("actor");
		e.effect = str("effect");
		e.text = str("text");
	}

	return clip;
}
} // namespace

/// copyLines(doc, ids: number[]): ClipEntry[] (the caller puts it on the clipboard)
napi_value js_copy_lines(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	std::vector<int32_t> ids;
	get_int32_array(env, argv[1], ids);

	agi_clip *clip = agi_doc_line_copy(doc, ids.data(), static_cast<int32_t>(ids.size()));
	if (!clip) {
		napi_throw_error(env, nullptr, agi_last_error());
		return nullptr;
	}
	return clip_to_js(env, clip);
}

/// pasteLines(doc, index, entries: ClipEntry[]): lines inserted.
napi_value js_paste_lines(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	std::vector<std::string> storage;
	agi_clip *clip = js_to_clip(env, argv[2], storage);
	if (!clip)
		return make_int32(env, 0);

	const int32_t inserted = agi_doc_line_paste(doc, get_int32(env, argv[1]), clip);

	// The JS side owns its strings, so the C block is only a temporary view.
	delete[] clip->entries;
	delete clip;
	return make_int32(env, inserted);
}

// ---------------------------------------------------------------------------
// Find and replace
// ---------------------------------------------------------------------------
namespace {
/// Build the report object ArkTS expects.
napi_value make_replace_report(napi_env env, agi_replace_report const &r) {
	napi_value out = nullptr;
	napi_create_object(env, &out);
	set_int32(env, out, "linesChanged", r.lines_changed);
	set_int32(env, out, "replacements", r.replacements);
	set_int32(env, out, "caretAdvance", r.caret_advance);
	return out;
}
} // namespace

/// find(doc, needle, replacement, opts): report of what would change.
napi_value js_find(napi_env env, napi_callback_info info) {
	// argc must cover the whole argv array, not just the required arguments:
	// napi_get_cb_info() only fills the first `argc` slots, and the rest are
	// uninitialised handles.  Reading those with napi_typeof segfaults -- that was
	// the second crash observed on the emulator, after the undefined-value one.
	size_t argc = 6;
	napi_value argv[6] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	const std::string needle = get_string(env, argv[1]);
	const std::string replacement = get_string(env, argv[2]);
	agi_replace_report report = {};
	const agi_status status = agi_doc_find(doc, needle.c_str(), replacement.c_str(),
	                                       get_int32(env, argv[3]), get_int32(env, argv[4], 1),
	                                       get_int32(env, argv[5], 2), &report);
	if (status != AGI_OK) {
		napi_throw_error(env, nullptr, agi_last_error());
		return nullptr;
	}
	return make_replace_report(env, report);
}

/// replace(doc, needle, replacement, opts): report of what changed.
napi_value js_replace(napi_env env, napi_callback_info info) {
	size_t argc = 7;
	napi_value argv[7] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	const std::string needle = get_string(env, argv[1]);
	const std::string replacement = get_string(env, argv[2]);
	agi_replace_report report = {};
	const agi_status status = agi_doc_replace(doc, needle.c_str(), replacement.c_str(),
	                                          get_int32(env, argv[3]), get_int32(env, argv[4], 1),
	                                          get_int32(env, argv[5], 2), get_int32(env, argv[6]),
	                                          &report);
	if (status != AGI_OK) {
		napi_throw_error(env, nullptr, agi_last_error());
		return nullptr;
	}
	return make_replace_report(env, report);
}

// ---------------------------------------------------------------------------
// Style management
// ---------------------------------------------------------------------------
/// addStyle(doc, name, copyFrom): the new style's index, or -1.
napi_value js_add_style(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	const std::string name = get_string(env, argv[1]);
	return make_int32(env, agi_doc_style_add(doc, name.c_str(), get_int32(env, argv[2], -1)));
}

/// updateStyle(doc, index, style): applies every field, re-pointing lines on rename.
napi_value js_update_style(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;

	napi_value obj = argv[2];
	auto prop = [&](const char *name) -> napi_value {
		napi_value v = nullptr;
		napi_get_named_property(env, obj, name, &v);
		return v;
	};
	// Separate storage is essential: moving a vector can invalidate the first
	// small-string c_str() and spuriously rename every line using this style.
	std::string name, font;
	if (!read_string(env, prop("name"), name) || !read_string(env, prop("font"), font) ||
	    name.empty() || font.empty() || name.find_first_of(",\r\n") != std::string::npos ||
	    font.find_first_of(",\r\n") != std::string::npos) {
		napi_throw_error(env, nullptr, "Invalid style or font name");
		return nullptr;
	}
	agi_style s = {};
	s.name = name.c_str();
	s.font = font.c_str();
	s.fontsize = get_double(env, prop("fontsize"), 48.0);
	s.primary = static_cast<uint32_t>(get_int32(env, prop("primary")));
	s.secondary = static_cast<uint32_t>(get_int32(env, prop("secondary")));
	s.outline = static_cast<uint32_t>(get_int32(env, prop("outline")));
	s.shadow = static_cast<uint32_t>(get_int32(env, prop("shadow")));
	s.bold = get_bool(env, prop("bold"));
	s.italic = get_bool(env, prop("italic"));
	s.underline = get_bool(env, prop("underline"));
	s.strikeout = get_bool(env, prop("strikeout"));
	s.scalex = get_double(env, prop("scalex"), 100.0);
	s.scaley = get_double(env, prop("scaley"), 100.0);
	s.spacing = get_double(env, prop("spacing"), 0.0);
	s.angle = get_double(env, prop("angle"), 0.0);
	s.borderstyle = get_int32(env, prop("borderstyle"), 1);
	s.outline_w = get_double(env, prop("outlineWidth"), 2.0);
	s.shadow_w = get_double(env, prop("shadowWidth"), 2.0);
	s.alignment = get_int32(env, prop("alignment"), 2);
	s.margin_l = get_int32(env, prop("marginL"), 10);
	s.margin_r = get_int32(env, prop("marginR"), 10);
	s.margin_v = get_int32(env, prop("marginV"), 10);
	s.encoding = get_int32(env, prop("encoding"), 1);

	return make_status(env, agi_doc_style_update(doc, get_int32(env, argv[1]), &s));
}

/// removeStyle(doc, index): lines reassigned to the fallback style, or -1.
napi_value js_remove_style(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_int32(env, agi_doc_style_remove(doc, get_int32(env, argv[1])));
}

/// moveStyle(doc, index, targetIndex): the new index, or -1.
napi_value js_move_style(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc) return nullptr;
	return make_int32(env, agi_doc_style_move(doc, get_int32(env, argv[1]), get_int32(env, argv[2])));
}

// ---------------------------------------------------------------------------
// Syntax highlighting
// ---------------------------------------------------------------------------

/// highlight(text, karaokeTemplater): styled runs for one dialogue body.
///
/// No document argument: the lexer is a pure function of the text, so the editor
/// can highlight a line that is not in the document yet (a paste, a new line).
napi_value js_highlight(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	const std::string text = get_string(env, argv[0]);
	const agi_status status = agi_doc_highlight(text.c_str(), get_int32(env, argv[1]));
	if (status != AGI_OK) {
		napi_throw_error(env, nullptr, agi_last_error());
		return nullptr;
	}

	const int32_t count = agi_last_token_count();
	napi_value array = nullptr;
	napi_create_array_with_length(env, static_cast<size_t>(count), &array);
	if (count == 0)
		return array;

	// Fetched in one call rather than one call per token: this runs on every
	// keystroke in the editor.
	std::vector<agi_token> tokens(static_cast<size_t>(count));
	const int32_t written = agi_last_tokens(tokens.data(), count);

	for (int32_t i = 0; i < written; ++i) {
		agi_token const &t = tokens[static_cast<size_t>(i)];
		napi_value obj = nullptr;
		napi_create_object(env, &obj);
		set_int32(env, obj, "offset", t.offset);
		set_int32(env, obj, "length", t.length);
		set_int32(env, obj, "style", t.style);
		napi_set_element(env, array, static_cast<uint32_t>(i), obj);
	}
	return array;
}

// ---------------------------------------------------------------------------
// Platform audio self-test
// ---------------------------------------------------------------------------

/// audioSelftest(dir): run the platform decoder self-test.
///
/// Only meaningful inside the application, because the OHOS media stack needs the
/// ArkTS runtime.  It encodes its own AAC fixture, decodes it back through the
/// provider under test, and returns a human-readable report.
napi_value js_audio_selftest(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	const std::string dir = get_string(env, argv[0]);
	char *report = agi_audio_selftest(dir.c_str());
	if (!report)
		return make_string(env, "audio self-test could not allocate its report");

	napi_value out = make_string(env, report);
	agi_string_free(report);
	return out;
}

/// videoSelftest(dir): encode a video fixture and decode it back.
///
/// Application-only for the same reason as the audio self-test: the media stack needs the
/// ArkTS runtime, and a shell program that links it cannot start.
napi_value js_video_selftest(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	const std::string dir = get_string(env, argv[0]);
	char *report = agi_video_selftest(dir.c_str());
	if (!report)
		return make_string(env, "video self-test could not allocate its report");

	napi_value out = make_string(env, report);
	agi_string_free(report);
	return out;
}

// ---------------------------------------------------------------------------
// Audio and playback
// ---------------------------------------------------------------------------
// Handles cross this boundary wrapped with napi_wrap rather than raw.
//
// The player holds a shared_ptr to the decoded audio, and ArkTS can legitimately close
// the audio while a player is still draining (the C API makes that safe on purpose --
// see agi_audio_c_api.cpp).  A raw pointer would therefore outlive its own JS object,
// and a double close or a use after close would be silent corruption.  napi_wrap gives
// each handle a finaliser, so the lifetime is tied to the JS object that received it.

/// Finaliser for an agi_audio handle.
void finalise_audio(napi_env, void *data, void *) {
	agi_audio_close(static_cast<agi_audio *>(data));
}

/// Finaliser for an agi_audio_player handle.
void finalise_player(napi_env, void *data, void *) {
	agi_audio_player_destroy(static_cast<agi_audio_player *>(data));
}

/// Read the wrapped handle out of a JS object, or nullptr when it is not one.
template<typename T>
T *unwrap(napi_env env, napi_value value, const char *what) {
	T *handle = nullptr;
	if (napi_unwrap(env, value, reinterpret_cast<void **>(&handle)) != napi_ok || !handle) {
		napi_throw_type_error(env, nullptr, (std::string("argument is not a valid ") + what).c_str());
		return nullptr;
	}
	return handle;
}

/// audioOpen(path, hint): decode a file.  Returns a handle, or null with a thrown error.
napi_value js_audio_open(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	const std::string path = get_string(env, argv[0]);
	if (path.empty()) {
		napi_throw_error(env, nullptr, "audioOpen: a path is required");
		return nullptr;
	}

	agi_audio *audio = agi_audio_open(path.c_str());
	if (!audio) {
		napi_throw_error(env, nullptr, (std::string("audioOpen: ") + agi_last_error()).c_str());
		return nullptr;
	}

	napi_value handle = nullptr;
	napi_create_object(env, &handle);
	napi_wrap(env, handle, audio, finalise_audio, nullptr, nullptr);
	return handle;
}

#define AGI_AUDIO_ARG(name) \
	agi_audio *name = unwrap<agi_audio>(env, argv[0], "audio handle"); \
	if (!name) return nullptr

// HarmonyOS requires the result out-parameter. An unsuccessful detach leaves
// the finalizer as owner; never destroy the native object in that case.
bool detach_handle(napi_env env, napi_value value, void *expected) {
	void *detached = nullptr;
	if (napi_remove_wrap(env, value, &detached) == napi_ok && detached == expected)
		return true;
	napi_throw_error(env, nullptr, "Could not detach native handle");
	return false;
}

napi_value js_audio_close(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_AUDIO_ARG(audio);

	// Remove the wrap first so the finaliser cannot close it a second time when ArkTS
	// releases the object.
	if (!detach_handle(env, argv[0], audio)) return nullptr;
	agi_audio_close(audio);
	return nullptr;
}

napi_value js_audio_info(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_AUDIO_ARG(audio);

	// One object rather than five calls: the UI needs all of these together to lay out
	// its display, and reading them separately would let the values disagree if the
	// source changed in between.
	napi_value out = nullptr;
	napi_create_object(env, &out);
	set(env, out, "sampleRate", make_int32(env, agi_audio_sample_rate(audio)));
	set(env, out, "numSamples", make_int64(env, agi_audio_num_samples(audio)));
	set(env, out, "durationMs", make_int64(env, agi_audio_duration_ms(audio)));
	set(env, out, "format", make_string(env, agi_audio_format(audio)));
	return out;
}

// TaskPool waveform jobs never expose a wrapped audio object to the worker VM.
// Lifetime ends here, before the worker can be reclaimed or run a JS finalizer.
napi_value js_decode_peaks(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	const int fd = argc == 3 ? get_int32(env, argv[0], -1) : -1;
	const int duration = argc == 3 ? get_int32(env, argv[1]) : 0;
	const int columns = argc == 3 ? get_int32(env, argv[2]) : 0;
	// Reject wrapped or fractional JS numbers before allocating the result.
	if (fd < 0 || !ValidWaveRequest(duration, columns) || fd != get_double(env, argv[0], -1) ||
	    duration != get_double(env, argv[1]) || columns != get_double(env, argv[2])) {
		napi_throw_range_error(env, nullptr, "Invalid waveform request");
		return nullptr;
	}
	try {
		const size_t size = static_cast<size_t>(columns) * 2;
		// Fill the task-local result directly. No second envelope or full-track PCM.
		void *data = nullptr;
		napi_value buffer = nullptr, result = nullptr;
		if (napi_create_arraybuffer(env, size * sizeof(float), &data, &buffer) != napi_ok || !data) return nullptr;
		if (!DecodeAVCodecPeaks(fd, duration, columns, static_cast<float *>(data))) {
			napi_throw_error(env, nullptr, "Could not decode waveform");
			return nullptr;
		}
		if (napi_create_typedarray(env, napi_float32_array, size, buffer, 0, &result) == napi_ok) return result;
	} catch (...) {
		napi_throw_error(env, nullptr, "Waveform conversion failed");
	}
	return nullptr;
}

static bool set_pts(napi_env env, napi_value out, const char *name, const std::vector<int32_t> &times) {
	napi_value buffer = nullptr, array = nullptr;
	void *data = nullptr;
	const size_t size = (times.empty() ? 1 : times.size()) * sizeof(int32_t);
	if (napi_create_arraybuffer(env, size, &data, &buffer) != napi_ok || !data ||
	    napi_create_typedarray(env, napi_int32_array, times.size(), buffer, 0, &array) != napi_ok) return false;
	if (!times.empty()) std::memcpy(data, times.data(), size);
	return napi_set_named_property(env, out, name, array) == napi_ok;
}

napi_value js_key_step(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	int id = argc == 3 ? get_int32(env, argv[0], -1) : -1;
	const int fd = argc == 3 ? get_int32(env, argv[1], -1) : -1;
	const int track = argc == 3 ? get_int32(env, argv[2], -1) : -1;
	if (id < 0 || id != get_double(env, argv[0], -1) || track < 0 || track != get_double(env, argv[2], -1) ||
	    (!id && (fd < 0 || fd != get_double(env, argv[1], -1)))) {
		napi_throw_range_error(env, nullptr, "Invalid video index job");
		return nullptr;
	}
	try {
		if (!id) id = MediaKeyStart(fd, track);
		MediaKeyResult result;
		napi_value out = nullptr;
		if (id && MediaKeyStep(id, result) && napi_create_object(env, &out) == napi_ok &&
		    set_pts(env, out, "times", result.times) && set_pts(env, out, "frames", result.frames)) {
			if (result.done) MediaKeyRelease(id);
			set_int32(env, out, "job", result.done ? 0 : id);
			set_int32(env, out, "scannedMs", result.scanned_ms);
			set_string(env, out, "codec", result.codec.c_str());
			set_double(env, out, "fps", result.fps);
			set_int32(env, out, "width", result.width);
			set_int32(env, out, "height", result.height);
			return out;
		}
	} catch (...) {}
	if (id) MediaKeyRelease(id);
	napi_throw_error(env, nullptr, "Cannot read video sync samples");
	return nullptr;
}

napi_value js_key_release(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value arg = nullptr;
	napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr);
	if (argc) MediaKeyRelease(get_int32(env, arg, -1));
	return make_bool(env, true);
}

/// waveStart(fd, duration, columns[, audioTrack, spectrum]): start an incremental waveform job.
///
/// The descriptor is duplicated inside the native job, so the caller closes its own
/// copy immediately.  Only the integer job id crosses into the worker result; no
/// native handle is ever wrapped in a JS object or shared between runtimes.
napi_value js_wave_start(napi_env env, napi_callback_info info) {
	size_t argc = 5;
	napi_value argv[5] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	const int fd = argc >= 3 ? get_int32(env, argv[0], -1) : -1;
	const int duration = argc >= 3 ? get_int32(env, argv[1]) : 0;
	const int columns = argc >= 3 ? get_int32(env, argv[2]) : 0;
	const int track = argc >= 4 ? get_int32(env, argv[3], -2) : -1;
	if (track < -1 || (argc >= 4 && track != get_double(env, argv[3], -2))) {
		napi_throw_range_error(env, nullptr, "Invalid audio track");
		return nullptr;
	}
	if (fd < 0 || !ValidWaveRequest(duration, columns) || fd != get_double(env, argv[0], -1) ||
	    duration != get_double(env, argv[1]) || columns != get_double(env, argv[2])) {
		napi_throw_range_error(env, nullptr, "Invalid waveform request");
		return nullptr;
	}
	std::string error;
	int32_t id = 0;
	try { id = WaveJobStart(fd, duration, columns, &error, track, argc >= 5 && get_bool(env, argv[4])); }
	catch (...) { error = "Cannot start decoder"; }
	if (id <= 0) {
		napi_throw_error(env, nullptr, (std::string("waveStart: ") + error).c_str());
		return nullptr;
	}
	return make_int32(env, id);
}

/// waveStep(job, budgetMs): advance a job and return peaks finalised since the last
/// call, as { done, cancelled, columns, peaks }.  `columns` is the total number of
/// finalised columns, so a caller can verify the delta matches `peaks.length / 2`.
napi_value js_wave_step(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	const int job = argc == 2 ? get_int32(env, argv[0], -1) : -1;
	const int budget = argc == 2 ? get_int32(env, argv[1], 0) : 0;
	if (job <= 0 || job != get_double(env, argv[0], -1) || budget < 50 || budget > 2000 ||
	    budget != get_double(env, argv[1], -1)) {
		napi_throw_range_error(env, nullptr, "Invalid waveform step request");
		return nullptr;
	}
	WaveJobStepResult result;
	std::string error;
	if (!WaveJobStep(job, budget, &result, &error)) {
		WaveJobRelease(job);
		napi_throw_error(env, nullptr, (std::string("waveStep: ") + error).c_str());
		return nullptr;
	}
	const int count = result.to_column >= result.from_column ? result.to_column - result.from_column : 0;
	const size_t floats = static_cast<size_t>(count) * 2;
	// Some NAPI implementations reject a zero-length ArrayBuffer; allocate one float
	// and expose a length-zero view in that case.
	const size_t alloc = floats > 0 ? floats : 1;
	void *data = nullptr;
	napi_value buffer = nullptr, peaks = nullptr, out = nullptr;
	if (napi_create_arraybuffer(env, alloc * sizeof(float), &data, &buffer) != napi_ok ||
	    napi_create_typedarray(env, napi_float32_array, floats, buffer, 0, &peaks) != napi_ok) {
		WaveJobRelease(job);
		napi_throw_error(env, nullptr, "Could not allocate waveform peaks");
		return nullptr;
	}
	if (floats &&
	    (!data || !WaveJobCopy(job, result.from_column, result.to_column, static_cast<float *>(data)))) {
		WaveJobRelease(job);
		napi_throw_error(env, nullptr, "Could not read waveform peaks");
		return nullptr;
	}
	if (napi_create_object(env, &out) != napi_ok) {
		WaveJobRelease(job);
		return nullptr;
	}
	set_bool(env, out, "done", result.done);
	set_bool(env, out, "cancelled", result.cancelled);
	set_int32(env, out, "columns", result.to_column);
	set(env, out, "peaks", peaks);
	if (!result.spectrum.empty()) {
		napi_value bytes = nullptr, array = nullptr;
		const size_t size = result.spectrum.size();
		if (napi_create_arraybuffer(env, size, &data, &bytes) != napi_ok || !data ||
		    napi_create_typedarray(env, napi_uint8_array, size, bytes, 0, &array) != napi_ok) {
			WaveJobRelease(job);
			napi_throw_error(env, nullptr, "Cannot allocate spectrum");
			return nullptr;
		}
		std::memcpy(data, result.spectrum.data(), size);
		set(env, out, "spectrum", array);
	}
	// A finished job carries a multi-megabyte peak buffer; release it before the
	// worker returns so an idle finished job retains no memory.
	if (result.done || result.cancelled)
		WaveJobRelease(job);
	return out;
}

/// Run on the decoder queue after the last step, never on the UI thread.
napi_value js_wave_release(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	if (argc == 1) WaveJobRelease(get_int32(env, argv[0], -1));
	return nullptr;
}

/// Same cache integrity check as v1, without iterating millions of bytes in ArkTS.
napi_value js_wave_checksum(napi_env env, napi_callback_info info) {
	size_t argc = 1, length = 0;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	void *data = nullptr;
	if (argc != 1 || napi_get_arraybuffer_info(env, argv[0], &data, &length) != napi_ok || !data) {
		napi_throw_type_error(env, nullptr, "Expected a waveform buffer");
		return nullptr;
	}
	const auto *bytes = static_cast<const uint8_t *>(data);
	uint32_t hash = 0x811c9dc5u;
	for (size_t i = 0; i < length; ++i)
		hash = (hash ^ bytes[i]) * 16777619u;
	return make_double(env, hash);
}

/// Use explicit byte lengths on both sides of the bridge. Never infer the number
/// of floats from the TypedArray length reported by a platform adapter.
napi_value js_wave_overview(napi_env env, napi_callback_info info) {
	size_t argc = 2, bytes = 0, capacity = 0;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	void *data = nullptr, *dest = nullptr;
	constexpr size_t pair_bytes = 2 * sizeof(float);
	if (argc != 2 || napi_get_arraybuffer_info(env, argv[0], &data, &bytes) != napi_ok ||
	    napi_get_arraybuffer_info(env, argv[1], &dest, &capacity) != napi_ok ||
	    !data || !dest || data == dest || !bytes || bytes % pair_bytes ||
	    capacity != ((bytes / pair_bytes + 63) / 64) * pair_bytes) {
		napi_throw_range_error(env, nullptr, "Invalid waveform overview buffers");
		return nullptr;
	}
	const size_t count = capacity / pair_bytes;
	const size_t length = bytes / sizeof(float);
	const auto *src = static_cast<const float *>(data);
	auto *peaks = static_cast<float *>(dest);
	for (size_t i = 0; i < count; ++i) {
		float low = 0, high = 0;
		for (size_t j = i * 128; j < length && j < (i + 1) * 128; j += 2) {
			if (src[j] < low) low = src[j];
			if (src[j + 1] > high) high = src[j + 1];
		}
		peaks[2 * i] = low;
		peaks[2 * i + 1] = high;
	}
	return nullptr;
}

/// waveCancel(job): request cancellation.  Safe from the UI thread while a TaskPool
/// worker is inside waveStep; the step observes the flag at its next 2 ms poll.
napi_value js_wave_cancel(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	const int job = argc == 1 ? get_int32(env, argv[0], -1) : -1;
	if (job <= 0 || job != get_double(env, argv[0], -1)) {
		napi_throw_range_error(env, nullptr, "Invalid waveform job");
		return nullptr;
	}
	WaveJobCancel(job);
	return nullptr;
}

/// audioWaveform(audio, startMs, msPerColumn, columns, amplitude): peaks and averages.
///
/// Returns { peaks: Float32Array, averages: Float32Array }, each 2 * columns long, so
/// ArkTS gets typed arrays it can index directly instead of a copied array-of-numbers.
napi_value js_audio_waveform(napi_env env, napi_callback_info info) {
	size_t argc = 5;
	napi_value argv[5] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_AUDIO_ARG(audio);

	const int64_t start_ms = get_int64(env, argv[1]);
	const double ms_per_column = get_double(env, argv[2]);
	const int32_t columns = get_int32(env, argv[3]);
	const double amplitude = argc > 4 ? get_double(env, argv[4]) : 1.0;

	if (columns <= 0) {
		napi_throw_error(env, nullptr, "audioWaveform: columns must be positive");
		return nullptr;
	}

	std::vector<float> peaks(static_cast<size_t>(columns) * 2, 0.0f);
	std::vector<float> averages(static_cast<size_t>(columns) * 2, 0.0f);

	if (agi_audio_waveform(audio, start_ms, ms_per_column, columns, amplitude,
	                       peaks.data(), averages.data()) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("audioWaveform: ") + agi_last_error()).c_str());
		return nullptr;
	}

	auto to_float_array = [&](std::vector<float> const &source) -> napi_value {
		void *data = nullptr;
		napi_value array = nullptr;
		napi_create_arraybuffer(env, source.size() * sizeof(float), &data, &array);
		std::memcpy(data, source.data(), source.size() * sizeof(float));
		napi_value typed = nullptr;
		napi_create_typedarray(env, napi_float32_array, source.size(), array, 0, &typed);
		return typed;
	};

	napi_value out = nullptr;
	napi_create_object(env, &out);
	set(env, out, "peaks", to_float_array(peaks));
	set(env, out, "averages", to_float_array(averages));
	return out;
}

/// audioSamples(audio, start, count): the normalised 16-bit mono samples as Int16Array.
napi_value js_audio_samples(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_AUDIO_ARG(audio);

	const int64_t start = get_int64(env, argv[1]);
	const int64_t count = get_int64(env, argv[2]);
	if (count <= 0) {
		napi_throw_error(env, nullptr, "audioSamples: count must be positive");
		return nullptr;
	}

	std::vector<int16_t> samples(static_cast<size_t>(count), 0);
	const int64_t read = agi_audio_samples(audio, start, count, samples.data());
	if (read < 0) {
		napi_throw_error(env, nullptr, (std::string("audioSamples: ") + agi_last_error()).c_str());
		return nullptr;
	}

	void *data = nullptr;
	napi_value buffer = nullptr;
	napi_create_arraybuffer(env, samples.size() * sizeof(int16_t), &data, &buffer);
	std::memcpy(data, samples.data(), samples.size() * sizeof(int16_t));
	napi_value typed = nullptr;
	napi_create_typedarray(env, napi_int16_array, samples.size(), buffer, 0, &typed);
	return typed;
}

// --- playback --------------------------------------------------------------

napi_value js_player_create(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_AUDIO_ARG(audio);

	agi_audio_player *player = agi_audio_player_create(audio);
	if (!player) {
		// On a device with no audio output this is the failure, and the C API's message
		// names which parameter was rejected -- worth surfacing rather than swallowing.
		napi_throw_error(env, nullptr, (std::string("playerCreate: ") + agi_last_error()).c_str());
		return nullptr;
	}

	napi_value handle = nullptr;
	napi_create_object(env, &handle);
	napi_wrap(env, handle, player, finalise_player, nullptr, nullptr);
	return handle;
}

#define AGI_PLAYER_ARG(name) \
	agi_audio_player *name = unwrap<agi_audio_player>(env, argv[0], "player handle"); \
	if (!name) return nullptr

napi_value js_player_destroy(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_PLAYER_ARG(player);

	if (!detach_handle(env, argv[0], player)) return nullptr;
	agi_audio_player_destroy(player);
	return nullptr;
}

napi_value js_player_play(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_PLAYER_ARG(player);

	const agi_status status = agi_audio_player_play(player, get_int64(env, argv[1]),
	                                                get_int64(env, argv[2]));
	if (status != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("playerPlay: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

napi_value js_player_stop(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_PLAYER_ARG(player);

	agi_audio_player_stop(player);
	return nullptr;
}

/// playerState(): one object with everything a transport control polls for.
///
/// Polled rather than pushed because the renderer runs on its own thread and has no way
/// to call back into JS; a UI tick reads this and updates the playhead.  Returning all
/// three values together keeps them consistent with each other.
napi_value js_player_state(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_PLAYER_ARG(player);

	napi_value out = nullptr;
	napi_create_object(env, &out);
	set(env, out, "playing", make_bool(env, agi_audio_player_is_playing(player) != 0));
	set(env, out, "position", make_int64(env, agi_audio_player_position(player)));
	set(env, out, "end", make_int64(env, agi_audio_player_end(player)));
	return out;
}

napi_value js_player_set_volume(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_PLAYER_ARG(player);

	if (agi_audio_player_set_volume(player, get_double(env, argv[1])) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("playerSetVolume: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

// ---------------------------------------------------------------------------
// Audio timing controller
// ---------------------------------------------------------------------------
// A thin pass-through to the C API, which the device-side checks in
// probe/timing_checks.cpp already exercise (65 of them).  What is added here is only
// reachability: the controller is upstream's own timing logic, and this side must not model
// any of it -- an earlier attempt to reimplement its hit-testing produced a segfault.

namespace {

void finalise_timing(napi_env, void *data, void *) {
	agi_timing_destroy(static_cast<agi_timing *>(data));
}

/// Unwrap the controller from argv[0] or throw.
#define AGI_TIMING_ARG(name) \
	agi_timing *name = nullptr; \
	if (napi_unwrap(env, argv[0], reinterpret_cast<void **>(&name)) != napi_ok || !name) { \
		napi_throw_type_error(env, nullptr, "argument is not a timing controller"); \
		return nullptr; \
	}

/// A time range as a plain object, so ArkTS does not have to know the C struct.
napi_value range_object(napi_env env, int64_t begin_ms, int64_t end_ms) {
	napi_value out = nullptr;
	napi_create_object(env, &out);
	set(env, out, "beginMs", make_double(env, static_cast<double>(begin_ms)));
	set(env, out, "endMs", make_double(env, static_cast<double>(end_ms)));
	return out;
}

/// Wrap a freshly created controller, or throw with the controller's own message.
napi_value wrap_timing(napi_env env, agi_timing *timing, const char *label) {
	if (!timing) {
		napi_throw_error(env, nullptr, (std::string(label) + agi_last_error()).c_str());
		return nullptr;
	}
	napi_value handle = nullptr;
	napi_create_object(env, &handle);
	napi_wrap(env, handle, timing, finalise_timing, nullptr, nullptr);
	return handle;
}

} // namespace

/// timingCreate(doc).
napi_value js_timing_create(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc)
		return nullptr;
	return wrap_timing(env, agi_timing_create(doc), "timingCreate: ");
}

/// timingCreateKaraoke(doc): requires an active line.
napi_value js_timing_create_karaoke(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc)
		return nullptr;
	return wrap_timing(env, agi_timing_create_karaoke(doc), "timingCreateKaraoke: ");
}

napi_value js_timing_destroy(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_timing *timing = nullptr;
	if (napi_unwrap(env, argv[0], reinterpret_cast<void **>(&timing)) != napi_ok || !timing) {
		napi_throw_type_error(env, nullptr, "timingDestroy: argument is not a controller");
		return nullptr;
	}
	// Unwrapped before destroying, so a later call on the same object reports "not a
	// controller" rather than using freed memory.
	if (!detach_handle(env, argv[0], timing)) return nullptr;
	agi_timing_destroy(timing);
	return nullptr;
}

/// timingSetAudio(timing, audio?).
napi_value js_timing_set_audio(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_TIMING_ARG(timing);

	agi_audio *audio = nullptr;
	napi_valuetype type = napi_undefined;
	if (argc > 1 && napi_typeof(env, argv[1], &type) == napi_ok && type == napi_object) {
		if (napi_unwrap(env, argv[1], reinterpret_cast<void **>(&audio)) != napi_ok) {
			napi_throw_type_error(env, nullptr, "timingSetAudio: argument is not an audio handle");
			return nullptr;
		}
	}

	if (agi_timing_set_audio(timing, audio) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("timingSetAudio: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// timingStyleSpans(timing, beginMs, endMs).
///
/// Two calls, not one with a guessed capacity: the caller cannot know how many spans a range
/// has, and asking for the count first also means a range that grew between the calls cannot
/// overrun the buffer.
napi_value js_timing_style_spans(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_TIMING_ARG(timing);

	const int64_t begin = static_cast<int64_t>(get_double(env, argv[1]));
	const int64_t end = static_cast<int64_t>(get_double(env, argv[2]));

	const int32_t count = agi_timing_style_spans(timing, begin, end, nullptr, 0);
	napi_value array = nullptr;
	napi_create_array_with_length(env, static_cast<size_t>(count > 0 ? count : 0), &array);
	if (count <= 0)
		return array;

	std::vector<agi_timing_span> spans(static_cast<size_t>(count));
	const int32_t written = agi_timing_style_spans(timing, begin, end, spans.data(), count);
	for (int32_t i = 0; i < written; ++i) {
		napi_value obj = nullptr;
		napi_create_object(env, &obj);
		set(env, obj, "beginMs",
		    make_double(env, static_cast<double>(spans[static_cast<size_t>(i)].begin_ms)));
		set(env, obj, "endMs",
		    make_double(env, static_cast<double>(spans[static_cast<size_t>(i)].end_ms)));
		set(env, obj, "style", make_int32(env, spans[static_cast<size_t>(i)].style));
		napi_set_element(env, array, static_cast<uint32_t>(i), obj);
	}
	return array;
}

/// timingActiveRange(timing): {beginMs, endMs}, or zeros when there is no active line.
napi_value js_timing_active_range(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_TIMING_ARG(timing);

	agi_time_range range = {};
	if (agi_timing_active_range(timing, &range) != AGI_OK) {
		// No active line is a normal state, not a fault, so this reports an empty range
		// rather than throwing: the caller is a UI that polls.
		return range_object(env, 0, 0);
	}
	return range_object(env, range.begin_ms, range.end_ms);
}

/// timingSelectLine(timing, index).
napi_value js_timing_select_line(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_TIMING_ARG(timing);

	if (agi_timing_select_line(timing, get_int32(env, argv[1])) != AGI_OK) {
		napi_throw_error(env, nullptr,
		                 (std::string("timingSelectLine: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// timingActiveLine(timing): the index, or -1.
napi_value js_timing_active_line(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_TIMING_ARG(timing);
	return make_int32(env, agi_timing_active_line(timing));
}

/// timingNext(timing, mode) / timingPrev(timing).
napi_value js_timing_next(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_TIMING_ARG(timing);

	if (agi_timing_next(timing, get_int32(env, argv[1])) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("timingNext: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

napi_value js_timing_prev(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_TIMING_ARG(timing);

	if (agi_timing_prev(timing) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("timingPrev: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// timingCommit(timing) / timingRevert(timing).
napi_value js_timing_commit(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_TIMING_ARG(timing);

	if (agi_timing_commit(timing) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("timingCommit: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

napi_value js_timing_revert(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_TIMING_ARG(timing);

	if (agi_timing_revert(timing) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("timingRevert: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// timingGrab(timing, ms, toleranceMs, preferEnd): the handle a UI should draw.
napi_value js_timing_grab(napi_env env, napi_callback_info info) {
	size_t argc = 4;
	napi_value argv[4] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_TIMING_ARG(timing);

	agi_timing_handle handle = {};
	if (agi_timing_grab(timing, static_cast<int64_t>(get_double(env, argv[1])),
	                    static_cast<int64_t>(get_double(env, argv[2])),
	                    get_bool(env, argv[3]) ? 1 : 0, &handle) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("timingGrab: ") + agi_last_error()).c_str());
		return nullptr;
	}

	napi_value out = nullptr;
	napi_create_object(env, &out);
	set(env, out, "kind", make_int32(env, handle.kind));
	set(env, out, "lineIndex", make_int32(env, handle.line_index));
	set(env, out, "positionMs", make_double(env, static_cast<double>(handle.position_ms)));
	return out;
}

/// timingDragTo(timing, handle, ms, snapMs).
napi_value js_timing_drag_to(napi_env env, napi_callback_info info) {
	size_t argc = 4;
	napi_value argv[4] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_TIMING_ARG(timing);

	// Rebuilt from the object the caller was given, so a handle survives a round trip through
	// ArkTS without this side keeping a side table of issued handles.
	agi_timing_handle handle = {};
	napi_value field = nullptr;
	if (napi_get_named_property(env, argv[1], "kind", &field) == napi_ok)
		handle.kind = static_cast<agi_timing_handle_kind>(get_int32(env, field));
	if (napi_get_named_property(env, argv[1], "lineIndex", &field) == napi_ok)
		handle.line_index = get_int32(env, field);
	if (napi_get_named_property(env, argv[1], "positionMs", &field) == napi_ok)
		handle.position_ms = static_cast<int64_t>(get_double(env, field));

	if (agi_timing_drag_to(timing, &handle, static_cast<int64_t>(get_double(env, argv[2])),
	                       static_cast<int64_t>(get_double(env, argv[3]))) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("timingDragTo: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

namespace {

using timing_nudge_fn = agi_status (*)(agi_timing *);

/// The shape the nudge operations share: no argument, one status.
///
/// No amount is passed because the controller derives it from the display's own scale --
/// "one nudge" is a visual distance, not a fixed number of milliseconds.
napi_value timing_nudge(napi_env env, napi_callback_info info, timing_nudge_fn fn,
                        const char *label) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_TIMING_ARG(timing);

	if (fn(timing) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string(label) + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

} // namespace

napi_value js_timing_add_lead_in(napi_env env, napi_callback_info info) {
	return timing_nudge(env, info, agi_timing_add_lead_in, "timingAddLeadIn: ");
}

napi_value js_timing_add_lead_out(napi_env env, napi_callback_info info) {
	return timing_nudge(env, info, agi_timing_add_lead_out, "timingAddLeadOut: ");
}

napi_value js_timing_modify_start(napi_env env, napi_callback_info info) {
	return timing_nudge(env, info, agi_timing_modify_start, "timingModifyStart: ");
}

/// timingModifyLength(timing, shiftFollowing).
napi_value js_timing_modify_length(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_TIMING_ARG(timing);

	if (agi_timing_modify_length(timing, get_bool(env, argv[1]) ? 1 : 0) != AGI_OK) {
		napi_throw_error(env, nullptr,
		                 (std::string("timingModifyLength: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

// ---------------------------------------------------------------------------
// The script's Audio File property
// ---------------------------------------------------------------------------

/// audioFilePath(doc): the script's `Audio File` value, or "".
///
/// Read from the typed project properties rather than from the info list: the parser routes
/// this key out of `[Script Info]` entirely, so scanning the info list finds nothing on any
/// script, always.  That mistake is what this binding exists to make unnecessary.
napi_value js_audio_file_path(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc)
		return nullptr;

	const char *value = agi_doc_audio_file(doc);
	return make_string(env, value ? value : "");
}

/// audioCandidates(doc): the absolute paths to try, in order.
napi_value js_audio_candidates(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc)
		return nullptr;

	const int32_t count = agi_doc_audio_candidate_count(doc);
	napi_value array = nullptr;
	napi_create_array_with_length(env, static_cast<size_t>(count > 0 ? count : 0), &array);
	if (count <= 0)
		return array;

	std::vector<const char *> paths(static_cast<size_t>(count), nullptr);
	const int32_t written = agi_doc_audio_candidates(doc, paths.data(), count);
	for (int32_t i = 0; i < written; ++i) {
		const char *path = paths[static_cast<size_t>(i)];
		napi_set_element(env, array, static_cast<uint32_t>(i), make_string(env, path ? path : ""));
	}
	return array;
}

// ---------------------------------------------------------------------------
// Video
// ---------------------------------------------------------------------------

/// videoProbe(fd, offset, size): interrogate a video and report what the container says.
///
/// Takes a file descriptor rather than a path because that is what the app can supply for a
/// bundled resource: a file in `resources/rawfile/` has no readable path inside the HAP, but
/// `getRawFd` hands over a descriptor with an offset and a length, which is exactly what
/// `OH_AVSource_CreateWithFD` wants.
///
/// The report is captured from the checks' own stdout, the same way the video self-test
/// captures its own: one implementation, callable from the app and printable by hand.
napi_value js_video_probe(napi_env env, napi_callback_info info) {
	size_t argc = 4;
	napi_value argv[4] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	const int32_t fd = get_int32(env, argv[0]);
	const int64_t offset = static_cast<int64_t>(get_double(env, argv[1]));
	const int64_t size = static_cast<int64_t>(get_double(env, argv[2]));

	// The cache directory is what the native side needs for its scratch file: the process
	// working directory is not writable inside the sandbox.
	const std::string scratch = get_string(env, argv[3]);
	char *report = agi_video_probe_report(fd, offset, size, scratch.c_str());
	if (!report)
		return make_string(env, "video probe could not allocate its report");

	napi_value out = make_string(env, report);
	agi_string_free(report);
	return out;
}

/// videoProviderProbe(fd, offset, size, scratchDir): decode frames and check the pixels.
///
/// Distinct from videoProbe, which only asks the container what it says.  This one opens the
/// video as a provider, decodes frames, and asserts their contents -- the difference between
/// "the container describes a video" and "the video produces the right pixels".
napi_value js_video_provider_probe(napi_env env, napi_callback_info info) {
	size_t argc = 4;
	napi_value argv[4] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	const int32_t fd = get_int32(env, argv[0]);
	const int64_t offset = static_cast<int64_t>(get_double(env, argv[1]));
	const int64_t size = static_cast<int64_t>(get_double(env, argv[2]));
	const std::string scratch = get_string(env, argv[3]);

	char *report = agi_video_provider_report(fd, offset, size, scratch.c_str());
	if (!report)
		return make_string(env, "video provider probe could not allocate its report");

	napi_value out = make_string(env, report);
	agi_string_free(report);
	return out;
}

// ---------------------------------------------------------------------------
// Video controller
// ---------------------------------------------------------------------------
// Both handles are wrapped like the audio ones, so a native object cannot outlive the JS object
// that names it.

namespace {

void finalise_video(napi_env, void *data, void *) {
	agi_video_close(static_cast<agi_video *>(data));
}

void finalise_video_controller(napi_env, void *data, void *) {
	agi_video_controller_destroy(static_cast<agi_video_controller *>(data));
}

/// Unwrap the video from argv[0] or throw.
#define AGI_VIDEO_ARG(name) \
	agi_video *name = nullptr; \
	if (napi_unwrap(env, argv[0], reinterpret_cast<void **>(&name)) != napi_ok || !name) { \
		napi_throw_type_error(env, nullptr, "argument is not a video"); \
		return nullptr; \
	}

/// Unwrap the controller from argv[0] or throw.
#define AGI_VIDEO_CTRL_ARG(name) \
	agi_video_controller *name = nullptr; \
	if (napi_unwrap(env, argv[0], reinterpret_cast<void **>(&name)) != napi_ok || !name) { \
		napi_throw_type_error(env, nullptr, "argument is not a video controller"); \
		return nullptr; \
	}

/// Wrap a freshly created handle, or throw with the native error text.
///
/// `napi_finalize` is a function pointer rather than a template parameter, because the two
/// handles have different destructors and passing one in keeps this a single implementation.
napi_value wrap_video_handle(napi_env env, void *handle, napi_finalize finalise,
                             const char *label) {
	if (!handle) {
		napi_throw_error(env, nullptr, (std::string(label) + agi_last_error()).c_str());
		return nullptr;
	}
	napi_value object = nullptr;
	napi_create_object(env, &object);
	napi_wrap(env, object, handle, finalise, nullptr, nullptr);
	return object;
}

} // namespace

/// videoOpen(fd, offset, size).
napi_value js_video_open(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_video *video = agi_video_open_fd(get_int32(env, argv[0]),
	                                     static_cast<int64_t>(get_double(env, argv[1])),
	                                     static_cast<int64_t>(get_double(env, argv[2])));
	return wrap_video_handle(env, video, finalise_video, "videoOpen: ");
}

napi_value js_video_close(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_video *video = nullptr;
	if (napi_unwrap(env, argv[0], reinterpret_cast<void **>(&video)) != napi_ok || !video) {
		napi_throw_type_error(env, nullptr, "videoClose: argument is not a video");
		return nullptr;
	}
	if (!detach_handle(env, argv[0], video)) return nullptr;
	agi_video_close(video);
	return nullptr;
}

/// videoWidth / videoHeight / videoFps / videoDurationMs.
///
/// Accessors rather than a struct, because each is one field and a struct would be a copy of the
/// provider's internals across the ABI.
napi_value js_video_width(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);
	return make_int32(env, agi_video_width(video));
}

napi_value js_video_height(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);
	return make_int32(env, agi_video_height(video));
}

napi_value js_video_fps(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);
	return make_double(env, agi_video_fps(video));
}

napi_value js_video_duration_ms(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);
	return make_double(env, static_cast<double>(agi_video_duration_ms(video)));
}
/// videoKeyframesBuildMs(video): how long building the keyframe list took, or -1 if not built.
///
/// videoKeyframeCount(video): the number of keyframes.
///
/// **This builds the keyframe list if it has not been built**, which is why nothing on the open path calls
/// it: the build demuxes the whole file and cost over twenty seconds on a real one.
napi_value js_video_keyframe_count(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);
	return make_int32(env, agi_video_keyframe_count(video));
}

/// videoLastFramePasses(video) / videoLastFrameDecoded(video): the cost of the last frame request.
///
/// Exposed so "the preview is slow" can be attributed rather than guessed: many **passes** means the
/// fallback loop decoded the same range repeatedly (a fault in this code), while many **frames** with one
/// pass means the requested frame genuinely sits far from its keyframe (the file's shape).
napi_value js_video_last_frame_passes(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);
	return make_int32(env, agi_video_last_frame_passes(video));
}

napi_value js_video_window_hits(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);
	return make_int32(env, agi_video_window_hits(video));
}

napi_value js_video_window_misses(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);
	return make_int32(env, agi_video_window_misses(video));
}

napi_value js_video_last_frame_decoded(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);
	return make_int32(env, agi_video_last_frame_decoded(video));
}

/// videoKeyframesBuildMs(video): how long building the keyframe list took, or -1 if not built.
///
/// Exposed so the decision to defer that build stays checkable: it is the number that justified deferring
/// it, and a probe can assert on it rather than trusting the comment.
napi_value js_video_keyframes_build_ms(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);
	return make_double(env, static_cast<double>(agi_video_keyframes_build_ms(video)));
}

/// videoFrameCount(video): how many frames the video decodes to.
///
/// The C API had this from the start; only the binding was missing.  Added while giving the video a real
/// file picker, because the picker's status line is the only place a user can see whether the file they
/// chose is the one that opened -- and "opened" without a length is not much of an answer.
napi_value js_video_frame_count(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);
	return make_int32(env, agi_video_frame_count(video));
}
/// videoControllerCreate(video).
napi_value js_video_controller_create(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);

	agi_video_controller *controller = agi_video_controller_create(video);
	return wrap_video_handle(env, controller, finalise_video_controller,
	                         "videoControllerCreate: ");
}

napi_value js_video_controller_destroy(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_video_controller *controller = nullptr;
	if (napi_unwrap(env, argv[0], reinterpret_cast<void **>(&controller)) != napi_ok ||
	    !controller) {
		napi_throw_type_error(env, nullptr, "argument is not a video controller");
		return nullptr;
	}
	if (!detach_handle(env, argv[0], controller)) return nullptr;
	agi_video_controller_destroy(controller);
	return nullptr;
}

napi_value js_video_frame(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_CTRL_ARG(controller);
	return make_int32(env, agi_video_controller_frame(controller));
}

napi_value js_video_jump_to_frame(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_CTRL_ARG(controller);

	if (agi_video_controller_jump_to_frame(controller, get_int32(env, argv[1])) != AGI_OK) {
		napi_throw_error(env, nullptr,
		                 (std::string("videoJumpToFrame: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

napi_value js_video_jump_to_time(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_CTRL_ARG(controller);

	if (agi_video_controller_jump_to_time(
	        controller, static_cast<int64_t>(get_double(env, argv[1]))) != AGI_OK) {
		napi_throw_error(env, nullptr,
		                 (std::string("videoJumpToTime: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// videoNextFrame / videoPrevFrame.
napi_value js_video_next_frame(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_CTRL_ARG(controller);
	agi_video_controller_next_frame(controller);
	return make_bool(env, true);
}

napi_value js_video_prev_frame(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_CTRL_ARG(controller);
	agi_video_controller_prev_frame(controller);
	return make_bool(env, true);
}

napi_value js_video_next_keyframe(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_CTRL_ARG(controller);
	return make_int32(env, agi_video_controller_next_keyframe(controller));
}

napi_value js_video_prev_keyframe(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_CTRL_ARG(controller);
	return make_int32(env, agi_video_controller_prev_keyframe(controller));
}

napi_value js_video_frame_start_ms(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_CTRL_ARG(controller);
	return make_double(env, static_cast<double>(
		agi_video_controller_frame_start_ms(controller, get_int32(env, argv[1]))));
}

napi_value js_video_frame_at_ms(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_CTRL_ARG(controller);
	return make_int32(env, agi_video_controller_frame_at_ms(
		controller, static_cast<int64_t>(get_double(env, argv[1]))));
}

/// videoDisplaySize(video, maxWidth, maxHeight): {width, height}.
napi_value js_video_display_size(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);

	int32_t width = 0;
	int32_t height = 0;
	if (agi_video_display_size(video, get_int32(env, argv[1]), get_int32(env, argv[2]), &width,
	                           &height) != AGI_OK) {
		napi_throw_error(env, nullptr,
		                 (std::string("videoDisplaySize: ") + agi_last_error()).c_str());
		return nullptr;
	}
	napi_value out = nullptr;
	napi_create_object(env, &out);
	set(env, out, "width", make_int32(env, width));
	set(env, out, "height", make_int32(env, height));
	return out;
}

/// videoTimecode(ms).
napi_value js_video_timecode(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	char buffer[32] = {};
	if (agi_video_timecode(static_cast<int64_t>(get_double(env, argv[0])), buffer,
	                       sizeof(buffer)) < 0) {
		return make_string(env, "");
	}
	return make_string(env, buffer);
}

/// docVideoPosition(doc) / docSetVideoPosition(doc, frame).
napi_value js_doc_video_position(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc)
		return nullptr;
	return make_int32(env, agi_doc_video_position(doc));
}

napi_value js_doc_set_video_position(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_doc *doc = unwrap_doc(env, argv[0]);
	if (!doc)
		return nullptr;

	if (agi_doc_set_video_position(doc, get_int32(env, argv[1])) != AGI_OK) {
		napi_throw_error(env, nullptr,
		                 (std::string("docSetVideoPosition: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// fontAccessReport(scratchDir, bundledFont): how the application can reach fonts.
///
/// Runs inside the application because the answer depends on the identity asking: `hdc shell` can
/// read the system font directory and the app sandbox cannot, so a CLI probe would answer a
/// different question.
napi_value js_font_access_report(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	const std::string scratch = get_string(env, argv[0]);
	const std::string bundled = get_string(env, argv[1]);
	char *report = agi_font_access_report(scratch.c_str(), bundled.c_str());
	napi_value out = make_string(env, report ? report : "");
	std::free(report);
	return out;
}
/// videoFrameRgb(video, frame): decode a frame and return it as a Uint8Array of RGB24.
///
/// A typed array rather than an object with a buffer inside it, so the caller can hand it
/// straight to `waveSetVideoFrame` without a copy through JS.
napi_value js_video_frame_rgb(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_VIDEO_ARG(video);

	const int32_t width = agi_video_width(video);
	const int32_t height = agi_video_height(video);
	const size_t bytes = static_cast<size_t>(width) * height * 3;
	if (bytes == 0) {
		napi_throw_error(env, nullptr, "videoFrameRgb: the video has no usable size");
		return nullptr;
	}

	void *data = nullptr;
	napi_value array_buffer = nullptr;
	if (napi_create_arraybuffer(env, bytes, &data, &array_buffer) != napi_ok || !data) {
		napi_throw_error(env, nullptr, "videoFrameRgb: could not allocate the frame");
		return nullptr;
	}

	int32_t out_width = 0;
	int32_t out_height = 0;
	const agi_status status =
		agi_video_frame_rgb(video, get_int32(env, argv[1]), static_cast<uint8_t *>(data),
		                    static_cast<int32_t>(bytes), &out_width, &out_height);
	if (status != AGI_OK) {
		napi_throw_error(env, nullptr,
		                 (std::string("videoFrameRgb: ") + agi_last_error()).c_str());
		return nullptr;
	}

	napi_value out = nullptr;
	napi_create_typedarray(env, napi_uint8_array, bytes, array_buffer, 0, &out);
	return out;
}

// ---------------------------------------------------------------------------
// Waveform display
// ---------------------------------------------------------------------------
// The view is wrapped like the audio handles are: a GL surface can outlive the JS object
// that asked for it (a rotation destroys and recreates the XComponent while ArkTS keeps its
// own state), so a raw pointer would eventually be used after the wrapper was collected.

namespace {

/// The property ArkUI sets on an ArkTS XComponentController to carry the native component.
///
/// This is the documented way for native code to reach the OH_NativeXComponent behind an
/// ArkTS XComponent, and the only one reachable through NAPI.
constexpr const char *kNativeXComponentProperty = "__NATIVE_XCOMPONENT_OBJ__";

/// Read the native XComponent out of an ArkTS XComponentController.
OH_NativeXComponent *native_xcomponent_from(napi_env env, napi_value controller) {
	// napi_is_object does not exist in this NAPI version; napi_typeof is the way to ask.
	napi_valuetype type = napi_undefined;
	if (napi_typeof(env, controller, &type) != napi_ok || type != napi_object)
		return nullptr;

	napi_value wrapper = nullptr;
	if (napi_get_named_property(env, controller, kNativeXComponentProperty, &wrapper) != napi_ok)
		return nullptr;

	// The property carries a native pointer rather than a JS object, so it is unwrapped
	// rather than converted.
	void *native = nullptr;
	if (napi_unwrap(env, wrapper, &native) != napi_ok)
		return nullptr;
	return static_cast<OH_NativeXComponent *>(native);
}

void finalise_wave_view(napi_env, void *data, void *) {
	agi_wave_view_destroy(static_cast<agi_wave_view *>(data));
}

/// Unwrap the view from argv[0] or throw, so every entry point below stays one line long.
#define AGI_WAVE_ARG(name) \
	agi_wave_view *name = nullptr; \
	if (napi_unwrap(env, argv[0], reinterpret_cast<void **>(&name)) != napi_ok || !name) { \
		napi_throw_type_error(env, nullptr, "argument is not a wave view"); \
		return nullptr; \
	}

} // namespace

/// waveCreate(audio): a view bound to an audio handle, or to nothing.
napi_value js_wave_create(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	// The audio argument is optional and so may arrive as undefined rather than null.
	// Checking the type first matters: unwrapping undefined fails, but the failure would be
	// reported as "not an audio handle" for a call that simply omitted it.
	agi_audio *audio = nullptr;
	if (argc > 0) {
		napi_valuetype type = napi_undefined;
		if (napi_typeof(env, argv[0], &type) == napi_ok && type == napi_object) {
			if (napi_unwrap(env, argv[0], reinterpret_cast<void **>(&audio)) != napi_ok) {
				napi_throw_type_error(env, nullptr, "waveCreate: argument is not an audio handle");
				return nullptr;
			}
		}
	}

	agi_wave_view *view = agi_wave_view_create(audio);
	if (!view) {
		napi_throw_error(env, nullptr, (std::string("waveCreate: ") + agi_last_error()).c_str());
		return nullptr;
	}

	napi_value handle = nullptr;
	napi_create_object(env, &handle);
	napi_wrap(env, handle, view, finalise_wave_view, nullptr, nullptr);
	return handle;
}

napi_value js_wave_destroy(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_wave_view *view = nullptr;
	if (napi_unwrap(env, argv[0], reinterpret_cast<void **>(&view)) != napi_ok || !view) {
		napi_throw_type_error(env, nullptr, "waveDestroy: argument is not a wave view");
		return nullptr;
	}
	if (!detach_handle(env, argv[0], view)) return nullptr;
	agi_wave_view_destroy(view);
	return nullptr;
}

/// waveAttach(controller, view): wire the view to an ArkTS XComponentController.
///
/// Separate from waveCreate because the ArkTS component does not exist when the view is
/// made: the page creates the view in its state, then hands over the controller once ArkUI
/// has built the component.
napi_value js_wave_attach(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_wave_view *view = nullptr;
	if (napi_unwrap(env, argv[1], reinterpret_cast<void **>(&view)) != napi_ok || !view) {
		napi_throw_type_error(env, nullptr, "waveAttach: second argument is not a wave view");
		return nullptr;
	}

	// Ask for the node handle first.  When that fails the argument is a bare surface holder
	// rather than a controller, which is the other supported shape.
	ArkUI_NodeHandle node = nullptr;
	const int32_t converted = OH_ArkUI_GetNodeHandleFromNapiValue(env, argv[0], &node);

	void *surface = nullptr;
	if (converted == 0 && node != nullptr) {
		surface = OH_ArkUI_SurfaceHolder_Create(node);
		if (!surface) {
			napi_throw_error(env, nullptr,
			                 "waveAttach: could not create a surface holder for that component");
			return nullptr;
		}
	} else {
		surface = native_xcomponent_from(env, argv[0]);
	}

	if (!surface) {
		// Both routes are named, with the node conversion's own result: that number is the
		// difference between "this is not a controller" and "it is one, but ArkUI would not
		// hand over its node".
		char detail[192] = {};
		std::snprintf(detail, sizeof(detail),
		              "waveAttach: neither route worked (node conversion returned %d, node=%p)",
		              converted, static_cast<void *>(node));
		napi_throw_error(env, nullptr, detail);
		return nullptr;
	}

	if (agi_wave_view_attach_xcomponent(view, surface) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("waveAttach: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// waveAttachSurface(surfaceId, view): bind the view to an XComponent surface id.
///
/// The id comes from `XComponentController.getXComponentSurfaceId()`.  This is the route the
/// UI uses, because the documented surface-holder route does not work on this API version:
/// `getXComponentContext()` returns undefined after `onLoad`, and `XComponentController` has
/// no native-component property to fall back on.
napi_value js_wave_attach_surface(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	agi_wave_view *view = nullptr;
	if (napi_unwrap(env, argv[1], reinterpret_cast<void **>(&view)) != napi_ok || !view) {
		napi_throw_type_error(env, nullptr,
		                      "waveAttachSurface: second argument is not a wave view");
		return nullptr;
	}

	// The id is a decimal string holding a uint64.  Parsed here rather than in ArkTS because
	// this is where it is used, and a bad id must fail as a value error rather than being
	// passed on as a plausible-looking zero.
	char buffer[32] = {};
	size_t length = 0;
	if (napi_get_value_string_utf8(env, argv[0], buffer, sizeof(buffer), &length) != napi_ok ||
	    length == 0) {
		napi_throw_type_error(env, nullptr, "waveAttachSurface: surface id is not a string");
		return nullptr;
	}

	uint64_t surface_id = 0;
	try {
		surface_id = std::stoull(buffer);
	} catch (...) {
		napi_throw_error(env, nullptr,
		                 (std::string("waveAttachSurface: surface id is not a number: ") + buffer)
		                     .c_str());
		return nullptr;
	}

	if (agi_wave_view_attach_surface(view, surface_id) != AGI_OK) {
		napi_throw_error(env, nullptr,
		                 (std::string("waveAttachSurface: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// waveSetRange(view, startMs, msPerPixel, widthPx, heightPx).
napi_value js_wave_set_range(napi_env env, napi_callback_info info) {
	size_t argc = 5;
	napi_value argv[5] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);

	if (agi_wave_view_set_range(view, get_double(env, argv[1]), get_double(env, argv[2]),
	                            get_int32(env, argv[3]), get_int32(env, argv[4])) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("waveSetRange: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// waveView(view): the viewport state, so ArkTS sizes its gestures in the same space.
napi_value js_wave_view(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);

	napi_value out = nullptr;
	napi_create_object(env, &out);
	set(env, out, "startMs", make_double(env, agi_wave_view_start_ms(view)));
	set(env, out, "msPerPixel", make_double(env, agi_wave_view_ms_per_pixel(view)));
	return out;
}

/// waveScroll(view, dxPx).
napi_value js_wave_scroll(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);

	if (agi_wave_view_scroll_px(view, get_double(env, argv[1])) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("waveScroll: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// waveZoom(view, factor, anchorPx).
napi_value js_wave_zoom(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);

	if (agi_wave_view_zoom_at_px(view, get_double(env, argv[1]), get_double(env, argv[2])) !=
	    AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("waveZoom: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

napi_value js_wave_time_at_px(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);
	return make_double(env, agi_wave_view_time_at_px(view, get_double(env, argv[1])));
}

napi_value js_wave_px_at_time(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);
	return make_double(env, agi_wave_view_px_at_time(view, get_double(env, argv[1])));
}

/// waveSetCursor(view, ms): a negative value hides the cursor.
napi_value js_wave_set_cursor(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);

	if (agi_wave_view_set_cursor_ms(view, get_double(env, argv[1])) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("waveSetCursor: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// waveSetAudio(view, audio): point the display at a different source.
napi_value js_wave_set_audio(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);

	agi_audio *audio = nullptr;
	napi_valuetype type = napi_undefined;
	if (napi_typeof(env, argv[1], &type) == napi_ok && type == napi_object) {
		if (napi_unwrap(env, argv[1], reinterpret_cast<void **>(&audio)) != napi_ok) {
			napi_throw_type_error(env, nullptr, "waveSetAudio: argument is not an audio handle");
			return nullptr;
		}
	}

	if (agi_wave_view_set_audio(view, audio) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("waveSetAudio: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// waveSetDecorations(view, spans, markers): replace both arrays in one round trip.
///
/// One call rather than two because a UI always updates them together, and a redraw between
/// the two would show spans from the new state over markers from the old -- a one-frame
/// inconsistency that is very hard to attribute later.
napi_value js_wave_set_decorations(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);

	std::vector<agi_wave_span> spans;
	uint32_t span_count = 0;
	if (napi_get_array_length(env, argv[1], &span_count) == napi_ok) {
		spans.reserve(span_count);
		for (uint32_t i = 0; i < span_count; ++i) {
			napi_value element = nullptr;
			if (napi_get_element(env, argv[1], i, &element) != napi_ok)
				continue;
			agi_wave_span span = {};
			napi_value field = nullptr;
			if (napi_get_named_property(env, element, "beginMs", &field) == napi_ok)
				span.begin_ms = get_double(env, field);
			if (napi_get_named_property(env, element, "endMs", &field) == napi_ok)
				span.end_ms = get_double(env, field);
			if (napi_get_named_property(env, element, "style", &field) == napi_ok)
				span.style = get_int32(env, field);
			spans.push_back(span);
		}
	}

	std::vector<double> markers;
	uint32_t marker_count = 0;
	if (napi_get_array_length(env, argv[2], &marker_count) == napi_ok) {
		markers.reserve(marker_count);
		for (uint32_t i = 0; i < marker_count; ++i) {
			napi_value element = nullptr;
			if (napi_get_element(env, argv[2], i, &element) == napi_ok)
				markers.push_back(get_double(env, element));
		}
	}

	agi_wave_view_set_spans(view, spans.empty() ? nullptr : spans.data(),
	                        static_cast<int32_t>(spans.size()));
	agi_wave_view_set_markers(view, markers.empty() ? nullptr : markers.data(),
	                          static_cast<int32_t>(markers.size()));
	return make_bool(env, true);
}

/// waveTouch(view, action, xPx, yPx, pointerCount): the seek time, or -1.
napi_value js_wave_touch(napi_env env, napi_callback_info info) {
	size_t argc = 5;
	napi_value argv[5] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);

	return make_double(env, agi_wave_view_touch(view, get_int32(env, argv[1]),
	                                             get_double(env, argv[2]),
	                                             get_double(env, argv[3]),
	                                             get_int32(env, argv[4])));
}

/// waveSetVideoFrame(view, rgb, width, height, opacity): draw a frame behind the waveform.
///
/// `rgb` arrives as a Uint8Array of packed RGB24, which is what the video provider fills.
napi_value js_wave_set_video_frame(napi_env env, napi_callback_info info) {
	size_t argc = 5;
	napi_value argv[5] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);

	const int32_t width = get_int32(env, argv[2]);
	const int32_t height = get_int32(env, argv[3]);
	const double opacity = get_double(env, argv[4]);

	// Hiding needs no pixels, so a zero opacity is valid without an array.
	if (opacity <= 0.0) {
		if (agi_wave_view_set_video_frame(view, nullptr, 0, 0, 0.0f) != AGI_OK) {
			napi_throw_error(env, nullptr,
			                 (std::string("waveSetVideoFrame: ") + agi_last_error()).c_str());
			return nullptr;
		}
		return make_bool(env, true);
	}

	bool is_typed_array = false;
	if (napi_is_typedarray(env, argv[1], &is_typed_array) != napi_ok || !is_typed_array) {
		napi_throw_type_error(env, nullptr, "waveSetVideoFrame: the frame must be a Uint8Array");
		return nullptr;
	}

	napi_typedarray_type type = napi_uint8_array;
	size_t length = 0;
	void *data = nullptr;
	napi_value array_buffer = nullptr;
	size_t byte_offset = 0;
	if (napi_get_typedarray_info(env, argv[1], &type, &length, &data, &array_buffer,
	                             &byte_offset) != napi_ok ||
	    type != napi_uint8_array || !data) {
		napi_throw_type_error(env, nullptr, "waveSetVideoFrame: the frame must be a Uint8Array");
		return nullptr;
	}

	const size_t needed = static_cast<size_t>(width) * height * 3;
	if (width <= 0 || height <= 0 || length < needed) {
		napi_throw_type_error(env, nullptr,
		                      "waveSetVideoFrame: the array is smaller than the frame");
		return nullptr;
	}

	if (agi_wave_view_set_video_frame(view, static_cast<const uint8_t *>(data), width, height,
	                                  static_cast<float>(opacity)) != AGI_OK) {
		napi_throw_error(env, nullptr,
		                 (std::string("waveSetVideoFrame: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// waveSetSubtitleLayer(view, rgba, width, height): show a rendered subtitle line.
///
/// `rgba` is the **already composited** layer -- RGBA, four bytes per pixel, with the line's colour
/// in RGB and its coverage in A.  Producing it from libass's image list happens in C++ (see
/// `agi_wave_view_set_subtitle_lines`), so ArkTS never has to touch libass's layout and never has to
/// composite overlapping images itself.
///
/// Passing a zero size, or a null array, clears the layer: "no line on screen at this timestamp" is
/// the common case while scrubbing, and it must be expressible without a special call.
napi_value js_wave_set_subtitle_layer(napi_env env, napi_callback_info info) {
	size_t argc = 4;
	napi_value argv[4] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);

	const int32_t width = get_int32(env, argv[2]);
	const int32_t height = get_int32(env, argv[3]);

	if (width <= 0 || height <= 0) {
		agi_wave_view_set_subtitle_layer_empty(view);
		return make_bool(env, true);
	}

	bool is_typed_array = false;
	if (napi_is_typedarray(env, argv[1], &is_typed_array) != napi_ok || !is_typed_array) {
		napi_throw_type_error(env, nullptr, "waveSetSubtitleLayer: the layer must be a Uint8Array");
		return nullptr;
	}

	napi_typedarray_type type = napi_uint8_array;
	size_t length = 0;
	void *data = nullptr;
	napi_value array_buffer = nullptr;
	size_t byte_offset = 0;
	if (napi_get_typedarray_info(env, argv[1], &type, &length, &data, &array_buffer, &byte_offset)
	        != napi_ok ||
	    type != napi_uint8_array || !data) {
		napi_throw_type_error(env, nullptr, "waveSetSubtitleLayer: the layer must be a Uint8Array");
		return nullptr;
	}

	// Four bytes per pixel, unlike the video path's three: this layer carries alpha, which is the
	// whole point of it.
	const size_t needed = static_cast<size_t>(width) * height * 4;
	if (length < needed) {
		napi_throw_type_error(env, nullptr,
		                      "waveSetSubtitleLayer: the array is smaller than the layer");
		return nullptr;
	}

	if (agi_wave_view_set_subtitle_layer(view, static_cast<const uint8_t *>(data), width, height)
	    != AGI_OK) {
		napi_throw_error(env, nullptr,
		                 (std::string("waveSetSubtitleLayer: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// renderSubtitleLine(script, atMs, width, height): render a subtitle line and return its layer.
///
/// Returns `{ layer: Uint8Array, width, height, images, family }`, where `layer` is RGBA with the
/// line's colour in RGB and its coverage in A, ready for `waveSetSubtitleLayer`.
///
/// **The whole libass lifecycle is behind this one call.**  Keeping an `ASS_Library`, a renderer and
/// a track alive across frames, deciding when a script has changed, choosing a font and flattening
/// libass's overlapping image list are all things ArkTS would have to reproduce exactly.  It passes
/// text in and gets pixels back.
///
/// `images` is the number of libass images composited, which is **not** the number of glyphs: a
/// glyph contributes separate fill, outline and shadow entries.  It is reported because 0 means
/// "nothing on screen at this timestamp", which a caller needs to distinguish from a failure.
napi_value js_subtitle_fonts(napi_env env, napi_callback_info) {
	return make_string(env, agi_subtitle_font_names());
}

napi_value js_subtitle_font_store(napi_env env, napi_callback_info info) {
	size_t argc = 3;
	napi_value argv[3] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	std::string base, action;
	int32_t value = -1;
	if (argc != 3 || !read_string(env, argv[0], base) || !read_string(env, argv[1], action) ||
	    napi_get_value_int32(env, argv[2], &value) != napi_ok) return make_string(env, "-无效的字体操作");
	return make_string(env, agi_subtitle_font_store(base.c_str(), action.c_str(), value));
}

napi_value js_render_subtitle_line(napi_env env, napi_callback_info info) {
	size_t argc = 4;
	napi_value argv[4] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	const std::string script = get_string(env, argv[0]);
	const int64_t at_ms = static_cast<int64_t>(get_double(env, argv[1]));
	const int32_t width = get_int32(env, argv[2]);
	const int32_t height = get_int32(env, argv[3]);

	napi_value result = nullptr;
	napi_create_object(env, &result);

	if (script.empty() || width <= 0 || height <= 0) {
		// "Nothing to render" is a normal state, not an error: the caller asked for no script or a
		// zero-sized frame, and both mean there is no layer rather than that something went wrong.
		napi_set_named_property(env, result, "width", make_int32(env, 0));
		napi_set_named_property(env, result, "height", make_int32(env, 0));
		napi_set_named_property(env, result, "images", make_int32(env, 0));
		return result;
	}

	const int32_t images = agi_subtitle_render_frame(script.c_str(), at_ms, width, height);
	if (images < 0) {
		napi_throw_error(env, nullptr, (std::string("renderSubtitleLine: ") + agi_last_error()).c_str());
		return nullptr;
	}

	int32_t layer_width = 0;
	int32_t layer_height = 0;
	const uint8_t *layer = agi_subtitle_layer_data(&layer_width, &layer_height);

	napi_set_named_property(env, result, "images", make_int32(env, images));
	napi_set_named_property(env, result, "width", make_int32(env, layer_width));
	napi_set_named_property(env, result, "height", make_int32(env, layer_height));

	// The contents, measured rather than assumed.  A layer of the right size full of zeroes would
	// satisfy every structural check and show nothing, so the caller is told how much of it is
	// actually covered and where -- the same three facts the shell-program checks assert.
	{
		int32_t covered = 0;
		int32_t min_x = 0;
		int32_t min_y = 0;
		int32_t max_x = 0;
		int32_t max_y = 0;
		agi_subtitle_layer_measure(&covered, &min_x, &min_y, &max_x, &max_y);
		napi_set_named_property(env, result, "covered", make_int32(env, covered));
		napi_set_named_property(env, result, "minX", make_int32(env, min_x));
		napi_set_named_property(env, result, "minY", make_int32(env, min_y));
		napi_set_named_property(env, result, "maxX", make_int32(env, max_x));
		napi_set_named_property(env, result, "maxY", make_int32(env, max_y));
	}

	const char *family = agi_subtitle_font_family();
	if (family) {
		napi_value text = nullptr;
		napi_create_string_utf8(env, family, NAPI_AUTO_LENGTH, &text);
		napi_set_named_property(env, result, "family", text);
	}

	if (layer && layer_width > 0 && layer_height > 0) {
		// One `memcpy` of the layer into an ArrayBuffer, then a Uint8Array view over that.
		//
		// This is a copy, and it is worth saying why rather than claiming an optimisation that is
		// not available: **N-API has no call that adopts an existing pointer into an ArrayBuffer**.
		// The alternatives are an external ArrayBuffer (which takes a finaliser and would free
		// memory this module still owns) or a `napi_buffer`, which is Node-specific.  So the layer
		// is copied once per frame -- the same order of cost as the texture upload that follows it,
		// and far below the decode a scrub already does.
		const size_t bytes = static_cast<size_t>(layer_width) * layer_height * 4;
		void *owned = nullptr;
		napi_value buffer = nullptr;
		if (napi_create_arraybuffer(env, bytes, &owned, &buffer) == napi_ok && owned) {
			std::memcpy(owned, layer, bytes);
			napi_value typed = nullptr;
			if (napi_create_typedarray(env, napi_uint8_array, bytes, buffer, 0, &typed) == napi_ok)
				napi_set_named_property(env, result, "layer", typed);
		}
	}
	return result;
}

/// glProbe(): run a standalone GL texture test and return its report.
///
/// Shares no code with the waveform renderer, so its result says whether a failing texture lookup
/// is the driver or something the application sets.  The report ends with a VERDICT line.
/// glProbeInContext(on): arm the in-context probe, which runs when the renderer makes its context
/// current.  It draws over the framebuffer once, so it is off unless asked for.
napi_value js_gl_probe_in_context(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_gl_probe_set_requested(get_int32(env, argv[0]));
	return make_bool(env, true);
}

/// setProbeFrame(n): run the in-context probe on frame n, or -1 for never.
/// setSubtitleGeometry(on): draw the subtitle from its coverage mask as geometry rather than
/// sampling it as a texture.  The texture route is not understood; this one does not depend on it.
napi_value js_set_subtitle_geometry(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_wave_render_set_subtitle_geometry(get_int32(env, argv[0]));
	return make_bool(env, true);
}

napi_value js_set_probe_frame(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	double frame = -1;
	napi_get_value_double(env, argv[0], &frame);
	agi_wave_render_set_probe_frame(static_cast<int64_t>(frame));
	return make_bool(env, true);
}

/// processRssKb(): this process's resident set size, in kilobytes, or -1.
///
/// Exists because the cost of the undo snapshot cannot be settled by timing alone.  A full
/// document copy of ten thousand lines should take milliseconds, and `ager_doc_clone` measured at
/// one to two -- which is either surprisingly fast or a sign the strings are shared.  Memory is the
/// measurement that tells those apart, and it is the one the user actually pays.
napi_value js_process_rss_kb(napi_env env, napi_callback_info info) {
	(void)info;
	std::FILE *file = std::fopen("/proc/self/statm", "r");
	if (!file) {
		return make_int32(env, -1);
	}
	long total = 0;
	long resident = 0;
	const int read = std::fscanf(file, "%ld %ld", &total, &resident);
	std::fclose(file);
	if (read != 2) {
		return make_int32(env, -1);
	}
	// statm reports pages; the platform page size is 4 KiB.
	return make_int32(env, static_cast<int32_t>(resident * 4));
}

napi_value js_gl_probe(napi_env env, napi_callback_info info) {
	(void)info;
	char *report = agi_gl_probe_report();
	if (!report) {
		napi_throw_error(env, nullptr, "glProbe: no report");
		return nullptr;
	}
	napi_value text = nullptr;
	napi_create_string_utf8(env, report, NAPI_AUTO_LENGTH, &text);
	std::free(report);
	return text;
}

/// setSubtitleVariant(solid, showUv): pick a diagnostic variant of the subtitle fragment stage.
///
/// Both variants exist to answer "is the quad rasterised at all", which the ordinary path cannot:
/// a correct layer, a correct rectangle and no GL error look identical whether the rectangle was
/// drawn and sampled to nothing, or never drawn.
///
/// Must be called before the GL context is created, so it is applied from `aboutToAppear` rather
/// than from the code that submits the layer.
napi_value js_set_subtitle_variant(napi_env env, napi_callback_info info) {
	size_t argc = 2;
	napi_value argv[2] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	agi_wave_render_set_subtitle_variant(get_int32(env, argv[0]), get_int32(env, argv[1]));
	return make_bool(env, true);
}

/// dumpSubtitleLayer(path): write the last rendered layer to a PGM file.
///
/// For looking at the layer on its own, which is a different question from looking at the screen:
/// the measurement proves text exists, but only the pixels say whether it is white or black, and a
/// black layer draws nothing while satisfying every count.
napi_value js_dump_subtitle_layer(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

	const std::string path = get_string(env, argv[0]);
	if (path.empty()) {
		napi_throw_type_error(env, nullptr, "dumpSubtitleLayer: no path");
		return nullptr;
	}
	const int32_t written = agi_subtitle_layer_dump(path.c_str());
	// Printed rather than silent: "there was nothing to write" and "the path was wrong" look the
	// same from the caller, which only gets a boolean back.
	std::printf("[subtitle] layer dump to %s: %s\n", path.c_str(),
	            written ? "written" : "nothing to write");
	std::fflush(stdout);
	return make_bool(env, written != 0);
}

/// waveRender(view): draw now, rather than waiting for the next surface event.
napi_value js_wave_render(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);

	if (agi_wave_view_render(view) != AGI_OK) {
		napi_throw_error(env, nullptr, (std::string("waveRender: ") + agi_last_error()).c_str());
		return nullptr;
	}
	return make_bool(env, true);
}

/// waveReady(view): whether a GL surface exists yet.
napi_value js_wave_ready(napi_env env, napi_callback_info info) {
	size_t argc = 1;
	napi_value argv[1] = {};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	AGI_WAVE_ARG(view);
	return make_bool(env, agi_wave_view_ready(view) != 0);
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------
napi_value Init(napi_env env, napi_value exports) {
	napi_property_descriptor desc[] = {
		// module info
		{"version", nullptr, js_version, nullptr, nullptr, nullptr, napi_default, nullptr},
	{"lastError", nullptr, js_last_error, nullptr, nullptr, nullptr, napi_default, nullptr},
		// document lifetime
		{"create", nullptr, js_create, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"clone", nullptr, js_clone, nullptr, nullptr, nullptr, napi_default, nullptr},
		// io
		{"load", nullptr, js_load, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"loadFile", nullptr, js_load_file, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"saveFile", nullptr, js_save_file, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"serialize", nullptr, js_serialize, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"changes", nullptr, js_changes, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"changesAll", nullptr, js_changes_all, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"changePriors", nullptr, js_change_priors, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"changeMask", nullptr, js_change_mask, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"clearChanges", nullptr, js_clear_changes, nullptr, nullptr, nullptr, napi_default, nullptr},
		// read
		{"summary", nullptr, js_summary, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"lines", nullptr, js_lines, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"styles", nullptr, js_styles, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"info", nullptr, js_info, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"setInfo", nullptr, js_set_info, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"removeInfo", nullptr, js_remove_info, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"attachments", nullptr, js_attachments, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"attachmentInsert", nullptr, js_attachment_insert, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"attachmentRemove", nullptr, js_attachment_remove, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"attachmentExtract", nullptr, js_attachment_extract, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"audioFilePath", nullptr, js_audio_file_path, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"audioCandidates", nullptr, js_audio_candidates, nullptr, nullptr, nullptr, napi_default, nullptr},
		// Audio timing controller.  Upstream's own timing logic, which the device-side checks
		// already exercise; these bindings only make it reachable from ArkTS.
		{"timingCreate", nullptr, js_timing_create, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingCreateKaraoke", nullptr, js_timing_create_karaoke, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingDestroy", nullptr, js_timing_destroy, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingSetAudio", nullptr, js_timing_set_audio, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingStyleSpans", nullptr, js_timing_style_spans, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingActiveRange", nullptr, js_timing_active_range, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingSelectLine", nullptr, js_timing_select_line, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingActiveLine", nullptr, js_timing_active_line, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingNext", nullptr, js_timing_next, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingPrev", nullptr, js_timing_prev, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingCommit", nullptr, js_timing_commit, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingRevert", nullptr, js_timing_revert, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingGrab", nullptr, js_timing_grab, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingDragTo", nullptr, js_timing_drag_to, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingAddLeadIn", nullptr, js_timing_add_lead_in, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingAddLeadOut", nullptr, js_timing_add_lead_out, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingModifyStart", nullptr, js_timing_modify_start, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"timingModifyLength", nullptr, js_timing_modify_length, nullptr, nullptr, nullptr, napi_default, nullptr},
		// edit
		{"setLineText", nullptr, js_set_line_text, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"setLineTimes", nullptr, js_set_line_times, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"setLineStyle", nullptr, js_set_line_style, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"setLineComment", nullptr, js_set_line_comment, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"setLineActor", nullptr, js_set_line_actor, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"setLineEffect", nullptr, js_set_line_effect, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"setLineLayer", nullptr, js_set_line_layer, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"setLineMargins", nullptr, js_set_line_margins, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"lineAt", nullptr, js_line_at, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"lineCount", nullptr, js_line_count, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"insertLine", nullptr, js_insert_line, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"removeLine", nullptr, js_remove_line, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"removeLinesWithText", nullptr, js_remove_lines_with_text, nullptr, nullptr, nullptr, napi_default, nullptr},
		// bulk operations
		{"shiftTimes", nullptr, js_shift_times, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"scaleTimes", nullptr, js_scale_times, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"sortLines", nullptr, js_sort_lines, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"stripTags", nullptr, js_strip_tags, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"stripComments", nullptr, js_strip_comments, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"mergeIdentical", nullptr, js_merge_identical, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"recombineOverlaps", nullptr, js_recombine_overlaps, nullptr, nullptr, nullptr, napi_default, nullptr},
		// selection / multi-line editing
		{"removeLines", nullptr, js_remove_lines, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"moveLine", nullptr, js_move_line, nullptr, nullptr, nullptr, napi_default, nullptr},
		// clipboard block
		{"copyLines", nullptr, js_copy_lines, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"pasteLines", nullptr, js_paste_lines, nullptr, nullptr, nullptr, napi_default, nullptr},
		// find and replace
		{"find", nullptr, js_find, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"replace", nullptr, js_replace, nullptr, nullptr, nullptr, napi_default, nullptr},
		// syntax highlighting
		{"highlight", nullptr, js_highlight, nullptr, nullptr, nullptr, napi_default, nullptr},
		// Platform audio self-test.  Only meaningful inside the application: the
		// OHOS media stack needs the ArkTS runtime, so a shell harness cannot run it.
		{"audioSelftest", nullptr, js_audio_selftest, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoSelftest", nullptr, js_video_selftest, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoProbe", nullptr, js_video_probe, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoProviderProbe", nullptr, js_video_provider_probe, nullptr, nullptr, nullptr, napi_default, nullptr},
		// Video controller: a position in the video, and the time arithmetic around it.
		{"videoOpen", nullptr, js_video_open, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoClose", nullptr, js_video_close, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoWidth", nullptr, js_video_width, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoHeight", nullptr, js_video_height, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoFps", nullptr, js_video_fps, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoDurationMs", nullptr, js_video_duration_ms, nullptr, nullptr, nullptr, napi_default, nullptr},
	{"videoFrameCount", nullptr, js_video_frame_count, nullptr, nullptr, nullptr, napi_default, nullptr},
	{"videoKeyframesBuildMs", nullptr, js_video_keyframes_build_ms, nullptr, nullptr, nullptr, napi_default, nullptr},
{"videoLastFramePasses", nullptr, js_video_last_frame_passes, nullptr, nullptr, nullptr, napi_default, nullptr},
{"videoLastFrameDecoded", nullptr, js_video_last_frame_decoded, nullptr, nullptr, nullptr, napi_default, nullptr},
{"videoWindowHits", nullptr, js_video_window_hits, nullptr, nullptr, nullptr, napi_default, nullptr},
{"videoWindowMisses", nullptr, js_video_window_misses, nullptr, nullptr, nullptr, napi_default, nullptr},
	{"videoKeyframeCount", nullptr, js_video_keyframe_count, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoControllerCreate", nullptr, js_video_controller_create, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoControllerDestroy", nullptr, js_video_controller_destroy, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoFrame", nullptr, js_video_frame, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoJumpToFrame", nullptr, js_video_jump_to_frame, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoJumpToTime", nullptr, js_video_jump_to_time, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoNextFrame", nullptr, js_video_next_frame, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoPrevFrame", nullptr, js_video_prev_frame, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoNextKeyframe", nullptr, js_video_next_keyframe, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoPrevKeyframe", nullptr, js_video_prev_keyframe, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoFrameStartMs", nullptr, js_video_frame_start_ms, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoFrameAtMs", nullptr, js_video_frame_at_ms, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoFrameRgb", nullptr, js_video_frame_rgb, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"fontAccessReport", nullptr, js_font_access_report, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoDisplaySize", nullptr, js_video_display_size, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"videoTimecode", nullptr, js_video_timecode, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"docVideoPosition", nullptr, js_doc_video_position, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"docSetVideoPosition", nullptr, js_doc_set_video_position, nullptr, nullptr, nullptr, napi_default, nullptr},
		// Audio and playback.  Handles are napi_wrap'd objects, so the lifetime of the
		// native source is tied to the JS value that received it.
		{"decodePeaks", nullptr, js_decode_peaks, nullptr, nullptr, nullptr, napi_default, nullptr},
		// Incremental long-video waveform jobs.  The decoder state stays in native
		// process memory keyed by a small integer; only peaks cross between runtimes.
		{"keyStep", nullptr, js_key_step, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"keyRelease", nullptr, js_key_release, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveStart", nullptr, js_wave_start, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveStep", nullptr, js_wave_step, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveCancel", nullptr, js_wave_cancel, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveRelease", nullptr, js_wave_release, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveChecksum", nullptr, js_wave_checksum, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveOverview", nullptr, js_wave_overview, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"audioOpen", nullptr, js_audio_open, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"audioClose", nullptr, js_audio_close, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"audioInfo", nullptr, js_audio_info, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"audioWaveform", nullptr, js_audio_waveform, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"audioSamples", nullptr, js_audio_samples, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"playerCreate", nullptr, js_player_create, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"playerDestroy", nullptr, js_player_destroy, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"playerPlay", nullptr, js_player_play, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"playerStop", nullptr, js_player_stop, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"playerState", nullptr, js_player_state, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"playerSetVolume", nullptr, js_player_set_volume, nullptr, nullptr, nullptr, napi_default, nullptr},
		// Waveform display.  The view is wrapped so its GL surface cannot outlive it.
		{"waveCreate", nullptr, js_wave_create, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveDestroy", nullptr, js_wave_destroy, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveAttach", nullptr, js_wave_attach, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveAttachSurface", nullptr, js_wave_attach_surface, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveSetRange", nullptr, js_wave_set_range, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveView", nullptr, js_wave_view, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveScroll", nullptr, js_wave_scroll, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveZoom", nullptr, js_wave_zoom, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveTimeAtPx", nullptr, js_wave_time_at_px, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"wavePxAtTime", nullptr, js_wave_px_at_time, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveSetCursor", nullptr, js_wave_set_cursor, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveSetAudio", nullptr, js_wave_set_audio, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveSetDecorations", nullptr, js_wave_set_decorations, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveSetVideoFrame", nullptr, js_wave_set_video_frame, nullptr, nullptr, nullptr, napi_default, nullptr},
		// The rendered subtitle line, as a finished RGBA layer.  The compositing of libass's
		// overlapping image list happens in C++, so ArkTS never has to know that layout.
		{"waveSetSubtitleLayer", nullptr, js_wave_set_subtitle_layer, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"dumpSubtitleLayer", nullptr, js_dump_subtitle_layer, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"setSubtitleVariant", nullptr, js_set_subtitle_variant, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"glProbe", nullptr, js_gl_probe, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"processRssKb", nullptr, js_process_rss_kb, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"setProbeFrame", nullptr, js_set_probe_frame, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"setSubtitleGeometry", nullptr, js_set_subtitle_geometry, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"glProbeInContext", nullptr, js_gl_probe_in_context, nullptr, nullptr, nullptr, napi_default, nullptr},
		// Renders with libass and returns the layer in one call, so ArkTS never holds a libass object.
		{"subtitleFontNames", nullptr, js_subtitle_fonts, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"subtitleFontStore", nullptr, js_subtitle_font_store, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"renderSubtitleLine", nullptr, js_render_subtitle_line, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveTouch", nullptr, js_wave_touch, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveRender", nullptr, js_wave_render, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"waveReady", nullptr, js_wave_ready, nullptr, nullptr, nullptr, napi_default, nullptr},
		// styles
		{"getStyle", nullptr, js_get_style, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"addStyle", nullptr, js_add_style, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"updateStyle", nullptr, js_update_style, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"removeStyle", nullptr, js_remove_style, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"moveStyle", nullptr, js_move_style, nullptr, nullptr, nullptr, napi_default, nullptr},
	};

	napi_define_properties(env, exports, sizeof(desc) / sizeof(desc[0]), desc);

	// Restore the default hilog sink in case an earlier library installed one.
	agi_ohos_install_log_sink();
	return exports;
}

} // namespace

static napi_module g_aegisub_module = {
	1,                      // nm_version
	0,                      // nm_flags
	nullptr,                // nm_filename
	Init,                   // nm_register_func
	"libaegisub_ohos",      // nm_modname
	nullptr,                // nm_priv
	nullptr,                // reserved
};

extern "C" __attribute__((constructor)) void RegisterAegisubModule(void) {
	napi_module_register(&g_aegisub_module);
}
