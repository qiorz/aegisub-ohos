// Aegisub on OHOS -- on-device playback checks.
//
// Why these live in the CLI
// -------------------------
// The decoder cannot be tested from a shell program (the OHOS media libraries need the
// ArkTS runtime -- see provider_avcodec.h), but playback can: OHAudio has no such
// dependency, which is the whole reason it was chosen.  So the player is exercised here
// against the WAV fixtures, where a failure is visible in a plain test run rather than
// only from inside the application.
//
// What is actually being verified
// -------------------------------
// Not "a renderer was created".  A renderer can be created successfully and then never
// call back for data, which looks identical to success at construction time and is
// silent at runtime.  Every check below therefore asserts on *movement*: the position
// must advance, must stop at the end of the range, and must freeze on Stop.

#include "agi_core_c_api.h"

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

namespace agi_playback_checks {
namespace {

int failures = 0;
int checks = 0;

void check(bool ok, std::string const &what) {
	++checks;
	if (!ok) {
		++failures;
		std::printf("      FAIL %s\n", what.c_str());
	}
}

/// Wait until `pred` holds or `timeout_ms` elapses, returning whether it held.
///
/// Polling rather than a fixed sleep: a fixed sleep is either too short (flaky on a
/// loaded emulator) or too long (slow), and neither is a statement about correctness.
template<typename Pred>
bool wait_for(Pred pred, int timeout_ms) {
	const int step = 20;
	for (int waited = 0; waited < timeout_ms; waited += step) {
		if (pred())
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(step));
	}
	return pred();
}

/// True when the failure is the environment, not the port.
///
/// OHAudio reports the underlying AudioPolicyManager failure rather than a distinct
/// "no audio service" code, so the only signal available is the message text.  Matching
/// on it is not elegant, but the alternative -- treating every renderer failure as a
/// port bug -- makes the suite report a false failure on any host without audio, which
/// is a worse failure mode than an imprecise match.
bool looks_like_no_audio_service(std::string const &error) {
	return error.find("renderer") != std::string::npos
	    && error.find("GenerateRenderer = 1") != std::string::npos;
}

} // namespace

int run_playback_checks(std::string const &audio_dir) {
	std::printf("\n-- playback --\n");

	// A 48 kHz fixture, so a 200 ms range is 9600 samples.
	const std::string path = audio_dir + "/tone-16-mono.wav";
	agi_audio *audio = agi_audio_open(path.c_str());
	if (!audio) {
		std::printf("      SKIP no fixture at %s (%s)\n", path.c_str(), agi_last_error());
		std::printf("      (run scripts/make-test-audio.ps1 first)\n");
		return 0;
	}

	const int rate = agi_audio_sample_rate(audio);
	const int64_t total = agi_audio_num_samples(audio);
	std::printf("      fixture: %s  rate=%d samples=%lld\n", agi_audio_format(audio), rate,
	            static_cast<long long>(total));
	check(rate > 0 && total > 0, "the fixture decodes before playback is attempted");

	if (rate <= 0 || total < rate) {
		agi_audio_close(audio);
		std::printf("      SKIP the fixture is too short for a range test\n");
		return 1;
	}

	agi_audio_player *player = agi_audio_player_create(audio);
	if (!player) {
		// Distinguish "the port did something wrong" from "this process cannot reach the
		// audio service".  A program run out of /data/local/tmp cannot get the audio
		// policy proxy from samgr -- the framework logs "sa not start" -- so renderer
		// creation fails on this emulator for reasons that have nothing to do with the
		// code under test.  Registering that as a failure would make the suite red for an
		// environment limitation and hide real regressions behind it.
		const std::string why = agi_last_error();
		if (looks_like_no_audio_service(why)) {
			std::printf("      SKIP the platform would not provide a renderer: %s\n", why.c_str());
			std::printf("      (this shell process has no audio policy service; the HAP runs\n");
			std::printf("       in an application process, which does -- see docs/STATUS.md)\n");
			agi_audio_close(audio);
			return 0;
		}

		std::printf("      FAIL cannot create a player: %s\n", why.c_str());
		++failures;
		++checks;
		agi_audio_close(audio);
		return 1;
	}
	check(true, "created the playback stream");

	check(!agi_audio_player_is_playing(player), "a fresh stream reports not playing");

	// --- a range in the middle of the file ---------------------------------
	const int64_t start = rate / 4;          // 250 ms in
	const int64_t count = rate / 5;          // 200 ms long
	check(agi_audio_player_play(player, start, count) == AGI_OK,
	      "started playback of a 200 ms range");
	check(agi_audio_player_end(player) == start + count,
	      "the reported end matches the requested range");

	// The position must advance on its own: that is the audio thread pulling data, which
	// is the only proof the renderer is actually connected to the device.
	const bool advanced = wait_for(
		[&] { return agi_audio_player_position(player) > start; }, 1500);
	const int64_t mid = agi_audio_player_position(player);
	std::printf("      position %lld ms after start (began at %lld)\n",
	            static_cast<long long>(mid * 1000 / rate), static_cast<long long>(start));
	check(advanced, "the audio thread pulled data and the position advanced");
	check(mid <= start + count, "the position never runs past the requested range");

	// --- the range must end on its own -------------------------------------
	const bool ended = wait_for(
		[&] { return !agi_audio_player_is_playing(player); }, 3000);
	check(ended, "playback reports finished once the range has been delivered");
	check(agi_audio_player_position(player) >= start + count - rate / 50,
	      "playback reached (within one buffer of) the end of the range");

	// The position must stay put once the range is finished rather than wrapping or
	// continuing past the end, which is what a looping or unclamped implementation does.
	const int64_t at_end = agi_audio_player_position(player);
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	check(agi_audio_player_position(player) == at_end,
	      "the position does not advance after the range is finished");

	// --- Stop must freeze the position -------------------------------------
	check(agi_audio_player_play(player, 0, count) == AGI_OK, "replayed from the start");
	check(wait_for([&] { return agi_audio_player_position(player) > 0; }, 1500),
	      "the replay advanced");
	check(agi_audio_player_stop(player) == AGI_OK, "stopped playback");
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	const int64_t stopped_at = agi_audio_player_position(player);
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	check(agi_audio_player_position(player) == stopped_at,
	      "the position stops advancing once playback is stopped");
	check(!agi_audio_player_is_playing(player), "a stopped stream reports not playing");

	// --- volume ------------------------------------------------------------
	check(agi_audio_player_set_volume(player, 0.25) == AGI_OK, "set the volume");
	check(agi_audio_player_set_volume(player, 0.0) == AGI_OK, "muted the volume");
	check(agi_audio_player_set_volume(player, -1.0) == AGI_ERR_INVALID_ARG,
	      "a negative volume is refused");
	check(agi_audio_player_set_volume(player, 1.0) == AGI_OK, "restored the volume");

	// --- bad input ---------------------------------------------------------
	check(agi_audio_player_play(player, 0, 0) == AGI_ERR_INVALID_ARG,
	      "an empty range is refused");
	check(agi_audio_player_play(player, -1, 100) == AGI_ERR_INVALID_ARG,
	      "a negative start is refused");
	check(agi_audio_player_play(nullptr, 0, 100) == AGI_ERR_INVALID_ARG,
	      "a null player is refused rather than crashing");
	check(agi_audio_player_is_playing(nullptr) == 0, "a null player reports not playing");
	// Playing past the end is clamped, not an error: the caller asking for "the rest of
	// the file" should not have to compute the exact remaining length.
	check(agi_audio_player_play(player, total - 10, 100000) == AGI_OK,
	      "a range past the end is clamped rather than refused");
	check(agi_audio_player_end(player) == total,
	      "the clamped end is the end of the audio");
	agi_audio_player_stop(player);

	// The player must be safe to destroy while playing, and the audio source must be
	// safe to close before the player, because both orderings are easy for a caller to
	// produce.  The provider is shared, so neither order frees anything early.
	check(agi_audio_player_play(player, 0, count) == AGI_OK, "started a final playback");
	agi_audio_close(audio);            // the source goes first, deliberately
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	check(agi_audio_player_position(player) > 0,
	      "playback survives the audio handle being closed (the samples are shared)");
	agi_audio_player_destroy(player);  // destroying mid-playback must not crash

	std::printf("      playback checks: %d run, %d failed\n", checks, failures);
	return failures;
}

} // namespace agi_playback_checks

// The CLI's entry point for this suite; declared in core_cli.cpp.
int run_playback_checks(const char *fixture_dir) {
	return agi_playback_checks::run_playback_checks(fixture_dir ? fixture_dir : ".");
}
