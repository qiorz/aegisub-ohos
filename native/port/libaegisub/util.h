// Aegisub on OHOS -- replacement for <libaegisub/util.h>.
//
// Upstream's header ends with two Boost.Range dependencies:
//
//   * `range(Integer end)` returns `boost::irange<Integer>(0, end)`;
//   * Boost.Range's own headers are pulled in transitively.
//
// Boost.Range is part of the header-only Boost subset the port vendors, so in
// principle the upstream header could be used unchanged.  It is replaced here
// because util.h is included by *everything* (including the Boost-free probe and
// the port's own util_ohos.cpp / time_ohos.cpp), and dragging Boost.Range into
// those translation units would make the port's dependency-free core files
// dependent on Boost for no benefit.
//
// `range()` therefore returns a small local view instead of a Boost range.  The
// only semantic difference callers can observe is the concrete type, and the
// range-for / begin / end usage that Aegisub performs is identical.

#ifndef AGI_OHOS_LIB_UTIL_H
#define AGI_OHOS_LIB_UTIL_H

#include <algorithm>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct tm;

namespace agi::util {

/// Clamp `b` to the range [`a`,`c`]
template<typename T>
static inline T mid(T a, T b, T c) {
	return std::max(a, std::min(b, c));
}

bool try_parse(std::string_view str, double *out);
bool try_parse(std::string_view str, int *out);

/// strftime, but on std::string rather than a fixed buffer
std::string strftime(const char *fmt, const tm *tmptr = nullptr);

/// Case-insensitive find with proper case folding.
/// make_pair(-1,-1) when `needle` is absent.
std::pair<size_t, size_t> ifind(std::string const &haystack, std::string const &needle);

/// Case conversion helpers used by the ported util implementation.
std::string to_lower(std::string_view str);
std::string to_upper(std::string_view str);

class tagless_find_helper {
	std::vector<std::pair<size_t, size_t>> blocks;
	size_t start = 0;

public:
	/// Strip ASS override tags at or after `start` in `str`, and initialize
	/// state for mapping ranges back to the input string
	std::string strip_tags(std::string const &str, size_t start);

	/// Convert a range in the string returned by `strip_tags()` to a range in
	/// the string last passed to `strip_tags()`
	void map_range(size_t &start, size_t &end);
};

/// Set the name of the calling thread (shown by debuggers).
void SetThreadName(const char *name);

/// Sleep for `ms` milliseconds.
void sleep_for(int ms);

template<typename Range, typename Predicate>
bool any_of(Range &&r, Predicate &&p) {
	return std::any_of(std::begin(r), std::end(r), std::forward<Predicate>(p));
}

std::string ErrorString(int error);
void InitLocale();

/// A minimal, non-owning view over the half-open integer range [0, `end`).
///
/// Replaces upstream's `boost::irange<Integer>(0, end)`.  Supports the
/// range-for, `begin()`, `end()` and `size()` usage Aegisub performs.
template<typename Integer>
class integer_range {
	Integer last;

public:
	class iterator {
		Integer value;

	public:
		using iterator_category = std::forward_iterator_tag;
		using value_type = Integer;
		using difference_type = std::ptrdiff_t;
		using pointer = void;
		using reference = Integer;

		explicit iterator(Integer v) : value(v) { }

		Integer operator*() const { return value; }
		iterator &operator++() { ++value; return *this; }
		iterator operator++(int) { iterator copy(*this); ++value; return copy; }
		bool operator==(iterator const &o) const { return value == o.value; }
		bool operator!=(iterator const &o) const { return value != o.value; }
	};

	explicit integer_range(Integer end) : last(end) { }

	iterator begin() const { return iterator(0); }
	iterator end() const { return iterator(last); }
	size_t size() const { return last > 0 ? static_cast<size_t>(last) : 0; }
	bool empty() const { return last <= 0; }
};

template<typename Integer>
integer_range<Integer> range(Integer end) {
	return integer_range<Integer>(end);
}

} // namespace agi::util

#endif // AGI_OHOS_LIB_UTIL_H
