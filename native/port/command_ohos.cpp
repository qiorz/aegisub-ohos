// Aegisub on OHOS -- minimal command registry implementation.
//
// A flat map rather than upstream's typed Command objects: nothing in the ported code
// inspects a command's type, label, icon or enabled state, so carrying those fields
// would be dead weight that still had to be kept in sync with the desktop's.
//
// Thread safety: commands are registered during start-up and invoked from the UI
// thread, matching how the rest of the application is structured.  No locking, and the
// header documents that expectation by having no way to register from a worker.

#include "command/command.h"

#include <map>
#include <string>
#include <utility>

namespace cmd {
namespace {

std::map<std::string, bool (*)(agi::Context *)> &registry() {
	// Function-local static: the registry may be touched during static
	// initialisation, so it must not depend on another translation unit's globals
	// having been constructed first.
	static std::map<std::string, bool (*)(agi::Context *)> commands;
	return commands;
}

} // namespace

void Register(std::string name, bool (*fn)(agi::Context *)) {
	registry()[std::move(name)] = fn;
}

bool IsRegistered(std::string_view name) {
	return registry().count(std::string(name)) != 0;
}

bool call(std::string_view name, agi::Context *c) {
	auto const &commands = registry();
	auto it = commands.find(std::string(name));
	if (it == commands.end())
		return false;
	return it->second(c);
}

} // namespace cmd
