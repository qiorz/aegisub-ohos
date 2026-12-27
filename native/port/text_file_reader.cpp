// Aegisub on OHOS -- in-memory text file reader.
//
// Upstream `src/text_file_reader.{h,cpp}` reads the whole file through
// `agi::read_file_mapping`.  OHOS *does* have mmap, so the upstream reader
// could work, but the OHOS subtitle core also needs to parse scripts that
// arrive from ArkTS as strings (pasted text, share-sheet intents, .ass sent by
// another app) without ever touching the filesystem.
//
// This file therefore provides a source-compatible drop-in whose backing store
// is either a file or an in-memory buffer, and whose decoding goes through the
// same libaegisub charset layer.  All callers in native/core/ keep using the
// upstream API unchanged.

#include "text_file_reader.h"

#include <libaegisub/charset_conv.h>
#include <libaegisub/exception.h>
#include <libaegisub/fs.h>

#include <fstream>
#include <sstream>
#include <utility>

namespace {
/// Decode `raw` from `encoding` (empty = auto-detect) into UTF-8.
std::string decode(std::string_view raw, const char *encoding) {
	using namespace agi::charset;

	// Byte order marks are the only autodetection the OHOS core performs: full
	// statistical detection would need uchardet, which is not available (see
	// docs/PORTING.md, "excluded dependencies").
	std::string_view enc = encoding ? std::string_view(encoding) : std::string_view();
	std::string_view body = raw;
	bool strip_bom = false;

	if (enc.empty()) {
		if (raw.size() >= 3 && raw.compare(0, 3, "\xEF\xBB\xBF") == 0) {
			enc = "utf-8";
			body.remove_prefix(3);
		}
		else if (raw.size() >= 4 && raw.compare(0, 4, "\x00\x00\xFE\xFF") == 0) {
			enc = "utf-32be";
			body.remove_prefix(4);
		}
		else if (raw.size() >= 4 && raw.compare(0, 4, "\xFF\xFE\x00\x00") == 0) {
			enc = "utf-32le";
			body.remove_prefix(4);
		}
		else if (raw.size() >= 2 && raw.compare(0, 2, "\xFE\xFF") == 0) {
			enc = "utf-16be";
			body.remove_prefix(2);
		}
		else if (raw.size() >= 2 && raw.compare(0, 2, "\xFF\xFE") == 0) {
			enc = "utf-16le";
			body.remove_prefix(2);
		}
		else {
			// Assume UTF-8; ASS/SSA/SRT scripts in the wild overwhelmingly are,
			// and libaegisub's own fallback does the same.
			enc = "utf-8";
		}
	} else if (raw.size() >= 3 && raw.compare(0, 3, "\xEF\xBB\xBF") == 0 && enc == "utf-8") {
		strip_bom = true;
		body.remove_prefix(3);
	}

	(void)strip_bom;

	if (enc == "utf-8" || enc == "UTF-8")
		return std::string(body);

	IconvWrapper conv(std::string(enc).c_str(), "utf-8", true);
	return conv.Convert(body);
}

std::string read_whole_file(agi::fs::path const &filename) {
	std::ifstream in(filename.string(), std::ios::binary);
	if (!in)
		throw agi::fs::FileNotFound(filename.string());

	std::ostringstream buf;
	buf << in.rdbuf();
	return buf.str();
}
} // namespace

TextFileReader::TextFileReader(agi::fs::path const &filename, const char *encoding, bool trim)
: trim(trim)
, eof(false)
{
	decode_into(read_whole_file(filename), encoding);
}

TextFileReader::TextFileReader(std::string_view contents, const char *encoding, bool trim)
: trim(trim)
, eof(false)
{
	decode_into(std::string(contents), encoding);
}

void TextFileReader::decode_into(std::string raw, const char *encoding) {
	owned = decode(raw, encoding);

	// A BOM surviving the decode step (UTF-8 files are passed through
	// verbatim) must not reach the parser: Aegisub strips it per line.
	if (owned.size() >= 3 && owned.compare(0, 3, "\xEF\xBB\xBF") == 0)
		owned.erase(0, 3);

	stream = std::make_unique<std::istringstream>(owned);
}

TextFileReader::~TextFileReader() = default;

std::string TextFileReader::ReadLineFromFile() {
	std::string str;
	if (!std::getline(*stream, str)) {
		eof = true;
		return {};
	}

	if (trim)
		boost::trim(str);
	if (str.starts_with("\xEF\xBB\xBF"))
		str.erase(0, 3);
	return str;
}
