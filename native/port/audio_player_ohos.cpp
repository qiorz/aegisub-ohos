// Aegisub on OHOS -- OHAudio playback.
//
// Why OHAudio rather than OH_AVPlayer
// -----------------------------------
// OH_AVPlayer is a file player: it wants a URI and plays a whole asset, and it gives
// no way to play an arbitrary sample range.  Aegisub's audio player must do exactly
// that -- "play from this line's start to its end, then stop" is the core interaction
// -- so the streaming renderer (OHAudio) is the right level.  It also keeps a single
// decode path: the PCM has already been produced by provider_avcodec_ohos.cpp, and
// this only has to push it at the device.
//
// Threading
// ---------
// OH_AudioRenderer_OnWriteData is called on an audio thread owned by the framework.
// It may not block for long and must never call back into the renderer, so it only
// fills the buffer and updates plain counters.  Everything that touches the renderer
// itself (start/stop/seek) happens on the caller's thread and is serialised by the
// mutex.
//
// The one thing that *can* block in the callback is agi::AudioProvider::GetAudio,
// which for a freshly opened file may wait for decoding.  That is unavoidable for a
// pull-based renderer and matches what upstream's desktop backends do; the provider is
// eagerly decoded before playback starts (see provider_avcodec_ohos.cpp), so in
// practice it is a memcpy.
//
// End of range
// ------------
// The renderer keeps running and is fed silence once the requested range is finished,
// rather than stopping itself: stopping from inside the callback would deadlock.
// `finished_playing_` records that the range is done so the caller can stop on its own
// thread, and so IsPlaying() reports the truth immediately rather than only when
// someone gets around to stopping the stream.

#include "audio_player_ohos.h"

#include <libaegisub/audio/provider.h>

#include <multimedia/native_audio_channel_layout.h>
#include <ohaudio/native_audiostream_base.h>
#include <ohaudio/native_audiorenderer.h>
#include <ohaudio/native_audiostreambuilder.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

/// The header holds the two OHAudio handles as void* to keep <ohaudio/...> out of it;
/// these turn them back into the framework's types.  Only this translation unit needs
/// the casts, and naming them once beats repeating them at every call site.
OH_AudioStreamBuilder *as_builder(void *p) {
	return static_cast<OH_AudioStreamBuilder *>(p);
}

OH_AudioRenderer *as_renderer(void *p) {
	return static_cast<OH_AudioRenderer *>(p);
}

/// Pull one buffer of audio out of the provider.

/// Scale interleaved signed 16-bit samples in place.
///
/// Done by hand rather than through agi::AudioProvider::GetAudioWithVolume because that
/// takes a float volume and this is the only place it is needed; keeping it here makes
/// the arithmetic visible.  Rounding is half-away-from-zero, which is what a listener
/// expects from a volume control.
void apply_volume(int16_t *samples, size_t count, double volume) {
	if (volume == 1.0)
		return;
	for (size_t i = 0; i < count; ++i) {
		const double scaled = samples[i] * volume;
		const double rounded = scaled < 0.0 ? scaled - 0.5 : scaled + 0.5;
		int value = static_cast<int>(rounded);
		// Clamp rather than wrap: a volume above 1.0 is allowed, and wrapping would turn
		// a loud passage into noise.
		value = std::clamp(value, -32768, 32767);
		samples[i] = static_cast<int16_t>(value);
	}
}

int32_t on_write_data(OH_AudioRenderer *, void *user_data, void *buffer, int32_t length) {
	auto *state = static_cast<OHOSAudioRenderState *>(user_data);

	std::lock_guard<std::mutex> lock(state->mutex);

	// Zero first, so every path that returns early leaves silence rather than whatever
	// the framework had in the buffer.
	std::memset(buffer, 0, static_cast<size_t>(length));

	if (state->finished || state->channels <= 0 || !state->provider)
		return 0;

	if (state->position >= state->range_end) {
		state->finished = true;
		return 0;
	}

	const int frame_bytes = state->channels * 2;   // S16LE
	const int64_t frames_wanted = length / frame_bytes;
	if (frames_wanted <= 0)
		return 0;

	const int64_t frames_left = state->range_end - state->position;
	const int64_t frames = std::min(frames_wanted, frames_left);

	state->provider->GetAudio(buffer, state->position, frames);
	apply_volume(static_cast<int16_t *>(buffer),
	             static_cast<size_t>(frames) * static_cast<size_t>(state->channels),
	             state->volume);

	state->position += frames;
	if (state->position >= state->range_end)
		state->finished = true;

	// The callback is expected to report how much valid data it wrote; leaving the rest
	// as the silence memset above is correct and is what a partial final buffer wants.
	return static_cast<int32_t>(frames * frame_bytes);
}

/// Events and errors are ignored on purpose.  Nothing in the timing UI depends on
/// them, and upstream's desktop backends ignore the same notifications; only the
/// return code matters, and 0 means "handled".
int32_t on_stream_event(OH_AudioRenderer *, void *, OH_AudioStream_Event) { return 0; }
int32_t on_interrupt_event(OH_AudioRenderer *, void *, OH_AudioInterrupt_ForceType,
                           OH_AudioInterrupt_Hint) { return 0; }
int32_t on_renderer_error(OH_AudioRenderer *, void *, OH_AudioStream_Result) { return 0; }

} // namespace

AudioPlayerOHOS::AudioPlayerOHOS(std::shared_ptr<agi::AudioProvider const> provider)
: AudioPlayer(const_cast<agi::AudioProvider *>(provider.get()))
, state_(std::make_shared<OHOSAudioRenderState>())
, provider_(std::move(provider)) {
	// The base class's `provider` is a raw pointer used by nothing else here, but it
	// must point at the live object; provider_ owns it for as long as this player.
	state_->provider = provider_;
	state_->channels = provider_ ? provider_->GetChannels() : 0;

	if (!provider_)
		return;
	const int sample_rate = provider_->GetSampleRate();
	if (sample_rate <= 0 || state_->channels <= 0)
		return;

	if (OH_AudioStreamBuilder_Create(reinterpret_cast<OH_AudioStreamBuilder **>(&builder_), AUDIOSTREAM_TYPE_RENDERER) != AUDIOSTREAM_SUCCESS) {
		builder_ = nullptr;
		reason_ = "OH_AudioStreamBuilder_Create failed";
		return;
	}

	// The buffer is built to match what the provider produces.  Aegisub normalises
	// everything to 16-bit before it reaches a player, so S16LE is the only format
	// asked for; if that ever changes, the provider's AreSamplesFloat() decides here.
	//
	// Every setter's result is checked, because on a device with no audio output the
	// rejection can surface at any of them rather than at GenerateRenderer, and a null
	// renderer with no stated reason is not actionable from a device log.
	auto note = [this](OH_AudioStream_Result rc, const char *what) {
		if (rc != AUDIOSTREAM_SUCCESS && reason_.empty())
			reason_ = std::string(what) + " = " + std::to_string(static_cast<int>(rc));
	};
	note(OH_AudioStreamBuilder_SetSamplingRate(as_builder(builder_), sample_rate),
	     "SetSamplingRate");
	note(OH_AudioStreamBuilder_SetChannelCount(as_builder(builder_), state_->channels),
	     "SetChannelCount");
	// The channel layout must be stated as well as the count.  Aegisub normalises to
	// mono, but the renderer is built for whatever the provider actually has so that a
	// future stereo path needs no change here.  This is also a required parameter on
	// current API levels: leaving it out makes GenerateRenderer fail with
	// AUDIOSTREAM_ERROR_INVALID_PARAM (1), which is what the first device run reported
	// and which says nothing about which parameter was missing.
	note(OH_AudioStreamBuilder_SetChannelLayout(as_builder(builder_),
	                                            state_->channels >= 2 ? CH_LAYOUT_STEREO
	                                                                  : CH_LAYOUT_MONO),
	     "SetChannelLayout");
	note(OH_AudioStreamBuilder_SetSampleFormat(as_builder(builder_), AUDIOSTREAM_SAMPLE_S16LE),
	     "SetSampleFormat");
	note(OH_AudioStreamBuilder_SetEncodingType(as_builder(builder_), AUDIOSTREAM_ENCODING_TYPE_RAW),
	     "SetEncodingType");
	// Music, not a notification: this is the audio being edited, and it should behave
	// like a media stream for focus and volume purposes.
	note(OH_AudioStreamBuilder_SetRendererInfo(as_builder(builder_), AUDIOSTREAM_USAGE_MUSIC),
	     "SetRendererInfo");
	// Low latency is unnecessary for editing and costs power and stability; NORMAL also
	// uses a larger buffer, which makes underruns far less likely on an emulator.
	note(OH_AudioStreamBuilder_SetLatencyMode(as_builder(builder_), AUDIOSTREAM_LATENCY_MODE_NORMAL),
	     "SetLatencyMode");

	OH_AudioRenderer_Callbacks callbacks = {};
	callbacks.OH_AudioRenderer_OnWriteData = on_write_data;
	callbacks.OH_AudioRenderer_OnStreamEvent = on_stream_event;
	callbacks.OH_AudioRenderer_OnInterruptEvent = on_interrupt_event;
	callbacks.OH_AudioRenderer_OnError = on_renderer_error;
	note(OH_AudioStreamBuilder_SetRendererCallback(as_builder(builder_), callbacks, CallbackState()),
	     "SetRendererCallback");

	// Generated into a typed local, then stored: renderer_ is void* to keep the
	// framework headers out of the player's own header, and passing its address
	// directly would need a reinterpret_cast of a pointer-to-pointer.
	OH_AudioRenderer *renderer = nullptr;
	const OH_AudioStream_Result generated =
		OH_AudioStreamBuilder_GenerateRenderer(as_builder(builder_), &renderer);
	note(generated, "GenerateRenderer");
	if (generated != AUDIOSTREAM_SUCCESS)
		renderer = nullptr;
	renderer_ = renderer;
}

AudioPlayerOHOS::~AudioPlayerOHOS() {
	if (renderer_) {
		// Stop before releasing: releasing a running stream is not defined to work.
		OH_AudioRenderer_Stop(as_renderer(renderer_));
		OH_AudioRenderer_Release(as_renderer(renderer_));
	}
	if (builder_)
		OH_AudioStreamBuilder_Destroy(as_builder(builder_));
}

void *AudioPlayerOHOS::CallbackState() {
	// RenderState is private, so the audio-thread callback receives it as void* and
	// casts it back; see the declaration for why it is not simply a public type.
	return state_.get();
}

void AudioPlayerOHOS::Play(int64_t start, int64_t count) {
	if (!renderer_ || !provider_)
		throw AudioPlayerOpenError("the OHAudio renderer could not be created");

	Stop();

	{
		std::lock_guard<std::mutex> lock(state_->mutex);
		state_->range_start = std::max<int64_t>(start, 0);
		state_->range_end = std::min<int64_t>(state_->range_start + count,
		                                      provider_->GetNumSamples());
		state_->position = state_->range_start;
		state_->finished = state_->range_end <= state_->range_start;
	}

	if (state_->finished)
		return;   // an empty range is a no-op, not an error

	// Flush discards anything the previous run left buffered, so a seek does not play a
	// few frames of wherever playback last stopped.
	OH_AudioRenderer_Flush(as_renderer(renderer_));
	OH_AudioRenderer_Start(as_renderer(renderer_));
}

void AudioPlayerOHOS::Stop() {
	if (!renderer_)
		return;
	{
		std::lock_guard<std::mutex> lock(state_->mutex);
		state_->finished = true;
	}
	OH_AudioRenderer_Stop(as_renderer(renderer_));
}

bool AudioPlayerOHOS::IsPlaying() {
	if (!renderer_)
		return false;

	// Ask the framework for the real state rather than trusting a local flag: the
	// stream can also be stopped by the system (focus loss, interruption), and the UI
	// would otherwise show a play button for audio that is not playing.
	OH_AudioStream_State current = AUDIOSTREAM_STATE_INVALID;
	if (OH_AudioRenderer_GetCurrentState(as_renderer(renderer_), &current) != AUDIOSTREAM_SUCCESS)
		return false;

	if (current != AUDIOSTREAM_STATE_RUNNING)
		return false;

	// A running stream that has delivered its whole range is not "playing": the range
	// semantics require this to report false so the caller stops it.
	std::lock_guard<std::mutex> lock(state_->mutex);
	return !state_->finished;
}

void AudioPlayerOHOS::SetVolume(double volume) {
	std::lock_guard<std::mutex> lock(state_->mutex);
	state_->volume = std::max(volume, 0.0);
}

int64_t AudioPlayerOHOS::GetEndPosition() {
	std::lock_guard<std::mutex> lock(state_->mutex);
	return state_->range_end;
}

void AudioPlayerOHOS::SetEndPosition(int64_t pos) {
	if (!provider_)
		return;
	std::lock_guard<std::mutex> lock(state_->mutex);
	state_->range_end = std::min<int64_t>(std::max<int64_t>(pos, state_->range_start),
	                                     provider_->GetNumSamples());
	// Shortening the range past the current position finishes it immediately.
	if (state_->position >= state_->range_end)
		state_->finished = true;
}

int64_t AudioPlayerOHOS::GetCurrentPosition() {
	// Read the counter the callback advances rather than OH_AudioRenderer_GetFramesWritten,
	// because the latter counts frames since the stream was created and does not reset on
	// Flush/Start, which would make a seek report the wrong time.
	std::lock_guard<std::mutex> lock(state_->mutex);
	return state_->position;
}
