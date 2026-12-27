// Aegisub on OHOS -- the waveform renderer's hooks, for builds with no ArkUI surface.
//
// Why this exists
// ---------------
// agi_wave_view.cpp owns the viewport arithmetic and the gesture handling, and needs
// neither OpenGL nor ArkUI -- which is exactly why it is split out: the CLI checks can
// exercise the coordinate transforms on a device without an XComponent.
//
// The real renderer (agi_wave_render_ohos.cpp) does link ArkUI, through
// libace_ndk.z.so for the XComponent callbacks.  That library depends on
// libace_napi.z.so, which depends on libark_jsruntime.so -- symbols that exist only inside
// an ArkTS application process.  A shell program that links them cannot start at all, as
// the media stack already demonstrated (see docs/STATUS.md).
//
// So the two hooks the view calls are stubbed here for the CLI, and the real ones are
// compiled only into the shared library.  The stubs are honest no-ops: there is no surface
// in a shell program, so "render nothing" is the correct behaviour rather than a
// placeholder.  agi_wave_view_render() and agi_wave_view_ready() are implemented in
// agi_wave_view.cpp itself for this build, where they report that no surface exists.

#include "agi_internal.h"
#include "agi_wave_internal.h"

#include "agi_core_c_api.h"

#include <libaegisub/exception.h>

extern "C" void agi_wave_view_detach_render(agi_wave_view *) {
	// No renderer was ever attached, so there is nothing to release.
}

extern "C" void agi_wave_view_request_render(agi_wave_view *) {
	// Nothing draws in this build.  Deliberately silent: every mutating entry point calls
	// this, so logging here would produce a line per scroll event.
}

extern "C" int32_t agi_wave_render_has_surface(const agi_wave_view *) {
	// A shell program has no XComponent and therefore no surface.  Reporting that is what
	// lets agi_wave_view_render() return AGI_ERR_IO with an accurate reason instead of
	// pretending to draw.
	return 0;
}

extern "C" agi_status agi_wave_render_draw(agi_wave_view *) {
	// Unreachable through the public API, because agi_wave_view_render() checks
	// has_surface() first.  Kept so this file defines the whole hook set and a future
	// caller cannot link-fail on a missing symbol.
	return AGI_ERR_IO;
}

extern "C" agi_status agi_wave_view_attach_surface(agi_wave_view *view, uint64_t) {
	// The argument check matches the real implementation, so the CLI checks agree with the
	// device about a plain API contract.
	if (!view) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_attach_surface: no view");
		return AGI_ERR_INVALID_ARG;
	}

	fail(AGI_ERR_NOT_IMPLEMENTED,
	     "agi_wave_view_attach_surface: this build has no ArkUI surface");
	return AGI_ERR_NOT_IMPLEMENTED;
}

extern "C" agi_status agi_wave_view_attach_xcomponent(agi_wave_view *view, void *component) {
	// The argument check comes first, and matches the real implementation exactly.  A stub
	// that returned NOT_IMPLEMENTED for a null component too would make the CLI checks
	// disagree with the device about a plain API contract -- which is worse than having no
	// check at all, because the CLI is where that contract is tested.
	if (!view || !component) {
		fail(AGI_ERR_INVALID_ARG, "agi_wave_view_attach_xcomponent: null argument");
		return AGI_ERR_INVALID_ARG;
	}

	// There is no XComponent in a shell program, so there is nothing to attach to.  This is
	// the honest answer rather than a stub that reports success: a caller that got OK here
	// would then wait for callbacks that can never arrive.
	fail(AGI_ERR_NOT_IMPLEMENTED,
	     "agi_wave_view_attach_xcomponent: this build has no ArkUI surface");
	return AGI_ERR_NOT_IMPLEMENTED;
}
