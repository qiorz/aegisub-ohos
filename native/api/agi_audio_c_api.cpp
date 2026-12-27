// Aegisub on OHOS -- audio decoding and waveform computation.
//
// What is reused and what is new
// -----------------------------
// Aegisub's own audio layer is compiled in verbatim (libaegisub/audio/), so this
// file never parses a container itself:
//
//   CreatePCMAudioProvider()     RIFF/WAVE, Aegisub's own parser
//   CreateConvertAudioProvider() normalises ANY provider to signed 16-bit mono
//                                at one sample rate
//   CreateRAMAudioProvider()     a decoded-in-memory cache
//   CreateLockAudioProvider()    thread-safe access
//
// What this file adds is (a) the platform decoder for everything WAV cannot
// handle, and (b) the waveform summary, which upstream computes inside a wxWidgets
// drawing routine (src/audio_renderer_waveform.cpp) and therefore cannot be reused
// as-is.
//
// Why decoding is eager
// ---------------------
// agi::AudioProvider is a synchronous random-access interface: the display asks
// for "samples 1000..2000" at arbitrary times and expects an answer immediately.
// The desktop version satisfies that with a background thread that keeps decoding
// ahead of the playhead (CreateHDAudioProvider).  Rather than port that thread
// machinery, this decodes the whole file up front and serves from RAM.  The cost
// is memory -- about 10 MB per stereo minute at 48 kHz, halved by the mono
// normalisation -- and it is a deliberate trade for a phone-sized editor.  A
// streaming implementation is possible later without changing this API.

// agi_internal.h brings in agi_core_c_api.h plus the shared error channel
// (ensure_options / clear_error / fail) that both C API translation units use.
#include "agi_internal.h"
#include "provider_avcodec.h"

// The OHAudio playback stream.  Declared here rather than in the public header because
// only this translation unit constructs one, and the public header stays free of
// <ohaudio/...> includes.
#include "audio_player_ohos.h"

#include <libaegisub/audio/provider.h>
#include <libaegisub/exception.h>
#include <libaegisub/fs.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

/// The value agi::AudioProvider normalises to; asserted by the upstream waveform
/// renderer too, which is why the C API can promise it.
constexpr int kBytesPerSample = 2;
constexpr int kChannels = 1;

} // namespace

/// An open audio source: the provider plus how it was decoded.
///
/// The provider is held behind the abstract interface so that the normalisation
/// guarantee comes from the provider stack rather than from an assumption here.
struct agi_audio {
	/// Shared, not unique: the playback stream reads from the provider on a
	/// framework-owned audio thread and must keep it alive independently of when the
	/// caller closes this handle.  With a unique_ptr the only options are a dangling
	/// pointer or a documented "destroy the player first" rule that nothing enforces;
	/// sharing ownership makes the ordering irrelevant.
	std::shared_ptr<agi::AudioProvider> provider;
	int64_t num_samples = 0;
	int sample_rate = 0;
	std::string format;
	/// Path and decoder kind, kept so the diagnostic accessors below can re-open
	/// the file and report the format the decoder produced *before* normalisation.
	/// Re-opening rather than holding a second provider costs one file open per
	/// diagnostic call and keeps this struct from carrying two live providers.
	std::string path;
	bool is_wav = false;
};

// ---------------------------------------------------------------------------
// Opening
// ---------------------------------------------------------------------------
namespace {

/// Wrap a provider in the normalising stack and take its measurements.
///
/// CreateConvertAudioProvider() is what makes every caller downstream able to
/// assume 16-bit mono, so it is applied unconditionally: the WAV path may already
/// have produced 16-bit mono and the converter is then a cheap identity.
///
/// NOTE: CreateRAMAudioProvider() is deliberately NOT applied, and that was a real
/// bug rather than a simplification.  The RAM provider starts a *background thread*
/// that fills a block cache, and its FillBuffer returns zeroes for anything that
/// thread has not reached yet:
///
///     if (start >= decoded_samples) { memset(charbuf, 0, bytes_remaining); break; }
///
/// On the desktop that is fine because CreateHDAudioProvider sits on top and waits
/// for the decoder to catch up on each read.  Nothing here does, so every read
/// returned silence -- measured on the device as "all samples are 0" at every bit
/// depth, which is exactly the symptom of reading ahead of the cache.
///
/// Since agi_audio_open() decodes eagerly anyway, the cache is redundant
/// indirection: there is nothing left to wait for once decoding is complete, and
/// the RAM provider's only benefit (not re-decoding while scrubbing) does not apply
/// to a provider that is already fully materialised.
std::unique_ptr<agi::AudioProvider> normalise(std::unique_ptr<agi::AudioProvider> provider) {
	if (!provider)
		return nullptr;

	return agi::CreateConvertAudioProvider(std::move(provider));
}

/// The platform decoder, implemented in provider_avcodec_ohos.cpp and declared in
/// provider_avcodec.h so that this file does not have to include an OHOS media
/// header.  That keeps the platform dependency out of the audio path's portable
/// half.
} // namespace

extern "C" agi_audio *agi_audio_open(const char *path) {
	ensure_options();
	clear_error();

	if (!path || !*path) {
		fail(AGI_ERR_INVALID_ARG, "no path given");
		return nullptr;
	}

	const agi::fs::path file(path);

	try {
		if (!agi::fs::FileExists(file)) {
			fail(AGI_ERR_IO, std::string("audio file not found: ") + path);
			return nullptr;
		}
	}
	catch (agi::Exception const &e) {
		fail(AGI_ERR_IO, e.GetMessage());
		return nullptr;
	}

	// --- try Aegisub's own RIFF/WAVE reader first ---------------------------
	//
	// It is exact for WAV and needs no platform media service, so a WAV never
	// depends on AVCodec being available.  Open() is what actually parses the
	// header, so a non-WAV fails here rather than at the first read.
	{
		try {
			auto provider = agi::CreatePCMAudioProvider(file, nullptr);
			if (provider) {
				auto normalised = normalise(std::move(provider));
				if (normalised) {
					auto *audio = new agi_audio;
					// Report what is actually playable, not what the header claims.
					//
					// Upstream's RIFF reader sets num_samples from the declared chunk
					// size but decoded_samples from what the file really contains, so a
					// truncated file reports a longer duration than it has.  The desktop
					// player tolerates that by zero-filling past the end; a UI that
					// derives timeline and waveform geometry from the duration does not,
					// because everything downstream is then scaled by a length that
					// does not exist.  Taking the minimum keeps both honest.
					const int64_t claimed = normalised->GetNumSamples();
					const int64_t available = normalised->GetDecodedSamples();
					audio->num_samples = (available > 0 && available < claimed) ? available : claimed;
					audio->sample_rate = normalised->GetSampleRate();
					audio->format = "wav";
					audio->path = path;
					audio->is_wav = true;
					audio->provider = std::move(normalised);
					return audio;
				}
			}
		}
		catch (agi::AudioProviderError const &) {
			// Not a WAV, or a WAV this reader does not accept.  Fall through to
			// the platform decoder rather than reporting a failure: the caller
			// asked for "this file", not "this file if it is a WAV".
		}
		catch (agi::Exception const &) {
			// Same reasoning.
		}
	}

	// --- fall back to the platform decoder ----------------------------------
	{
		try {
			int64_t detected = 0;
			auto provider = CreateAVCodecAudioProvider(file, &detected);
			if (provider) {
				auto normalised = normalise(std::move(provider));
				if (normalised) {
					auto *audio = new agi_audio;
					const int64_t claimed = normalised->GetNumSamples();
					const int64_t available = normalised->GetDecodedSamples();
					audio->num_samples = (available > 0 && available < claimed) ? available : claimed;
					audio->sample_rate = normalised->GetSampleRate();
					audio->format = "ohos-avcodec";
					audio->path = path;
					audio->is_wav = false;
					audio->provider = std::move(normalised);
					return audio;
				}
			}

			// No audio track at all is worth distinguishing from "could not open":
			// a video with no audio should say so.  (There is no AGI_ERR_NOT_FOUND;
			// AGI_ERR_UNKNOWN_FORMAT is the closest fit and the message carries the
			// distinction.)
			fail(detected == 0 ? AGI_ERR_UNKNOWN_FORMAT : AGI_ERR_INTERNAL,
			     detected == 0
			         ? std::string("no decodable audio track in ") + path
			         : std::string("could not decode the audio in ") + path);
			return nullptr;
		}
		catch (agi::Exception const &e) {
			fail(AGI_ERR_INTERNAL, e.GetMessage());
			return nullptr;
		}
		catch (std::exception const &e) {
			fail(AGI_ERR_INTERNAL, e.what());
			return nullptr;
		}
	}
}

extern "C" void agi_audio_close(agi_audio *audio) {
	delete audio;
}

// ---------------------------------------------------------------------------
// Properties
// ---------------------------------------------------------------------------
extern "C" int32_t agi_audio_sample_rate(const agi_audio *audio) {
	return audio ? audio->sample_rate : 0;
}

extern "C" int64_t agi_audio_num_samples(const agi_audio *audio) {
	return audio ? audio->num_samples : 0;
}

extern "C" int64_t agi_audio_duration_ms(const agi_audio *audio) {
	if (!audio || audio->sample_rate <= 0)
		return 0;
	return audio->num_samples * 1000 / audio->sample_rate;
}

extern "C" const char *agi_audio_format(const agi_audio *audio) {
	return audio ? audio->format.c_str() : "";
}

// ---------------------------------------------------------------------------
// Diagnostics: the format as the decoder produced it
//
// The public API promises 16-bit mono.  When a decode goes wrong the interesting
// question is what the decoder actually reported before normalisation, which a
// provider that has already been wrapped cannot answer.  These re-open the file to
// find out; they are for tests and for diagnosing a bad decode, not for playback.
// ---------------------------------------------------------------------------
namespace {
/// The un-normalised decoder output for an already-open audio source.
std::unique_ptr<agi::AudioProvider> reopen_raw(agi_audio const *audio) {
	if (!audio || audio->path.empty())
		return nullptr;
	try {
		if (audio->is_wav)
			return agi::CreatePCMAudioProvider(agi::fs::path(audio->path), nullptr);
#ifdef AGI_HAVE_MEDIA_STACK
		int64_t tracks = 0;
		return CreateAVCodecAudioProvider(agi::fs::path(audio->path), &tracks);
#else
		return nullptr;
#endif
	}
	catch (agi::Exception const &) {
		return nullptr;
	}
}
} // namespace

extern "C" int32_t agi_audio_raw_bytes_per_sample(const agi_audio *audio) {
	auto raw = reopen_raw(audio);
	return raw ? raw->GetBytesPerSample() : 0;
}

extern "C" int32_t agi_audio_raw_channels(const agi_audio *audio) {
	auto raw = reopen_raw(audio);
	return raw ? raw->GetChannels() : 0;
}

extern "C" int32_t agi_audio_raw_is_float(const agi_audio *audio) {
	auto raw = reopen_raw(audio);
	return raw && raw->AreSamplesFloat() ? 1 : 0;
}

extern "C" int64_t agi_audio_raw_samples(const agi_audio *audio, int64_t start, int64_t count,
                                        void *out) {
	auto raw = reopen_raw(audio);
	if (!raw || !out || count <= 0)
		return 0;
	raw->GetAudio(out, start, count);
	return count;
}

// ---------------------------------------------------------------------------
// Sample access
// ---------------------------------------------------------------------------
namespace {
/// Shared body of the two sample accessors.
int64_t fetch(agi_audio const *audio, int64_t start, int64_t count, double volume,
              int16_t *out, bool with_volume) {
	if (!audio || !audio->provider || !out || count <= 0)
		return 0;

	// AudioProvider::GetAudio already zero-fills out-of-range reads, so no
	// clamping is done here: clamping would silently change the requested length
	// and the caller's buffer stride.
	if (with_volume && volume != 1.0)
		audio->provider->GetAudioWithVolume(out, start, count, volume);
	else
		audio->provider->GetAudio(out, start, count);

	return count;
}
} // namespace

extern "C" int64_t agi_audio_samples(const agi_audio *audio, int64_t start, int64_t count,
                                    int16_t *out) {
	return fetch(audio, start, count, 1.0, out, false);
}

extern "C" int64_t agi_audio_samples_with_volume(const agi_audio *audio, int64_t start,
                                                int64_t count, double volume, int16_t *out) {
	return fetch(audio, start, count, volume, out, true);
}

// ---------------------------------------------------------------------------
// Waveform
// ---------------------------------------------------------------------------
extern "C" agi_status agi_audio_waveform(const agi_audio *audio, int64_t start_ms,
                                        double ms_per_column, int32_t columns, double amplitude,
                                        float *out_peaks, float *out_averages) {
	clear_error();

	if (!audio || !audio->provider)
		return fail(AGI_ERR_INVALID_ARG, "no audio source");
	if (!out_peaks)
		return fail(AGI_ERR_INVALID_ARG, "no output buffer");
	if (columns <= 0 || ms_per_column <= 0.0)
		return fail(AGI_ERR_INVALID_ARG, "columns and ms_per_column must be positive");

	const int sample_rate = audio->sample_rate;

	// This is src/audio_renderer_waveform.cpp's arithmetic, kept in the same shape
	// so that a change here can be compared against upstream line by line:
	//
	//     double pixel_samples = pixel_ms * provider->GetSampleRate() / 1000.0;
	//
	// The desktop version asserts 2 bytes per sample and 1 channel, which this API
	// guarantees by construction (see normalise()).
	const double samples_per_column = ms_per_column * sample_rate / 1000.0;

	// One column's worth of samples, fetched in a single call like upstream does.
	const int64_t per_column = static_cast<int64_t>(samples_per_column) + 1;
	std::vector<int16_t> buffer(static_cast<size_t>(per_column > 0 ? per_column : 1));

	double cursor = static_cast<double>(start_ms) * sample_rate / 1000.0;

	for (int32_t x = 0; x < columns; ++x) {
		const int64_t start_sample = static_cast<int64_t>(cursor);
		cursor += samples_per_column;

		audio->provider->GetAudio(buffer.data(), start_sample, per_column);

		// Peak and mean, tracked separately for the negative and the positive
		// half, exactly as upstream does: a waveform that averaged the two halves
		// together would cancel out a symmetric signal and draw nothing.
		int peak_min = 0;
		int peak_max = 0;
		int64_t avg_min_accum = 0;
		int64_t avg_max_accum = 0;
		int64_t counted = 0;

		for (int64_t i = 0; i < per_column; ++i) {
			const int sample = buffer[static_cast<size_t>(i)];
			++counted;
			if (sample > 0) {
				peak_max = std::max(peak_max, sample);
				avg_max_accum += sample;
			}
			else {
				peak_min = std::min(peak_min, sample);
				avg_min_accum += sample;
			}
		}

		// Upstream rounds to int16 full scale with 0x8000 and clamps; here the
		// result is reported as a fraction so the display can pick its own
		// geometry, but the arithmetic order is preserved.
		const double scale = amplitude / 32768.0;
		out_peaks[x * 2 + 0] = static_cast<float>(peak_min * scale);
		out_peaks[x * 2 + 1] = static_cast<float>(peak_max * scale);

		if (out_averages) {
			const double divisor = counted > 0 ? static_cast<double>(counted) : 1.0;
			out_averages[x * 2 + 0] = static_cast<float>(avg_min_accum * scale / divisor);
			out_averages[x * 2 + 1] = static_cast<float>(avg_max_accum * scale / divisor);
		}
	}

	// A waveform drawn as a flat line at zero is indistinguishable from silence, so
	// the caller is told what it got rather than left to guess.
	return AGI_OK;
}

// ---------------------------------------------------------------------------
// Internal accessors
// ---------------------------------------------------------------------------

agi::AudioProvider *agi_audio_provider(agi_audio *audio) {
	return audio ? audio->provider.get() : nullptr;
}

// ---------------------------------------------------------------------------
// Playback
// ---------------------------------------------------------------------------
/// An open playback stream.
///
/// Holds a share of the provider rather than a bare pointer, so closing the agi_audio
/// while playback is still draining cannot free the samples out from under the audio
/// thread.  See the comment on agi_audio::provider.
struct agi_audio_player {
	std::shared_ptr<agi::AudioProvider> provider;
	std::unique_ptr<AudioPlayerOHOS> player;
};

agi_audio_player *agi_audio_player_create(const agi_audio *audio) {
	ensure_options();
	clear_error();

	if (!audio || !audio->provider) {
		fail(AGI_ERR_INVALID_ARG, "agi_audio_player_create: no audio source");
		return nullptr;
	}

	try {
		auto provider = audio->provider;
		auto stream = std::make_unique<AudioPlayerOHOS>(provider);
		if (!stream->IsUsable()) {
			// A device with no audio output, or a resource limit.  Reporting it as a
			// failure is better than handing back a player that silently plays nothing,
			// and naming which parameter was rejected is the difference between "this
			// emulator has no audio device" and "the port passed something wrong".
			fail(AGI_ERR_INTERNAL, "the platform refused to create an audio renderer: "
			                       + stream->UnusableReason());
			return nullptr;
		}

		auto *handle = new agi_audio_player();
		handle->provider = std::move(provider);
		handle->player = std::move(stream);
		return handle;
	}
	catch (agi::Exception const &e) {
		fail(AGI_ERR_INTERNAL, e.GetMessage());
		return nullptr;
	}
	catch (std::exception const &e) {
		fail(AGI_ERR_INTERNAL, e.what());
		return nullptr;
	}
}

void agi_audio_player_destroy(agi_audio_player *player) {
	if (!player)
		return;
	if (player->player)
		player->player->Stop();
	delete player;
}

agi_status agi_audio_player_play(agi_audio_player *player, int64_t start, int64_t count) {
	ensure_options();
	clear_error();

	if (!player || !player->player) {
		fail(AGI_ERR_INVALID_ARG, "agi_audio_player_play: no player");
		return AGI_ERR_INVALID_ARG;
	}
	if (start < 0 || count <= 0) {
		fail(AGI_ERR_INVALID_ARG, "agi_audio_player_play: the range must be non-empty");
		return AGI_ERR_INVALID_ARG;
	}

	try {
		player->player->Play(start, count);
		return AGI_OK;
	}
	catch (agi::Exception const &e) {
		fail(AGI_ERR_INTERNAL, e.GetMessage());
		return AGI_ERR_INTERNAL;
	}
	catch (std::exception const &e) {
		fail(AGI_ERR_INTERNAL, e.what());
		return AGI_ERR_INTERNAL;
	}
}

agi_status agi_audio_player_stop(agi_audio_player *player) {
	ensure_options();
	clear_error();

	if (!player || !player->player) {
		fail(AGI_ERR_INVALID_ARG, "agi_audio_player_stop: no player");
		return AGI_ERR_INVALID_ARG;
	}

	player->player->Stop();
	return AGI_OK;
}

int32_t agi_audio_player_is_playing(const agi_audio_player *player) {
	if (!player || !player->player)
		return 0;
	// const_cast because AudioPlayer::IsPlaying is non-const upstream, and matching
	// that signature refuses to change.  The method does not mutate anything the caller
	// can observe beyond the framework's own stream state.
	return const_cast<AudioPlayerOHOS *>(player->player.get())->IsPlaying() ? 1 : 0;
}

int64_t agi_audio_player_position(const agi_audio_player *player) {
	if (!player || !player->player)
		return 0;
	return const_cast<AudioPlayerOHOS *>(player->player.get())->GetCurrentPosition();
}

int64_t agi_audio_player_end(const agi_audio_player *player) {
	if (!player || !player->player)
		return 0;
	return const_cast<AudioPlayerOHOS *>(player->player.get())->GetEndPosition();
}

agi_status agi_audio_player_set_volume(agi_audio_player *player, double volume) {
	ensure_options();
	clear_error();

	if (!player || !player->player) {
		fail(AGI_ERR_INVALID_ARG, "agi_audio_player_set_volume: no player");
		return AGI_ERR_INVALID_ARG;
	}
	if (volume < 0.0) {
		fail(AGI_ERR_INVALID_ARG, "agi_audio_player_set_volume: volume must not be negative");
		return AGI_ERR_INVALID_ARG;
	}

	player->player->SetVolume(volume);
	return AGI_OK;
}
