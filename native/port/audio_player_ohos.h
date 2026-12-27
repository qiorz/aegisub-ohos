// Aegisub on OHOS -- OHAudio playback, header.
//
// Kept separate from audio_player_ohos.cpp so the OHAudio headers stay in one
// translation unit: <ohaudio/...> pulls in a good deal, and anything that only needs a
// player handles should not pay for it.
//
// Why the provider is a shared_ptr here
// -------------------------------------
// Upstream's AudioPlayer holds a bare `agi::AudioProvider *`, because the desktop
// controller owns the provider and outlives the player.  The OHOS audio path decodes
// eagerly into a heap buffer owned by a shared_ptr (see provider_avcodec_ohos.cpp), and
// the renderer reads from it on a framework-owned audio thread.  Taking a share of that
// ownership is what makes it impossible for the decoded audio to be freed underneath a
// callback that is still reading it.
#pragma once

#include "include/aegisub/audio_player.h"

#include <cstdint>
#include <memory>
#include <mutex>

namespace agi { class AudioProvider; }

/// State shared between the player and the audio-thread callback.
///
/// At namespace scope rather than nested in the class so that the callback in the .cpp
/// can name it: the callback is a plain function pointer (that is what
/// OH_AudioRenderer_Callbacks requires), and a nested private type could not be named
/// from a free function.  Everything below `mutex` is guarded by it, and only the
/// callback and the player's own methods touch it.
struct OHOSAudioRenderState {
	/// Kept alive for as long as the stream can read from it.  Shared, not raw: the
	/// decoded PCM could otherwise be released by whoever opened the file while playback
	/// is still draining, and a use-after-free on the audio thread is a crash with no
	/// useful stack.
	std::shared_ptr<agi::AudioProvider const> provider;

	std::mutex mutex;

	/// First sample of the range being played.
	int64_t range_start = 0;
	/// One past the last sample of the range.
	int64_t range_end = 0;
	/// Next sample to hand to the device.
	int64_t position = 0;
	/// Channel count of the provider's output; the stream is built to match.
	int channels = 1;
	/// Volume multiplier applied per sample.
	double volume = 1.0;
	/// Set once the range has been fully delivered.
	bool finished = false;
};

/// OHAudio-backed playback of a decoded agi::AudioProvider.
///
/// Play() accepts a sample range, which is what the timing UI needs: "play the active
/// line" and "play the primary range" are both ranges, not whole files.
class AudioPlayerOHOS final : public AudioPlayer {
	// OHAudio handles, held as void* on purpose.
	//
	// The framework's names are typedefs of structs it declares privately
	// (`typedef struct OH_AudioRendererStruct OH_AudioRenderer`), so declaring the tags
	// here would either clash or name something unrelated.  The .cpp includes the real
	// headers and casts; keeping them opaque is what stops <ohaudio/...> leaking into
	// every file that merely holds a player.
	void *builder_ = nullptr;
	void *renderer_ = nullptr;

	/// Keeps the decoded audio alive while the renderer can still read it.
	std::shared_ptr<agi::AudioProvider const> provider_;

	/// Shared with the callback via userData.
	std::shared_ptr<OHOSAudioRenderState> state_;

	/// Why the renderer could not be created, for IsUsable() callers to report.
	///
	/// A bare "the platform refused" is not actionable on a device with no debugger: on
	/// an emulator with no audio output the failure comes from one specific setter, and
	/// naming it is the difference between "this device has no audio" and "one parameter
	/// was rejected".
	std::string reason_;

public:
	/// @param provider The decoded audio to play.  Must be 16-bit (Aegisub normalises
	///                 before playback) and non-null; the caller keeps it alive by
	///                 holding the shared_ptr it passes in.
	explicit AudioPlayerOHOS(std::shared_ptr<agi::AudioProvider const> provider);
	~AudioPlayerOHOS() override;

	void Play(int64_t start, int64_t count) override;
	void Stop() override;
	bool IsPlaying() override;

	void SetVolume(double volume) override;

	int64_t GetEndPosition() override;
	int64_t GetCurrentPosition() override;
	void SetEndPosition(int64_t pos) override;

	/// False when the platform refused to create a renderer, so a caller can report a
	/// device problem rather than silently playing nothing.
	bool IsUsable() const { return renderer_ != nullptr; }

	/// Why the renderer is unusable, or an empty string when it is fine.
	const std::string &UnusableReason() const { return reason_; }

	/// The callback state, as void*, for the audio-thread callback function.
	///
	/// RenderState stays private (it is an implementation detail), but the callback in
	/// the .cpp is a free function and has to hand the state to the framework as
	/// userData.  Exposing an opaque pointer keeps the type private while letting the
	/// constructor register the callback.
	void *CallbackState();
};
