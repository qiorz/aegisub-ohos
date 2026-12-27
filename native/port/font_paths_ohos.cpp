// Aegisub on OHOS -- font enumeration, which has no desktop equivalent.
//
// Upstream's `agi::fs::GetFontPaths()` lives in libaegisub/common/fs.cpp and is
// implemented per platform:
//
//   * Linux  -- fontconfig (FcInit / FcFontList over the configured font dirs)
//   * Windows-- the GDI font table plus the system font directory
//   * macOS  -- CoreText, walking the standard font locations
//
// OHOS has none of those libraries.  Fonts live in the system font manager
// (`@ohos.graphics.text` on the ArkTS side, `/system/fonts` at the OS level) and
// the application is not expected to enumerate them; Aegisub only uses this list
// to offer font choices and to collect fonts for attachment.
//
// The OHOS core therefore reports the well-known system font directory when it
// exists, and nothing otherwise.  Choosing fonts and rendering styled text is
// phase 2/3 work that goes through the system text stack instead of through a
// directory listing, so an empty or minimal list here is not a functional gap for
// the current phase -- and it means a missing directory never throws.

#include <libaegisub/fs.h>

#include <libaegisub/path.h>

#include <string>
#include <vector>

namespace agi::fs {
std::vector<path> GetFontPaths() {
	std::vector<path> paths;

	// The OpenHarmony font directory.  Present on devices and on the emulator;
	// the existence check keeps this from being an error anywhere else.
	for (const char *candidate : { "/system/fonts", "/system/etc/fonts" }) {
		const path p(candidate);
		if (DirectoryExists(p))
			paths.push_back(p);
	}

	// An application-provided font directory would be registered here in a later
	// phase, mirroring upstream's `?local/fonts` convention.
	return paths;
}
} // namespace agi::fs
