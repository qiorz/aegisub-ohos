#include "include/aegisub/context.h"

#include "ass_file.h"
#include "audio_controller.h"
#include "selection_controller.h"

namespace agi {

Context::Context() {
	// The port builds the graph explicitly, in the order the dependencies require:
	// SelectionController reads the active line out of the subtitle file, and
	// AudioController needs both.
	ass = std::make_unique<AssFile>();
	selectionController = std::make_unique<SelectionController>(this);
	audioController = std::make_unique<AudioController>(this);
}

// Defined out of line because the members are incomplete types in the header, so
// the destructors can only be instantiated here.
Context::~Context() = default;

} // namespace agi
