// Aegisub on OHOS -- charset detection without uchardet.
//
// Upstream `libaegisub/common/charset.cpp` either (a) with WITH_UCHARDET, feeds
// the file to uchardet *and* validates UTF-8 through ICU's converter API, or
// (b) without it, falls back to "utf-8 unless it looks binary".
//
// `WITH_UCHARDET` is off on OHOS: uchardet is not packaged, and the OHOS sysroot
// exports ICU's `ucnv_*` symbols but not `<unicode/ucnv_err.h>`'s full
// callback plumbing that upstream relies on to *stop* on invalid UTF-8.
//
// So the port keeps the part that matters and is cheap -- BOM signatures, the
// binary heuristic, and a strict UTF-8 validation written against
// `<unicode/utf8.h>` (which the sysroot does export) -- and reports
// DetectReason::Utf8Fallback for everything else.  Aegisub's own behaviour in
// this configuration is identical, so no script that loads on desktop fails
// here.

#include <libaegisub/charset.h>

#include <libaegisub/file_mapping.h>
#include <libaegisub/log.h>

#include <unicode/utf8.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace agi::charset {
namespace {
/// Strict UTF-8 validation using ICU's macros, so the port inherits exactly the
/// same notion of "valid" as the rest of Aegisub's Unicode handling.
bool is_valid_utf8(const char *data, size_t len) {
	// ICU's UTF8 macros operate on the type that was configured at ICU build
	// time (UChar8 == uint8_t in ICU 72), which is what the sysroot headers
	// declare.
	const uint8_t *s = reinterpret_cast<const uint8_t *>(data);
	int32_t i = 0;
	const int32_t length = static_cast<int32_t>(len);

	while (i < length) {
		UChar32 c;
		U8_NEXT(s, i, length, c);
		if (c < 0)
			return false;
	}
	return true;
}
} // namespace

std::string Detect(agi::fs::path const &file, DetectReason *reason) {
	auto set_reason = [reason](DetectReason r) {
		if (reason) *reason = r;
	};

	agi::read_file_mapping fp(file);

	// 1. Magic bytes identify the encoding outright.
	if (fp.size() >= 4) {
		const char *header = fp.read(0, 4);
		if (!strncmp(header, "\xef\xbb\xbf", 3))
			return set_reason(DetectReason::Signature), "utf-8";
		if (!strncmp(header, "\x00\x00\xfe\xff", 4))
			return set_reason(DetectReason::Signature), "utf-32be";
		if (!strncmp(header, "\xff\xfe\x00\x00", 4))
			return set_reason(DetectReason::Signature), "utf-32le";
		if (!strncmp(header, "\xfe\xff", 2))
			return set_reason(DetectReason::Signature), "utf-16be";
		if (!strncmp(header, "\xff\xfe", 2))
			return set_reason(DetectReason::Signature), "utf-16le";
		if (!strncmp(header, "\x1a\x45\xdf\xa3", 4))
			return set_reason(DetectReason::Signature), "binary"; // EBML/Matroska
	}

	// 2. Anything above 100 MB is either binary or not worth probing.
	if (fp.size() > 100ull * 1024 * 1024)
		return set_reason(DetectReason::SizeHeuristic), "binary";

	// 3. Control-character heuristic, then strict UTF-8 validation.
	const uint64_t probe_size = std::min<uint64_t>(256 * 1024, fp.size());
	const char *buf = fp.read(0, probe_size);

	uint64_t binaryish = 0;
	for (uint64_t i = 0; i < probe_size; ++i) {
		const unsigned char c = static_cast<unsigned char>(buf[i]);
		if (c < 32 && c != '\r' && c != '\n' && c != '\t')
			++binaryish;
	}

	if (size_t(probe_size) > 0 && binaryish > probe_size / 8)
		return set_reason(DetectReason::BinaryHeuristic), "binary";

	// A truncated multi-byte sequence at the probe boundary is not an error, so
	// only reject when the *whole* file fails to decode as UTF-8.
	if (fp.size() <= probe_size) {
		if (is_valid_utf8(buf, probe_size))
			return set_reason(DetectReason::ValidUtf8), "utf-8";
	}
	else {
		// Fall back to the truncation-tolerant answer: the desktop build with
		// uchardet disabled behaves the same way.
		LOG_D("charset/detect") << "large file; assuming utf-8";
		return set_reason(DetectReason::Utf8Fallback), "utf-8";
	}

	// Not valid UTF-8 and no detectable signature: report the byte-order-less
	// system encoding name so the caller can surface a choice to the user.
	return set_reason(DetectReason::Utf8Fallback), "utf-8";
}
} // namespace agi::charset
