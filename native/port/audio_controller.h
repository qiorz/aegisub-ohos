// Aegisub on OHOS -- minimal AudioController.
//
// Why this is not a copy of upstream
// ---------------------------------
// Upstream's `src/audio_controller.h` is a wx-side controller: it owns a wxTimer,
// subscribes to system power events (wxPowerEvent) so playback can be suspended, and
// drives the audio display through wx windows.  None of that exists here, and the
// ArkUI side does its own timing.
//
// What the timing controllers actually reach for is small: the karaoke controller
// calls `PlayPrimaryRange()`, and the dialogue controller needs somewhere to install
// itself as the active timing controller.  This declares those, plus the playback
// queries a UI needs, and nothing else.
//
// The player is held by interface so that the OHAudio implementation stays in its own
// translation unit and this header does not depend on <ohaudio/...>.

#pragma once

#include "time_range.h"

#include <libaegisub/audio/provider.h>

// The player interface.  Upstream spells this <aegisub/audio_player.h>, which the
// desktop build reaches through src/include; the port keeps the same spelling so the
// ported sources do not have to be edited, and puts it on the include path where
// "include/aegisub/context.h" already lives.
#include "include/aegisub/audio_player.h"

#include <memory>

namespace agi { struct Context; }

class AudioTimingController;

class AudioController {
	/// The owning context.  Not owned; used by the timing controllers rather than by
	/// this class directly, which is why nothing here dereferences it.
	agi::Context *context;

	/// The active timing controller; ownership, not a borrow.
	std::unique_ptr<AudioTimingController> timing_controller;

	/// The platform player.  Null until a player has been installed.
	std::unique_ptr<AudioPlayer> player;

	/// The audio being played.  Not owned: the caller that opened it outlives this,
	/// and the player only borrows it too.  Used solely for the millisecond/sample
	/// conversion, since the ranges are expressed in time but the player counts
	/// samples.
	agi::AudioProvider *provider = nullptr;

	/// The range most recently played, for the UI to reflect.
	TimeRange primary_range{0, 0};

	/// The provider's sample rate, or 0 when nothing is loaded.
	int sample_rate() const;

	/// Convert a duration in milliseconds to samples at the current rate.
	int64_t ms_to_samples(int ms) const;
	/// Convert a sample count to milliseconds at the current rate.
	int64_t samples_to_ms(int64_t samples) const;

public:
	/// @param c The context this controller belongs to.  Not owned, and must outlive
	///          the controller.  Kept because the timing controllers reach back through
	///          the context for the subtitle file and selection.
	explicit AudioController(agi::Context *c);
	~AudioController();

	// --- audio provider -----------------------------------------------------
	/// Point the controller at the audio being edited.
	///
	/// Does not take ownership.  The ArkUI side opens the provider, keeps it alive for
	/// as long as the file is loaded, and clears this with nullptr when closing it.
	void SetProvider(agi::AudioProvider *new_provider);

	/// The audio being edited, or nullptr.
	agi::AudioProvider *GetProvider() const { return provider; }

	// --- timing controller --------------------------------------------------
	/// Install the timing controller whose primary range PlayPrimaryRange plays.
	void SetTimingController(std::unique_ptr<AudioTimingController> new_controller);

	/// The installed timing controller, or nullptr.
	AudioTimingController *GetTimingController() const { return timing_controller.get(); }

	// --- playback -----------------------------------------------------------
	/// Play the timing controller's primary playback range.
	///
	/// A no-op when no timing controller is installed or the range is empty: the
	/// upstream signature returns void, so there is nowhere to report "nothing to
	/// play", and silently doing nothing is the honest behaviour.
	void PlayPrimaryRange();

	/// Play an explicit range of milliseconds.
	void PlayRange(TimeRange const &range);

	/// Stop playback.
	void Stop();

	/// True while audio is being played back.
	bool IsPlaying() const;

	/// Current playback position in milliseconds, or -1 when not playing.
	int GetPlaybackPosition() const;

	/// The range most recently requested for playback.
	TimeRange GetPrimaryRange() const { return primary_range; }

	/// Set the playback volume as a multiplier (1.0 is unchanged).
	void SetVolume(double volume);

	// --- player ownership ---------------------------------------------------
	/// Give this controller a player to drive.
	///
	/// Separate from construction because the player needs an audio provider, which is
	/// opened later than the context graph is built.
	void SetPlayer(std::unique_ptr<AudioPlayer> new_player);
};
