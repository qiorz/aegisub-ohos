// Aegisub on OHOS -- minimal agi::Context.
//
// Why this is not a copy of upstream
// ---------------------------------
// Upstream's `include/aegisub/context.h` is the GUI's service locator: 23 members
// covering the subtitle grid, video display, audio box, automation, dialogs, the
// wx parent window and so on.  None of that exists here, and almost none of it is
// reachable from the code being ported.
//
// What the audio timing controllers actually touch is three members --
// selectionController, ass and audioController -- so this declares those and stops.
// Anything that genuinely needs more should add it explicitly rather than the port
// growing a copy of the desktop object graph by default.
//
// Every member is a unique_ptr to an incomplete type, exactly as upstream, so this
// header stays cheap to include and does not drag in the controllers it names.
#pragma once

#include <memory>

class AssFile;
class SelectionController;
class AudioController;

namespace agi {

struct Context {
	std::unique_ptr<AssFile> ass;
	std::unique_ptr<SelectionController> selectionController;
	std::unique_ptr<AudioController> audioController;

	/// Upstream builds the whole graph here (audio, video, project, grids, dialogs).
	/// The OHOS port constructs the pieces as the application needs them, so this is
	/// declared and defined in context_ohos.cpp purely to keep the class complete for
	/// the unique_ptrs above; it deliberately creates nothing.
	Context();
	~Context();
};

} // namespace agi
