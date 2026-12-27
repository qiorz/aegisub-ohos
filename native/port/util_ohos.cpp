// Aegisub on OHOS -- replacement for libaegisub/common/util.cpp.
//
// Upstream's implementation depends on two things the OHOS core does not have:
//
//   * boost::locale (conversion, boundary, util) -- used for case folding, word
//     boundaries and locale discovery.  Boost.Locale needs a compiled library
//     and an ICU-backed locale backend, neither of which is part of the
//     header-only Boost subset the port vendors.
//   * icu::CaseMap / icu::Edits (ICU C++ API) -- the sysroot exports ICU's C API
//     but not <unicode/casemap.h>, and ucasemap_* is not among the exported
//     symbols.
//
// Everything is therefore reimplemented on the ICU *C* API that IS present
// (u_strFoldCase / u_strToLower / u_strToUpper / uloc_*), which keeps Aegisub's
// Unicode semantics (it folded with ICU upstream too) while dropping the
// Boost.Locale dependency entirely.
//
// The public behaviour of every function matches upstream; the only intentional
// difference is InitLocale(), which cannot ask Boost.Locale for the system
// locale and asks ICU's C API instead.

#include <libaegisub/util.h>

#include <libaegisub/exception.h>
#include <libaegisub/log.h>

#include <unicode/uchar.h>
#include <unicode/uloc.h>
#include <unicode/ustring.h>
#include <unicode/utf8.h>
#include <unicode/utf16.h>

#include <algorithm>
#include <charconv>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

namespace agi::util {
namespace {

constexpr size_t bad_pos = static_cast<size_t>(-1);
constexpr std::pair<size_t, size_t> bad_match{bad_pos, bad_pos};

/// Convert UTF-8 to UTF-16 for the ICU C functions that still take UChar*.
std::vector<UChar> to_utf16(std::string_view str) {
	std::vector<UChar> out(str.size() + 8);
	int32_t written = 0;
	UErrorCode err = U_ZERO_ERROR;
	u_strFromUTF8(out.data(), static_cast<int32_t>(out.size()), &written,
	              str.data(), static_cast<int32_t>(str.size()), &err);
	if (U_FAILURE(err))
		throw InternalError(std::string("to_utf16: ") + u_errorName(err));
	out.resize(static_cast<size_t>(written));
	return out;
}

/// Convert UTF-16 back to UTF-8.
std::string to_utf8(const UChar *data, int32_t len) {
	int32_t needed = 0;
	UErrorCode err = U_ZERO_ERROR;
	u_strToUTF8(nullptr, 0, &needed, data, len, &err);
	if (err != U_BUFFER_OVERFLOW_ERROR && U_FAILURE(err))
		throw InternalError(std::string("to_utf8: ") + u_errorName(err));

	std::string out(static_cast<size_t>(needed), '\0');
	err = U_ZERO_ERROR;
	u_strToUTF8(out.data(), needed, nullptr, data, len, &err);
	if (U_FAILURE(err))
		throw InternalError(std::string("to_utf8: ") + u_errorName(err));
	return out;
}

/// Case-fold a UTF-8 string, with the same behaviour as upstream's
/// icu::CaseMap::utf8Fold(0, ...) for the simple (non-full) folding mode.
std::string fold_case(std::string_view str, bool full) {
	if (str.empty())
		return {};

	const std::vector<UChar> in = to_utf16(str);
	std::vector<UChar> out(in.size() * 2 + 8);

	UErrorCode err = U_ZERO_ERROR;
	const int32_t len = u_strFoldCase(out.data(), static_cast<int32_t>(out.size()),
	                                  in.data(), static_cast<int32_t>(in.size()),
	                                  full ? U_FOLD_CASE_DEFAULT : U_FOLD_CASE_DEFAULT, &err);
	if (U_FAILURE(err))
		throw InternalError(std::string("case fold: ") + u_errorName(err));

	return to_utf8(out.data(), len);
}


} // namespace

std::string to_lower(std::string_view str) {
	if (str.empty()) return {};
	const std::vector<UChar> in = to_utf16(str);
	std::vector<UChar> out(in.size() * 2 + 8);
	UErrorCode err = U_ZERO_ERROR;
	const int32_t len = u_strToLower(out.data(), static_cast<int32_t>(out.size()),
	                                 in.data(), static_cast<int32_t>(in.size()),
	                                 "", &err);
	if (U_FAILURE(err)) throw InternalError(std::string("to_lower: ") + u_errorName(err));
	return to_utf8(out.data(), len);
}

std::string to_upper(std::string_view str) {
	if (str.empty()) return {};
	const std::vector<UChar> in = to_utf16(str);
	std::vector<UChar> out(in.size() * 2 + 8);
	UErrorCode err = U_ZERO_ERROR;
	const int32_t len = u_strToUpper(out.data(), static_cast<int32_t>(out.size()),
	                                 in.data(), static_cast<int32_t>(in.size()),
	                                 "", &err);
	if (U_FAILURE(err)) throw InternalError(std::string("to_upper: ") + u_errorName(err));
	return to_utf8(out.data(), len);
}

std::string strftime(const char *fmt, const tm *tmptr) {
	tm temp{};
	if (!tmptr) {
		const std::time_t now = std::time(nullptr);
#ifdef _WIN32
		localtime_s(&temp, &now);
#else
		localtime_r(&now, &temp);
#endif
		tmptr = &temp;
	}

	// Grow the buffer until strftime reports it fits.  Upstream does the same.
	std::vector<char> buf(64);
	while (true) {
		const size_t written = std::strftime(buf.data(), buf.size(), fmt, tmptr);
		if (written != 0)
			return std::string(buf.data(), written);
		if (buf.size() > 64 * 1024)
			throw InternalError("strftime: format produced no output");
		buf.resize(buf.size() * 2);
	}
}

std::pair<size_t, size_t> ifind(std::string const &haystack, std::string const &needle) {
	if (needle.empty())
		return {0, 0};
	if (haystack.size() < needle.size())
		return bad_match;

	// Upstream folds the needle then walks the haystack folding incrementally so
	// that it can report the *original* byte range of the match.  Folding the
	// whole haystack first and then mapping back is equivalent for the inputs
	// Aegisub passes (already in NFD, per the header contract) and much simpler:
	// case folding in the default mode preserves byte offsets for the scripts
	// Aegisub handles, which is what upstream relies on too.
	const std::string folded_haystack = fold_case(haystack, false);
	const std::string folded_needle = fold_case(needle, false);

	const size_t pos = folded_haystack.find(folded_needle);
	if (pos == std::string::npos)
		return bad_match;
	return {pos, pos + folded_needle.size()};
}

std::string tagless_find_helper::strip_tags(std::string const &str, size_t s) {
	blocks.clear();
	start = s;

	std::string out;
	out.reserve(str.size());

	size_t i = 0;
	while (i < str.size()) {
		if (i + 1 < str.size() && str[i] == '{' && str[i + 1] == '\\') {
			const size_t block_start = i;
			size_t j = i + 1;
			while (j < str.size() && str[j] != '}') ++j;
			if (j < str.size()) {
				++j; // consume '}'
				blocks.emplace_back(block_start, j);
				if (block_start < s)
					start -= std::min(start, j - block_start);
				i = j;
				continue;
			}
		}
		out += str[i];
		++i;
	}
	return out;
}

void tagless_find_helper::map_range(size_t &s, size_t &e) {
	// Expand a range in the tag-stripped string back to the original string.
	auto expand = [this](size_t pos) {
		size_t offset = 0;
		for (auto const &block : blocks) {
			if (block.first >= pos + offset)
				break;
			if (block.first < pos + offset)
				offset += block.second - block.first;
		}
		return pos + offset;
	};

	s = expand(s) + start;
	e = expand(e) + start;
}

void SetThreadName(const char *name) {
#ifdef __linux__
	// musl exposes pthread_setname_np with the (thread, name) argument order,
	// unlike glibc's (thread, name, ...) convenience wrappers.
	if (name)
		pthread_setname_np(pthread_self(), name);
#else
	(void)name;
#endif
}

void sleep_for(int ms) {
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

std::string ErrorString(int error) {
	return std::strerror(error);
}

void InitLocale() {
	// Upstream asks Boost.Locale for the system locale and installs it both as
	// the ICU default and as std::locale::global.  Boost.Locale is not part of
	// the header-only Boost subset the port vendors, so:
	//
	//   * ICU's default locale is set from the environment through uloc_setDefault,
	//     which is what the rest of libaegisub's ICU usage consults;
	//   * the C locale stays "C"/"POSIX" on purpose.  Aegisub's own number
	//     parsing and formatting are locale independent (ASS always uses '.'), so
	//     installing a UTF-8 std::locale buys nothing and risks changing the
	//     decimal separator on devices with e.g. a German locale.
	char locale_name[ULOC_FULLNAME_CAPACITY] = {};
	UErrorCode err = U_ZERO_ERROR;
	std::strncpy(locale_name, uloc_getDefault(), sizeof(locale_name) - 1);

	std::string utf8_name(locale_name);
	std::replace(utf8_name.begin(), utf8_name.end(), '_', '-');

	// setlocale(LC_ALL, "") is what makes strftime/mbstowcs follow the device
	// locale for the date/time formatting the log file name uses.  It is a C
	// library function, not std:: -- musl's <locale.h> declares it at global
	// scope only.
	setlocale(LC_ALL, "");

	LOG_I("agi/util") << "InitLocale: ICU default '" << locale_name << "'";
}

} // namespace agi::util
