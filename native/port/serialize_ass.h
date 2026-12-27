// Aegisub on OHOS -- ASS/SSA serialization into memory.
//
// See native/port/serialize_ass_ohos.cpp for why the OHOS core serializes to a
// string rather than through AssSubtitleFormat::WriteFile().

#ifndef AGI_OHOS_SERIALIZE_ASS_H
#define AGI_OHOS_SERIALIZE_ASS_H

#include <string>
#include <string_view>

class AssFile;

namespace agi::ass {

/// Valid UTF-8 without embedded NULs, suitable for our C string boundary.
bool IsUtf8Text(std::string_view text);

struct SerializeOptions {
	/// Emit `[Aegisub Project Garbage]` (automation/export settings, file
	/// references).  Off by default: the OHOS core does not track these and
	/// Aegisub ignores the section on load.
	bool include_project_garbage = false;
	/// Emit `[Aegisub Extradata]`.  On by default so that nothing an OHOS user
	/// cannot see is silently dropped on save.
	bool include_extradata = true;
};

/// Serialize `file` to an ASS (v4.00+) script.
std::string Serialize(AssFile const &file, SerializeOptions options = {});

} // namespace agi::ass

#endif // AGI_OHOS_SERIALIZE_ASS_H
