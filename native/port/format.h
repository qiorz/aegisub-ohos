// Aegisub on OHOS -- replacement for src/format.h.
//
// Upstream `src/format.h` extends `agi::format` with wxString support and
// includes <wx/string.h> + <wx/translation.h>.  Only the extension is needed on
// OHOS, so this file reimplements it on top of the compat wxString.

#ifndef AGI_OHOS_FORMAT_H
#define AGI_OHOS_FORMAT_H

#include <libaegisub/format.h>

#include <wx/string.h>

namespace agi {

/// Write a wxString into a narrow stream as UTF-8.
template<>
struct writer<char, wxString> {
	static void write(std::basic_ostream<char> &out, size_t max_len, wxString const &value) {
		writer<char, const char *>::write(out, max_len, value.utf8_str());
	}
};

/// Write a wxString into a wide stream.
template<>
struct writer<wchar_t, wxString> {
	static void write(std::basic_ostream<wchar_t> &out, size_t max_len, wxString const &value) {
		writer<wchar_t, const char *>::write(out, max_len, value.utf8_str());
	}
};

template<typename... Args>
std::string format(wxString const &fmt, Args &&...args) {
	boost::interprocess::basic_vectorstream<std::basic_string<char>> out;
	format(out, static_cast<const char *>(fmt.utf8_str()), std::forward<Args>(args)...);
	return out.vector();
}

template<typename... Args>
wxString wxformat(wxString const &fmt, Args &&...args) {
	boost::interprocess::basic_vectorstream<std::basic_string<char>> out;
	format(out, static_cast<const char *>(fmt.utf8_str()), std::forward<Args>(args)...);
	return wxString(out.vector());
}

template<typename... Args>
wxString wxformat(const char *fmt, Args &&...args) {
	boost::interprocess::basic_vectorstream<std::basic_string<char>> out;
	format(out, fmt, std::forward<Args>(args)...);
	return wxString(out.vector());
}

} // namespace agi

/// Upstream spelling used throughout the format handlers.
#define fmt_wx(str, ...) agi::wxformat(str, __VA_ARGS__)

#endif // AGI_OHOS_FORMAT_H
