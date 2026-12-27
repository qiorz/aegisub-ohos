// Aegisub on OHOS -- the configuration subsystem the parsers depend on.
//
// The portable core reaches the preference system in only a handful of places
// (OPT_GET), but those places are on the import/export paths, so the subsystem has
// to exist rather than be stubbed:
//
//   * `App/Save Charset`                       -- text_file_writer.cpp
//   * `Subtitle/Default Resolution/*`          -- ass_file.cpp
//   * `Subtitle Format/*/Default Style Catalog`-- the SRT/MicroDVD/TXT readers
//   * `Tool/Import/Text/*`                     -- the TXT reader
//   * `Timing/Default Duration`                -- the MicroDVD reader
//   * `App/Save UI State`                      -- the ASS writer
//
// The audio timing controllers add a second group.  They read their colours and
// timings through OPT_GET at *construction* time (`Pen` binds an option in its
// constructor, and the controllers bind several more), so a missing key is not a
// cosmetic default -- it throws "Option value not found" and the controller cannot be
// created at all.  That is how the group below was found: the first device run of the
// timing checks reported
//
//     Option value not found: Colour/Audio Display/Line boundary Start
//
// Design
// ------
// Upstream builds the default configuration string at compile time from
// src/libresrc/default_config.json (Meson embeds it) and reads a user config from
// the platform config directory.  OHOS has neither an embedded resource step nor
// the desktop config directory layout, so:
//
//   * DEFAULT_CONFIG below carries exactly the keys the portable core and the timing
//     controllers consult.  Every value is Aegisub's own shipped default, so behaviour
//     matches a default-configured desktop build.  Adding a key later is a one-line
//     change and does not affect any other code.
//   * the user configuration lives in the application sandbox (see
//     options_ohos_init below) and is loaded on top of the defaults.  A missing
//     file is normal and not an error.
//
// Anything beyond that -- a settings UI writing these values -- is phase 5 in
// docs/PORTING.md; the point of this file is that the core's own defaults are
// correct without a UI.

#include "options.h"

// NOTE: src/options.h already includes <libaegisub/mru.h> and
// <libaegisub/option.h>, and upstream's mru.h has no include guard, so including
// it again here would define MRUError/MRUManager twice.
#include <libaegisub/fs.h>
#include <libaegisub/path.h>

#include <string>
#include <string_view>

namespace config {

/// Aegisub's shipped default configuration, restricted to the keys the OHOS core
/// reads.  Values are taken from src/libresrc/default_config.json in Aegisub
/// 3.5.0; the nested layout matches the option names Aegisub uses (slashes are
/// JSON nesting).
///
/// `Ignore Whitespace` / `Ignore Punctuation` are absent because the port's
/// character counter passes agi::IGNORE_BLOCKS explicitly rather than reading the
/// preferences (see agi_core_c_api.cpp).
constexpr std::string_view DEFAULT_CONFIG = R"json({
	"App" : {
		"Save Charset" : "UTF-8",
		"Save UI State" : true
	},
	"Audio" : {
		"Auto" : {
			"Commit" : false
		},
		"Display" : {
			"Draw" : {
				"Inactive Comments" : false,
				"Seconds" : true
			}
		},
		"Drag Timing" : true,
		"Inactive Lines Display Mode" : 3,
		"Lead" : {
			"IN" : 100,
			"OUT" : 350
		},
		"Line Boundaries Thickness" : 2,
		"Snap" : {
			"Distance" : 8,
			"Enable" : true
		},
		"Start Drag Sensitivity" : 8
	},
	"Colour" : {
		"Audio Display" : {
			"Keyframe" : "rgb(255,0,255)",
			"Line Boundary Inactive Line" : "rgb(190,190,190)",
			"Line boundary End" : "rgb(0, 0, 216)",
			"Line boundary Start" : "rgb(216, 0, 0)",
			"Play Cursor" : "rgb(255,255,255)",
			"Current Frame Range" : "rgba(255,255,255,160)",
			"Previous Frame Range" : "rgba(255,255,255,200)",
			"Seconds Line" : "rgb(0,100,255)",
			"Syllable Boundaries" : "rgb(255,255,0)"
		}
	},
	"Subtitle" : {
		"Default Resolution" : {
			"Auto" : true,
			"Width" : 640,
			"Height" : 480
		}
	},
	"Subtitle Format" : {
		"SRT" : { "Default Style Catalog" : "" },
		"MicroDVD" : { "Default Style Catalog" : "" },
		"TXT" : { "Default Style Catalog" : "" },
		"TTXT" : { "Default Style Catalog" : "" }
	},
	"Timing" : {
		"Default Duration" : 2000
	},
	"Tool" : {
		"Import" : {
			"Text" : {
				"Actor Separator" : ":",
				"Comment Starter" : "#",
				"Include Blank" : false
			}
		}
	}
})json";

// Definitions of the globals declared in src/options.h.
agi::Options *opt = nullptr;
agi::MRUManager *mru = nullptr;
agi::Path *path = nullptr;
Automation4::AutoloadScriptManager *global_scripts = nullptr;

namespace {
/// The sandbox root for everything the application reads and writes.
///
/// This is the path component of the JS context's `filesDir` for a stage-model
/// ability; the ArkTS side passes the real value through
/// `scripts/build-native.ps1`'s AGI_DATA_DIR / the CMake cache when a different
/// location is needed.  libaegisub's `?user` / `?local` tokens are resolved
/// against it.
std::string sandbox_root() {
	return std::string(P_DATA);
}
} // namespace

void options_ohos_init() {
	if (opt)
		return;

	// Path tokens first: the options file location is derived from them.
	path = new agi::Path();
	path->SetToken("?user", sandbox_root());
	path->SetToken("?local", sandbox_root());

	// The configuration lives in a subdirectory that is created up front, because
	// agi::Options writes it back on destruction (Flush()) and a missing parent
	// directory makes that write throw -- which, during static destruction, means
	// std::terminate instead of a recoverable error.
	agi::fs::path config_dir = sandbox_root();
	try {
		if (!agi::fs::DirectoryExists(config_dir))
			agi::fs::CreateDirectory(config_dir);
	}
	catch (...) {
		// Read-only or unavailable sandbox: fall back to "no persisted config",
		// which is exactly what the defaults provide.
	}

	const agi::fs::path user_config = config_dir / "config.json";

	// FLUSH_SKIP matters: upstream's ~Options() calls Flush(), which does
	// `io::Save(config_file)` with no exception handling.  During static
	// destruction an escaping fs::FileNotFound calls std::terminate -- measured on
	// the emulator, where the P_DATA sandbox path does not exist at all.
	//
	// The OHOS core reads preferences but has no settings UI yet, so nothing needs
	// writing back; phase 5 will persist explicitly (Options::Flush() is public)
	// once ArkTS owns the configuration.  Until then the run-time configuration is
	// read-only, which is both correct and crash-free.
	opt = new agi::Options(user_config, DEFAULT_CONFIG, agi::Options::FLUSH_SKIP);

	// Re-read the user file explicitly so that a malformed file cannot make
	// construction fail: user configs are best-effort, exactly as upstream treats
	// them (its ConfigUser() path logs rather than throws).
	try {
		opt->ConfigUser();
	}
	catch (...) {
		// Ignore: a broken or partial config must not stop subtitle parsing.
	}
}

void options_ohos_shutdown() {
	// Deleting agi::Options runs its destructor, which writes the configuration
	// back to disk.  That is a *persistence* concern: if the sandbox is not
	// writable it must not take the process down, least of all from a static
	// destructor where an escaping exception calls std::terminate.
	try {
		delete opt;
	}
	catch (...) {
	}
	opt = nullptr;

	try {
		delete mru;
	}
	catch (...) {
	}
	mru = nullptr;

	try {
		delete path;
	}
	catch (...) {
	}
	path = nullptr;
}

} // namespace config

// ---------------------------------------------------------------------------
// Load-time initialisation
// ---------------------------------------------------------------------------
// The core reaches the preference system from parsers, which can be entered from
// any native entry point, so the configuration is built when the library is
// loaded rather than lazily: a first call to OPT_GET() then cannot observe a null
// `config::opt`, and no port-side change to src/options.h is needed.
//
// Within one translation unit, static objects are initialised in definition
// order, and this is the only initialiser in this file that touches `config::opt`,
// so ordering here is deterministic.  Every other translation unit only *reads*
// `config::opt` from function bodies, i.e. after all dynamic initialisers have
// run.
namespace {
struct OptionsBootstrap {
	OptionsBootstrap() { config::options_ohos_init(); }
	~OptionsBootstrap() { config::options_ohos_shutdown(); }
};

const OptionsBootstrap g_options_bootstrap;
} // namespace
