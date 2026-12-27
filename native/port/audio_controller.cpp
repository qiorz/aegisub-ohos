// Aegisub on OHOS -- AudioController implementation.
//
// Scope note
// ----------
// This implements the *timing* half and delegates the *playback* half to the player
// object it is handed.  Upstream fuses the two: it also owns a wxTimer that polls the
// playback position, handles system power events, and implements push-to-talk.  The
// ArkUI side drives its own timer, so what has to live here is "which range should
// play" plus the delegation.
//
// With no player installed the playback calls are no-ops that report false/-1.  That
// is a real state rather than a stub: the timing UI is fully usable (markers, ranges,
// rendering styles) before any audio is loaded, and upstream is in the same situation
// whenever its provider is null.

#include "audio_controller.h"

#include "audio_timing.h"

#include <utility>

AudioController::AudioController(agi::Context *c) : context(c) { }

AudioController::~AudioController() = default;

void AudioController::SetProvider(agi::AudioProvider *new_provider) {
	// Stop before changing the provider: a player mid-stream holds the old one, and
	// letting it keep reading after the caller frees it would be a use-after-free.
	Stop();
	provider = new_provider;
}

void AudioController::SetTimingController(std::unique_ptr<AudioTimingController> new_controller) {
	// Stop first: the incoming controller may define a different primary range, and
	// leaving something playing that the new controller does not know about would
	// desynchronise the display from what is audible.
	Stop();
	timing_controller = std::move(new_controller);
}

void AudioController::SetPlayer(std::unique_ptr<AudioPlayer> new_player) {
	// Stop before replacing, so a playing stream is not orphaned with nothing holding
	// a reference able to stop it.
	if (player)
		player->Stop();
	player = std::move(new_player);
	if (player)
		player->SetVolume(1.0);
}

void AudioController::PlayRange(TimeRange const &range) {
	primary_range = range;

	// An empty range is a legitimate state -- the active line may have no timing yet
	// -- and playing zero samples would look like a hang.
	if (!player || range.length() <= 0)
		return;

	player->Play(ms_to_samples(range.begin()), ms_to_samples(range.length()));
}

void AudioController::PlayPrimaryRange() {
	if (!timing_controller)
		return;
	PlayRange(timing_controller->GetPrimaryPlaybackRange());
}

void AudioController::Stop() {
	if (player)
		player->Stop();
}

bool AudioController::IsPlaying() const {
	return player && player->IsPlaying();
}

int AudioController::GetPlaybackPosition() const {
	if (!player || !player->IsPlaying())
		return -1;
	return static_cast<int>(samples_to_ms(player->GetCurrentPosition()));
}

void AudioController::SetVolume(double volume) {
	if (player)
		player->SetVolume(volume);
}

int64_t AudioController::ms_to_samples(int ms) const {
	if (!sample_rate())
		return 0;
	return static_cast<int64_t>(ms) * sample_rate() / 1000;
}

int64_t AudioController::samples_to_ms(int64_t samples) const {
	if (!sample_rate())
		return 0;
	return samples * 1000 / sample_rate();
}

int AudioController::sample_rate() const {
	// The public accessor, not the field: AudioProvider's members are protected, which
	// is what the first compile of this file reported.
	return provider ? provider->GetSampleRate() : 0;
}
