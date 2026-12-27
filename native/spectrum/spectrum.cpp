// Frequency-power spectra, ported from Aegisub's `AudioSpectrumRenderer`.
//
// ## What was taken and what was not
//
// Upstream's `src/audio_renderer_spectrum.cpp` splits cleanly in two:
//
//   * the **cache and derivation** -- which audio window a visual column covers, how it is
//     transformed, and how the magnitudes are scaled.  Platform-independent, and the part that
//     is easy to get subtly wrong;
//   * the **drawing** -- `Render(wxBitmap&, ...)` and `RenderBlank(wxDC&, ...)`.  wxWidgets, and
//     that half is not ported because the desktop GUI never is.
//
// So the derivation is reproduced here faithfully and the drawing is not attempted: the port has
// its own GL context (`agi_wave_render_ohos.cpp`) and its own UI, and a spectrum renderer that
// painted into a `wxBitmap` would have nothing to paint into.
//
// ## The derivation, and why the scaling looks the way it does
//
// `FillBlock` in the original, with the non-FFTW branch taken:
//
//     FFT of `2 << derivation_size` samples
//     magnitude = log10(sqrt(re^2 + im^2) * scale_factor + 1)
//     scale_factor = scale_fix * 9 / sqrt(2 * (2 << derivation_size))
//     scale_fix = 1 / sqrt(1 << (derivation_size - derivation_size_user))
//
// Every constant there is load-bearing and none is guessed:
//
//   * the `9` and the `+1` are upstream's own choice.  Their comment reads "With x in range
//     [0;1], log10(x*9+1) will also be in range [0;1]" -- which describes the **input** range,
//     not a guarantee about the output.  The `9` is an empirical boost, so a full-scale sine
//     legitimately exceeds 1 (measured: 1.863 for a 512-sample window).  Worth stating plainly
//     because the comment reads like a bound, and an earlier version of the checks asserted it
//     as one and was wrong;
//   * `sqrt(...)` of the transform length is the unnormalised-DFT compensation.  The transform
//     used here does not divide by N, so without this the display would depend on the FFT size;
//   * `scale_fix` keeps the display independent of the *sampling rate*, by accounting for a
//     derivation size that differs from the one the user asked for.
//
// The magnitudes are kept as a `float` per bin and only the lower half is produced: the input is
// real, so the spectrum is symmetric about the Nyquist bin and the upper half carries no
// information.

#include "agi_internal.h"

#include "agi_core_c_api.h"
#include "fft.h"

#include <cmath>
#include <cstring>
#include <vector>

namespace {

/// The FFT size used when the caller does not say otherwise.
///
/// Upstream's default derivation size is 8, which means a transform of `2 << 8` = 512 samples.
/// Keeping the same default matters: it sets both the frequency resolution and the amount of
/// audio each column averages, so a different default would produce a visibly different picture
/// from the desktop for the same file.
constexpr int32_t kDefaultDerivationSize = 8;

/// Upper bound on bins, so a hostile derivation size cannot ask for an unbounded allocation.
/// Upstream renders at most a few hundred columns and never needs more than this.
constexpr int32_t kMaxBins = 4096;

} // namespace

/// Compute the spectrum of one block of samples.
///
/// `samples` is mono, `count` samples long, and `count` must be a power of two.  `out` receives
/// `count / 2` magnitudes in 0..1 (roughly), lowest frequency first.
///
/// Returns the number of magnitudes written, or -1 on a bad argument.
int32_t agi_spectrum_magnitudes(const float *samples, int32_t count, float *out, int32_t capacity) {
	if (!samples || !out || count <= 0) {
		return -1;
	}
	// The transform requires a power of two, and it is a precondition rather than something to
	// round up here: silently changing the caller's window length would change the frequency
	// resolution without saying so.
	if ((count & (count - 1)) != 0) {
		return -1;
	}
	const int32_t bins = count / 2;
	if (bins > capacity || bins > kMaxBins) {
		return -1;
	}

	// Three buffers of `count` floats laid out end to end, which is how the original sizes its
	// scratch as well.
	std::vector<float> scratch(static_cast<size_t>(count) * 3, 0.0f);
	float *input = scratch.data();
	float *real = scratch.data() + count;
	float *imag = scratch.data() + count * 2;

	std::memcpy(input, samples, static_cast<size_t>(count) * sizeof(float));

	FFT fft;
	fft.Transform(static_cast<size_t>(count), input, real, imag);

	// Upstream's scaling, with `derivation_size_user` equal to `derivation_size` -- this entry
	// point has no user-facing resolution setting, so `scale_fix` is 1 and is left out rather
	// than written as a division by one.
	const float scale_factor = 9.0f / std::sqrt(2.0f * static_cast<float>(count));

	for (int32_t i = 0; i < bins; ++i) {
		const float magnitude = std::sqrt(real[i] * real[i] + imag[i] * imag[i]);
		out[i] = std::log10(magnitude * scale_factor + 1.0f);
	}
	return bins;
}

/// The number of magnitudes a derivation size produces, so a caller can size its buffer.
int32_t agi_spectrum_bin_count(int32_t derivation_size) {
	if (derivation_size < 1 || derivation_size > 12) {
		return -1;
	}
	return 1 << derivation_size;
}

/// The default derivation size, so the caller and this file cannot disagree about it.
int32_t agi_spectrum_default_derivation_size() {
	return kDefaultDerivationSize;
}
