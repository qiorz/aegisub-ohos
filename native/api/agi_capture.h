// Printing a checks report, for the checks that have to run inside the application.
//
// Moved here from agi_video_selftest.cpp when a second suite needed the same thing.  The two
// details below are both measured facts rather than preferences, and both were learned the hard
// way, so they belong in one place instead of being rediscovered per suite.

#pragma once

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>

namespace agi_capture {
/// Run `body`, capture everything it prints, and return it as a caller-owned string.
///
/// `body` returns the number of failures, and `verdict` is the label printed when there are
/// none.  Taking the count rather than a bool is deliberate: an earlier version was passed a
/// literal `false` for "did it pass", which made the verdict line say FAILED unconditionally.
/// Deriving it from the count removes the chance of the two disagreeing.
///
/// `stdout` is a macro for a const FILE*, so it cannot be assigned to and freopen is the only
/// way to point it elsewhere.  Redirecting to /dev/null does NOT work here -- the app sandbox
/// cannot open it ("Permission denied", measured) -- so a file in the caller's own directory is
/// used, which the app is guaranteed to be able to write.
///
/// **stderr is captured too**, to the same file.  That matters because the checks' own
/// diagnostics go there on purpose (they are not part of the assertion output), and without
/// this they vanish inside the app: a failed check would report only "it failed" with no
/// numbers, which is exactly the situation this catch was written for.
template <typename Body>
char *capture_stdout(const char *output_dir, const char *scratch_name, const char *verdict,
                     Body body) {
	const std::string scratch = std::string(output_dir ? output_dir : ".") + "/" + scratch_name;

	if (!freopen(scratch.c_str(), "w", stdout)) {
		return strdup("could not capture the checks' output (no writable directory)\n");
	}
	// Appending, so a diagnostic written before the first assertion still lands in the report
	// rather than truncating it.
	if (!freopen(scratch.c_str(), "a", stderr)) {
		// Not fatal: the report is still produced, just without the diagnostics.
		(void)0;
	}

	const int failures = body();

	std::fprintf(stdout, "\n%s\n", failures == 0 ? verdict : "FAILED");
	std::fflush(stdout);

	// stderr must be moved off the scratch file *before* it is closed: closing a stream that
	// stderr also points at would flush and close it twice, and the read-back below would then
	// see a stream whose buffer was already handed back.
	std::fflush(stderr);
	(void)freopen("/dev/null", "w", stderr);

	// stdout is a real file, so the text is read back from it.  Reading the file also makes the
	// capture inspectable by hand, since the log stays on the device when the read fails.
	std::fclose(stdout);
	// stdout is a closed stream now, so it is pointed somewhere harmless rather than left
	// dangling: anything that prints afterwards must not write into freed memory.
	(void)freopen("/dev/null", "w", stdout);

	std::FILE *readback = std::fopen(scratch.c_str(), "rb");
	if (!readback) {
		(void)std::remove(scratch.c_str());
		return strdup("could not read the checks' report back\n");
	}
	std::fseek(readback, 0, SEEK_END);
	const long length = std::ftell(readback);
	std::fseek(readback, 0, SEEK_SET);

	if (length <= 0) {
		std::fclose(readback);
		return strdup("the checks produced an empty report\n");
	}

	char *buffer = static_cast<char *>(std::malloc(static_cast<size_t>(length) + 1));
	if (!buffer) {
		std::fclose(readback);
		(void)std::remove(scratch.c_str());
		return nullptr;
	}
	const size_t got = std::fread(buffer, 1, static_cast<size_t>(length), readback);
	buffer[got] = '\0';
	std::fclose(readback);

	// Removed because its contents have been handed back; leaving it would accumulate one log
	// per run in the user's cache.
	(void)std::remove(scratch.c_str());
	return buffer;
}

} // namespace agi_capture
