// Aegisub on OHOS -- shared internals of the C API implementation.
//
// The C API is split across several translation units so that a platform feature
// can be added without growing one enormous file:
//
//     agi_core_c_api.cpp    documents, lines, styles, search, diagnostics
//     agi_audio_c_api.cpp   audio decoding and waveform summarisation
//     agi_timing_c_api.cpp  the audio timing controller
//
// All of them share the same error channel -- agi_last_error() -- and the same
// lazily-built preference system, so those live here rather than being duplicated
// per file.  This header is *not* installed and is not part of the public contract;
// agi_core_c_api.h remains the only source of truth for the ABI.
//
// It is separate from agi_core_c_api.h because these are definitions with internal
// linkage requirements, not API surface.

#pragma once

#include "agi_core_c_api.h"

#include <libaegisub/audio/provider.h>

#include <string>

namespace agi { struct Context; }

/// Ensure the preference system exists before anything reads OPT_GET().
///
/// Idempotent.  Defined in agi_core_c_api.cpp; see native/port/options_ohos.cpp for
/// what it constructs.  Every entry point that touches the core calls this first,
/// because several parts of the core read options during construction.
void ensure_options();

/// Discard the current thread's last error.
void clear_error();

/// Record an error for agi_last_error() and return the status, so callers can
/// write `return fail(AGI_ERR_IO, "...")`.
agi_status fail(agi_status status, std::string message);

/// The context a document belongs to, creating it on first use.
///
/// ## Why documents have a context at all
///
/// Upstream's `agi::Context` is the GUI's service locator and owns the subtitle file
/// as a `unique_ptr<AssFile>`; `agi_doc` owns its file by value, because the port's
/// C API is handle-based and a document must not depend on a GUI object graph
/// existing.  The timing controllers, however, insist on a context: they reach
/// through it for the file (`c->ass`), the selection and the audio controller.
///
/// Rather than change either ownership model, a document carries an *optional*
/// companion context that shares its file.  It is built the first time something
/// needs one and lives exactly as long as the document.  Documents that are only
/// edited (which is every document in the CLI test suite) never build one, so the
/// subtitle core stays free of the timing machinery.
///
/// Returns nullptr only when `doc` is null.
agi::Context *agi_doc_context(agi_doc *doc);

/// Release a document's companion context, if it has one.
///
/// Must be called before the document's file is destroyed, because the context
/// borrows it.  Called by agi_doc_free(); exposed so that the lifetime is explicit
/// rather than an invisible coupling between two translation units.
void agi_doc_drop_context(agi_doc *doc);

/// The subtitle file inside a document.
///
/// Needed by the timing API to hand the file to a context, and by the checks to
/// inspect what a timing operation actually changed.
///
/// Declared as a class, not a struct: upstream defines `class AssFile` and mixing the
/// two tags is a mismatched-tags warning now and a potential link error under an ABI
/// that mangles tags.
class AssFile;
AssFile *agi_doc_file(agi_doc *doc);

/// The decoded audio behind an audio handle, or nullptr when there is none.
///
/// `agi_audio` is opaque outside agi_audio_c_api.cpp, so the timing API cannot reach
/// the provider itself.  Returning the raw pointer (rather than the shared_ptr) is
/// deliberate: the timing controller borrows it, and the shared ownership that keeps it
/// alive during playback belongs to the player, not to this call.
struct agi_audio;
agi::AudioProvider *agi_audio_provider(agi_audio *audio);

// The waveform view's internal contract -- the struct plus the renderer hooks -- lives in
// agi_wave_internal.h, which only the two files that make up the audio display include.
// The public C API keeps passing `agi_wave_view *` around as an opaque handle, and the CLI
// build swaps the renderer for a stub, so nothing else needs to see inside.

