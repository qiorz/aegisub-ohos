// Aegisub on OHOS -- the video self-test, reachable from the application.
//
// Why this is not in the CLI
// --------------------------
// The video codecs live in the media stack, and linking that into a shell program pulls in
// libace_napi.z.so and the ArkTS runtime transitively: the binary then fails to start with a
// wall of "Error relocating ... symbol not found".  That was measured twice -- once when the
// audio decoder was first tried in the CLI, and again when the video codecs were added to the
// CLI's link line in this round.  So the round trip runs where the media stack works.

#include "agi_core_c_api.h"
#include "agi_capture.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

/// Declared in probe/video_checks.cpp; returns the number of failures.
int run_video_checks(const char *fixture_dir);

/// Declared in probe/video_container.cpp; returns the number of failures.
int probe_video_container_fd(int32_t fd, int64_t offset, int64_t size);

/// Declared in probe/video_provider_checks.cpp; returns the number of failures.
extern "C" int run_video_provider_checks(int32_t fd, int64_t offset, int64_t size);

namespace {

} // namespace

extern "C" char *agi_video_selftest(const char *output_dir) {
	const char *dir = output_dir ? output_dir : ".";
	return agi_capture::capture_stdout(dir, "video-selftest.log", "VIDEO SELFTEST PASSED",
	                      [dir] { return run_video_checks(dir); });
}

extern "C" char *agi_video_probe_report(int32_t fd, int64_t offset, int64_t size,
                                        const char *scratch_dir) {
	// The scratch file only has to be somewhere writable, and the caller knows where that is:
	// the application's cache directory is passed in, because the process's working directory
	// is not writable inside the sandbox.
	return agi_capture::capture_stdout(scratch_dir, "video-probe.log", "VIDEO PROBE DONE",
	                      [fd, offset, size] {
		                      return probe_video_container_fd(fd, offset, size);
	                      });
}

extern "C" char *agi_video_provider_report(int32_t fd, int64_t offset, int64_t size,
                                           const char *scratch_dir) {
	return agi_capture::capture_stdout(scratch_dir, "video-provider.log", "VIDEO PROVIDER PASSED",
	                      [fd, offset, size] {
		                      return run_video_provider_checks(fd, offset, size);
	                      });
}
