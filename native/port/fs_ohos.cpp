// Aegisub on OHOS -- replacement for libaegisub/common/fs.cpp.
//
// Upstream's fs.cpp is std::filesystem wrappers plus one OHOS-hostile function:
// GetFontPaths(), which enumerates fonts through fontconfig on Linux, GDI on
// Windows and CoreText on macOS.  None of those exist on OHOS, where fonts come
// from the system font manager.
//
// The wrappers are reproduced here verbatim in behaviour (error-code based calls
// mapped onto Aegisub's exception types, non-throwing predicates for the
// `Exists`-family), and GetFontPaths() is provided by the separate
// native/port/font_paths_ohos.cpp.  Keeping the wrappers means every
// `agi::fs::*` call site in the core behaves exactly as upstream.

#include <libaegisub/fs.h>

#include <libaegisub/access.h>
#include <libaegisub/exception.h>
#include <libaegisub/log.h>

#include <system_error>

namespace sfs = std::filesystem;

namespace agi::fs {
namespace {

/// Map a std::filesystem error code onto Aegisub's more specific exceptions,
/// exactly as upstream's check_error() does.
void check_error(std::error_code ec, const char *exp, path const &src_path, path const &dst_path) {
	if (ec == std::error_code{}) return;

	using enum std::errc;
	switch (ec.value()) {
		case int(no_such_file_or_directory): throw FileNotFound(src_path);
		case int(is_a_directory): throw NotAFile(src_path);
		case int(not_a_directory): throw NotADirectory(src_path);
		case int(no_space_on_device): throw DriveFull(dst_path);
		case int(permission_denied):
			if (!src_path.empty())
				acs::CheckFileRead(src_path);
			if (!dst_path.empty())
				acs::CheckFileWrite(dst_path);
			throw AccessDenied(src_path);
		default:
			LOG_D("filesystem") << "Unknown error when calling '" << exp << "': " << ec << ": " << ec.message();
			throw FileSystemUnknownError(ec.message());
	}
}

/// Throwing wrapper: `auto agi_name(path const&) -> decltype(sfs::name(p))`.
#define AGI_WRAP_SFS(sfs_name, agi_name)                                            \
	auto agi_name(path const &p) -> decltype(sfs::sfs_name(p)) {                     \
		std::error_code ec;                                                          \
		auto ret = sfs::sfs_name(p, ec);                                             \
		check_error(ec, #sfs_name, p, path());                                       \
		return ret;                                                                  \
	}

/// Non-throwing wrapper for the predicates upstream deliberately made total.
#define AGI_WRAP_SFS_IGNORE_ERROR(sfs_name, agi_name)                                \
	auto agi_name(path const &p) -> decltype(sfs::sfs_name(p)) {                     \
		std::error_code ec;                                                          \
		return sfs::sfs_name(p, ec);                                                 \
	}

/// Wrapper whose result is an agi::fs::path.
#define AGI_WRAP_SFS_AGI_PATH(sfs_name, agi_name)                                    \
	auto agi_name(path const &p) -> agi::fs::path {                                  \
		std::error_code ec;                                                          \
		auto ret = sfs::sfs_name(p, ec);                                             \
		check_error(ec, #sfs_name, p, path());                                       \
		return agi::fs::path(std::move(ret));                                        \
	}

AGI_WRAP_SFS(file_size, SizeImpl)
AGI_WRAP_SFS(space, Space)

} // anonymous namespace

AGI_WRAP_SFS_IGNORE_ERROR(exists, Exists)
AGI_WRAP_SFS_IGNORE_ERROR(is_regular_file, FileExists)
AGI_WRAP_SFS_IGNORE_ERROR(is_directory, DirectoryExists)
AGI_WRAP_SFS(last_write_time, ModifiedTime)
AGI_WRAP_SFS(create_directories, CreateDirectory)
AGI_WRAP_SFS(remove, Remove)
AGI_WRAP_SFS_AGI_PATH(canonical, Canonicalize)
AGI_WRAP_SFS_AGI_PATH(absolute, Absolute)

uintmax_t Size(path const &p) {
	if (DirectoryExists(p))
		throw NotAFile(p);
	return SizeImpl(p);
}

uintmax_t FreeSpace(path const &p) {
	return Space(p).available;
}

void Rename(const path &from, const path &to) {
	std::error_code ec;
	sfs::rename(from, to, ec);
	check_error(ec, "rename", from, to);
}

bool HasExtension(path const &p, std::string const &ext) {
	// Upstream uses boost::iends_with; std::filesystem's own comparison is
	// case sensitive, so a manual case-insensitive suffix test is used instead.
	std::string filename = p.filename().string();
	if (filename.size() < ext.size() + 1) return false;
	if (filename[filename.size() - ext.size() - 1] != '.') return false;

	const size_t offset = filename.size() - ext.size();
	for (size_t i = 0; i < ext.size(); ++i) {
		const unsigned char a = static_cast<unsigned char>(filename[offset + i]);
		const unsigned char b = static_cast<unsigned char>(ext[i]);
		if (std::tolower(a) != std::tolower(b))
			return false;
	}
	return true;
}

agi::fs::path CurrentPath() {
	return agi::fs::path(std::filesystem::current_path());
}

void CurrentPath(path const &p) {
	std::filesystem::current_path(p);
}

} // namespace agi::fs
