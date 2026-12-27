// Aegisub on OHOS -- minimal command dispatcher.
//
// Why this exists
// ---------------
// Upstream's `src/command/command.h` is the desktop command system: a registry of
// every menu item and keyboard shortcut, each with an icon (wxBitmapBundle), a menu
// label, a tooltip and a type.  Its whole surface is wx-shaped, and none of it is
// needed to make timing work.
//
// What the ported timing code needs is much narrower: exactly one call, at
// audio_timing_dialogue.cpp's Next(), which asks the command system to create a new
// line when the user advances past the end of the file:
//
//     cmd::call("grid/line/next/create", context);
//
// Rather than port the registry, this provides `cmd::call` and reports whether the
// command was found.  A missing command is not an error -- it means the port has not
// implemented that action yet -- so the caller degrades to doing nothing, which is
// what the dialogue controller already handles.
//
// When line creation is properly implemented on the OHOS side it should be registered
// here, so the call site does not have to change.
#pragma once

#include <string>
#include <string_view>

namespace agi { struct Context; }

namespace cmd {

/// Run the command named `name` against `c`.
///
/// Returns false when no such command is registered, so a caller can tell "not
/// implemented in this port" from "ran and did nothing".
bool call(std::string_view name, agi::Context *c);

/// True when a command with this name is registered.
bool IsRegistered(std::string_view name);

/// Register `fn` under `name`.  Later registrations replace earlier ones.
void Register(std::string name, bool (*fn)(agi::Context *));

} // namespace cmd
