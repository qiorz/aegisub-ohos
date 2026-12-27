// Aegisub on OHOS -- audio player interface (fork of src/include/aegisub/audio_player.h).
//
// What was removed and why
// ------------------------
// Upstream also declares:
//
//   struct AudioPlayerFactory {
//       static std::vector<std::string> GetClasses();
//       static std::unique_ptr<AudioPlayer> GetAudioPlayer(agi::AudioProvider *, wxWindow *);
//   };
//
// That factory names wxWindow, and it exists so the desktop can offer the user a
// choice of backends (ALSA, PulseAudio, DirectSound, OpenAL, OSS, PortAudio).  OHOS
// has exactly one, so there is nothing to enumerate and nothing to choose; the port
// constructs its player directly.  Dropping the factory is what removes the last
// wxWidgets reference from this header.
//
// The interface itself is unchanged.

#pragma once

#include <libaegisub/exception.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace agi { class AudioProvider; }

class AudioPlayer {
protected:
	/// Not owned: the provider outlives the player in every call path, because the
	/// audio controller closes the provider only after stopping playback.
	agi::AudioProvider *provider;

public:
	AudioPlayer(agi::AudioProvider *provider) : provider(provider) { }
	virtual ~AudioPlayer() = default;

	/// Play a range of samples, starting at `start` and covering `count`.
	virtual void Play(int64_t start, int64_t count) = 0;
	/// Stop playing.
	virtual void Stop() = 0;
	/// True while samples are being played.
	virtual bool IsPlaying() = 0;

	/// Set the playback volume as a multiplier.
	virtual void SetVolume(double volume) = 0;

	/// End of the range being played, in samples.
	virtual int64_t GetEndPosition() = 0;
	/// Current playback position in samples.
	virtual int64_t GetCurrentPosition() = 0;
	/// Change the end of the range being played, in samples.
	virtual void SetEndPosition(int64_t pos) = 0;
};

DEFINE_EXCEPTION(AudioPlayerOpenError, agi::Exception);
