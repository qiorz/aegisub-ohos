// Aegisub on OHOS -- minimal wxWidgets compatibility layer.
//
// Aegisub's subtitle *core* (AS5/SSA/SRT parsers, the AssFile/AssDialogue/
// AssStyle model, override-tag handling, karaoke splitting, text I/O) is
// almost entirely platform neutral.  Only a handful of symbols from wxWidgets
// leak into those files:
//
//   * `wxString`             -- one parameter type (AssFile::Commit descriptor)
//   * `wxStringCharType`     -- the character type used by wxString literals
//   * `wxS()` / `wxT()`      -- compile-time literal wrappers
//   * `_()` / `wxTRANSLATE()`-- gettext-style translation macros
//   * `wxArrayString`        -- GUI-only helpers (`AssStyle::GetEncodings`)
//   * `wxLogError`/`wxLogWarning` -- diagnostics from the format layer
//
// This header supplies exactly that subset on top of the C++ standard library.
// It is *not* a wxWidgets port and makes no attempt to be one; it exists so
// that the parser/format sources can be reused unchanged on OHOS while the
// user interface is written natively in ArkTS + ArkUI.
//
// Anything with real widget semantics (windows, events, sizers, DCs, GLCanvas,
// STC, ...) is deliberately absent: those files are not part of the OHOS core
// and will be re-implemented against ArkUI instead of being shimmed.

#ifndef AGI_OHOS_WX_COMPAT_H
#define AGI_OHOS_WX_COMPAT_H

#include <cstddef>
#include <cstdlib>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
// Character type and literal helpers
// ---------------------------------------------------------------------------
// wxWidgets uses UTF-32 (`wxChar`) internally, but the character type of
// wxString literals depends on the build: `char` in UTF-8 builds, `wchar_t` in
// others.  libaegisub's format() specialisations are written against
// `wxStringCharType`, so the port picks `char` and keeps everything UTF-8.
using wxStringCharType = char;
using wxChar = wchar_t;
using wxUint32 = unsigned int;
using wxInt32 = int;
using wxCoord = int;

// Aegisub uses these for literals only; on OHOS they are plain UTF-8.
#ifndef wxS
#define wxS(x) x
#endif
#ifndef wxT
#define wxT(x) x
#endif
#ifndef _T
#define _T(x) x
#endif

// ---------------------------------------------------------------------------
// wxString
// ---------------------------------------------------------------------------
// The OHOS core only needs wxString to behave as an opaque UTF-8 string that
// can be built from a literal and compared/concatenated.  `utf8_str()` and
// `wx_str()` return a C string; `ToStdString()` is a convenience used by the
// port's own glue code.
class wxString {
	std::string buf;

public:
	wxString() = default;
	wxString(const char *s) : buf(s ? s : "") { }
	wxString(const std::string &s) : buf(s) { }
	wxString(std::string &&s) : buf(std::move(s)) { }
	wxString(char c) : buf(1, c) { }
	wxString(size_t n, char c) : buf(n, c) { }

	wxString &operator+=(const wxString &o) { buf += o.buf; return *this; }
	wxString &operator+=(const char *o) { buf += o ? o : ""; return *this; }
	wxString &operator+=(const std::string &o) { buf += o; return *this; }

	friend wxString operator+(wxString a, const wxString &b) { return wxString(std::move(a.buf) + b.buf); }
	friend wxString operator+(wxString a, const char *b) { return wxString(std::move(a.buf) + (b ? b : "")); }
	friend wxString operator+(const char *a, const wxString &b) { return wxString(std::string(a ? a : "") + b.buf); }

	bool operator==(const wxString &o) const { return buf == o.buf; }
	bool operator!=(const wxString &o) const { return buf != o.buf; }
	bool operator<(const wxString &o) const { return buf < o.buf; }
	bool operator==(const char *o) const { return buf == (o ? o : ""); }
	bool operator!=(const char *o) const { return buf != (o ? o : ""); }

	bool empty() const { return buf.empty(); }
	size_t size() const { return buf.size(); }
	size_t length() const { return buf.size(); }
	void clear() { buf.clear(); }

	const char *utf8_str() const { return buf.c_str(); }
	const char *wx_str() const { return buf.c_str(); }
	const char *c_str() const { return buf.c_str(); }
	const char *mb_str() const { return buf.c_str(); }
	const char *operator*() const { return buf.c_str(); }

	std::string const &ToStdString() const { return buf; }
	std::string ToStdStringUtf8() const { return buf; }

	wxString BeforeLast(char c) const {
		auto pos = buf.rfind(c);
		return pos == std::string::npos ? *this : wxString(buf.substr(0, pos));
	}
	wxString AfterLast(char c) const {
		auto pos = buf.rfind(c);
		return pos == std::string::npos ? wxString() : wxString(buf.substr(pos + 1));
	}
	bool StartsWith(const wxString &p) const { return buf.compare(0, p.buf.size(), p.buf) == 0; }
	bool EndsWith(const wxString &s) const {
		return buf.size() >= s.buf.size() && buf.compare(buf.size() - s.buf.size(), s.buf.size(), s.buf) == 0;
	}

	friend std::ostream &operator<<(std::ostream &os, const wxString &s) { return os << s.buf; }

	// Only used for diagnostics on the port side.
	const std::string &raw() const { return buf; }
};

/// UTF-8 conversion object placeholder.  wxWidgets code passes `wxConvUTF8`
/// to conversion helpers; the OHOS port works in UTF-8 throughout, so this is
/// an inert tag type.
struct wxMBConvUTF8 {
	const char *name() const { return "UTF-8"; }
};
struct wxMBConv {
	const char *name() const { return "identity"; }
};
inline wxMBConvUTF8 wxConvUTF8;

/// wxString buffer helper (`wxCharBuffer`) -- only ever used transiently.
using wxCharBuffer = const char *;

// ---------------------------------------------------------------------------
// wxArrayString -- only needed by GUI-only helpers kept for API compatibility
// ---------------------------------------------------------------------------
class wxArrayString {
	std::vector<wxString> items;
public:
	void Add(const wxString &s) { items.push_back(s); }
	void Add(const char *s) { items.emplace_back(s); }
	void Clear() { items.clear(); }
	void Empty() { items.clear(); }
	size_t GetCount() const { return items.size(); }
	size_t size() const { return items.size(); }
	bool IsEmpty() const { return items.empty(); }
	wxString &operator[](size_t i) { return items[i]; }
	const wxString &operator[](size_t i) const { return items[i]; }
	auto begin() { return items.begin(); }
	auto end() { return items.end(); }
	auto begin() const { return items.begin(); }
	auto end() const { return items.end(); }
};

using wxArrayInt = std::vector<int>;

// ---------------------------------------------------------------------------
// Translation macros
// ---------------------------------------------------------------------------
// The OHOS port does not ship gettext catalogues yet (see docs/PORTING.md,
// phase 4).  Until it does, translations are the identity function so that
// no message can be silently dropped.
#ifndef _
#define _(s) (s)
#endif
#ifndef wxTRANSLATE
#define wxTRANSLATE(s) (s)
#endif
#ifndef wxGetTranslation
#define wxGetTranslation(s) (s)
#endif
#ifndef wxPLURAL
#define wxPLURAL(s, p, n) ((n) == 1 ? (s) : (p))
#endif
#ifndef wxGETTEXT_IN_CONTEXT
#define wxGETTEXT_IN_CONTEXT(c, s) (s)
#endif

static inline int wxAtoi(const wxString &s) { return std::atoi(s.c_str()); }
static inline int wxAtoi(const char *s) { return s ? std::atoi(s) : 0; }

// ---------------------------------------------------------------------------
// Diagnostics
// ---------------------------------------------------------------------------
// Route wxWidgets' logging onto hilog via the port's logging shim so that
// messages from the format layer show up in DevEco's log window exactly like
// messages from the OHOS-specific code do.
void agi_ohos_log_warning(const char *msg);
void agi_ohos_log_error(const char *msg);

static inline void wxLogWarning(const char *msg) { agi_ohos_log_warning(msg); }
static inline void wxLogError(const char *msg) { agi_ohos_log_error(msg); }
static inline void wxLogWarning(const wxString &msg) { agi_ohos_log_warning(msg.c_str()); }
static inline void wxLogError(const wxString &msg) { agi_ohos_log_error(msg.c_str()); }

#endif // AGI_OHOS_WX_COMPAT_H
