// Aegisub on OHOS -- in-memory counterpart of src/text_file_reader.h.
//
// Kept as a separate header (not a patch of the upstream one) so that the
// upstream file stays byte-identical and the port's deviations are greppable.
// native/port/ is placed *before* native/core/ on the include path, so
// `#include "text_file_reader.h"` resolves here.

#ifndef AGI_OHOS_TEXT_FILE_READER_H
#define AGI_OHOS_TEXT_FILE_READER_H

#include <libaegisub/fs.h>

#include <boost/algorithm/string/trim.hpp>

#include <istream>
#include <memory>
#include <string>
#include <string_view>

/// Reads a subtitle file (or an in-memory script) line by line, decoding it to
/// UTF-8 through libaegisub's charset layer.
class TextFileReader {
	std::string owned;
	std::unique_ptr<std::istream> stream;
	bool trim;
	bool eof = false;

	void decode_into(std::string raw, const char *encoding);

public:
	/// @brief Read from a file
	/// @param filename File to open
	/// @param encoding Encoding to use, or empty to autodetect
	/// @param trim     Whether to trim whitespace from lines read
	TextFileReader(agi::fs::path const &filename, const char *encoding, bool trim = true);

	/// @brief Read from a memory buffer (OHOS addition)
	/// @param contents Raw bytes of the script
	/// @param encoding Encoding to use, or empty to autodetect
	/// @param trim     Whether to trim whitespace from lines read
	TextFileReader(std::string_view contents, const char *encoding, bool trim = true);

	/// @brief Destructor
	~TextFileReader();

	/// @brief Read a line from the file
	/// @return The line, possibly trimmed
	std::string ReadLineFromFile();
	/// @brief Check if there are any more lines to read
	bool HasMoreLines() const { return !eof; }
};

#endif // AGI_OHOS_TEXT_FILE_READER_H
