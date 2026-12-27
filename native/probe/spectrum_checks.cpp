// Checks for the spectrum derivation.
//
// ## Why these assert on a known frequency
//
// An FFT that is subtly wrong still produces something that looks like a spectrum: peaks in
// plausible places, a plausible shape, nothing obviously broken.  A picture cannot tell a correct
// transform from a nearly-correct one, so the picture is not the evidence -- a **known input with
// a known answer** is.
//
// So the backbone of this file is: synthesise a sine at a frequency that lands exactly on one
// FFT bin, transform it, and require the largest magnitude to be in that bin and nowhere else.
// A transform with a bad twiddle factor, a wrong bit-reversal or a missing compensation still
// produces a peak, but not in the right place, and that is checkable.
//
// The scaling is checked separately, against the property upstream states for it: the magnitudes
// are meant to come out in 0..1 so a renderer can use them directly.

#include "../api/agi_core_c_api.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, std::string const &what) {
	std::printf("[ %s ] %s\n", ok ? "ok" : "FAIL", what.c_str());
	if (!ok)
		++failures;
}

void note(std::string const &text) {
	std::printf("      %s\n", text.c_str());
}

/// A sine at exactly `bin` cycles per window, which is the only case whose spectrum is a single
/// non-zero bin.
///
/// Any other frequency spreads across the window (spectral leakage), which is real and correct
/// but useless as an exact assertion.  Choosing an exact bin is what makes the expected answer a
/// single number rather than a shape.
std::vector<float> sine_on_bin(int32_t count, int32_t bin) {
	std::vector<float> samples(static_cast<size_t>(count));
	for (int32_t i = 0; i < count; ++i) {
		samples[static_cast<size_t>(i)] =
			std::sin(2.0f * 3.14159265358979f * static_cast<float>(bin) * i / count);
	}
	return samples;
}

int32_t index_of_largest(const std::vector<float> &values) {
	int32_t best = 0;
	for (size_t i = 1; i < values.size(); ++i) {
		if (values[i] > values[static_cast<size_t>(best)])
			best = static_cast<int32_t>(i);
	}
	return best;
}

} // namespace

/// Run the spectrum checks.  Returns the number of failures.
int run_spectrum_checks() {
	std::printf("-- spectrum --\n");

	const int32_t bins = agi_spectrum_bin_count(agi_spectrum_default_derivation_size());
	check(bins > 0, "a derivation size reports how many bins it produces");
	note("derivation size " + std::to_string(agi_spectrum_default_derivation_size())
	     + " -> " + std::to_string(bins) + " bins");

	// The default must match what upstream uses, because it sets both the frequency resolution and
	// how much audio each column averages -- a different default would draw a visibly different
	// picture from the desktop for the same file.
	check(agi_spectrum_default_derivation_size() == 8,
	      "the default derivation size matches the desktop's");

	const int32_t count = bins * 2;   // the FFT window is twice the number of bins

	// -----------------------------------------------------------------------
	// 1. A known frequency lands in a known bin
	// -----------------------------------------------------------------------
	{
		bool every_bin_lands = true;
		// Spread across the range rather than one value: a wrong bit-reversal or a bad twiddle
		// factor can happen to be right for bin 1 and wrong further up.
		for (int32_t wanted : {1, 2, 5, 17, 64, 200}) {
			if (wanted >= bins)
				continue;

			const std::vector<float> samples = sine_on_bin(count, wanted);
			std::vector<float> magnitudes(static_cast<size_t>(bins), 0.0f);
			const int32_t written = agi_spectrum_magnitudes(samples.data(), count,
			                                                magnitudes.data(), bins);
			if (written != bins) {
				check(false, "the transform reports the expected bin count");
				every_bin_lands = false;
				break;
			}

			const int32_t found = index_of_largest(magnitudes);
			if (found != wanted) {
				note("  a sine on bin " + std::to_string(wanted) + " peaked at "
				     + std::to_string(found));
				every_bin_lands = false;
			}

			// A single-bin sine must be *dominated* by that bin, not merely centred on it: if the
			// peak is right but the rest of the spectrum is comparable, the transform is spreading
			// energy it should not.
			float second = 0.0f;
			for (int32_t i = 0; i < bins; ++i) {
				if (i != wanted && magnitudes[static_cast<size_t>(i)] > second)
					second = magnitudes[static_cast<size_t>(i)];
			}
			if (magnitudes[static_cast<size_t>(wanted)] < second * 4.0f) {
				note("  bin " + std::to_string(wanted) + " is only "
				     + std::to_string(magnitudes[static_cast<size_t>(wanted)] / (second + 1e-9f))
				     + "x the next largest -- energy is leaking");
				every_bin_lands = false;
			}
		}
		check(every_bin_lands,
		      "a sine on a known bin peaks on that bin and dominates the rest");
	}

	// -----------------------------------------------------------------------
	// 2. The scaling is the desktop's, exactly
	// -----------------------------------------------------------------------
	{
		const int32_t on_bin = 16;
		const std::vector<float> samples = sine_on_bin(count, on_bin);
		std::vector<float> magnitudes(static_cast<size_t>(bins), 0.0f);
		agi_spectrum_magnitudes(samples.data(), count, magnitudes.data(), bins);

		float largest = 0.0f;
		for (float value : magnitudes) {
			if (value > largest)
				largest = value;
		}
		note("largest magnitude for a full-scale sine: " + std::to_string(largest));

		// The expectation is *computed from upstream's own formula*, not guessed from a range.
		//
		// A full-scale sine on an exact bin transforms to a single pair of non-zero bins, each of
		// magnitude N/2.  So:
		//
		//     |X| = N/2
		//     scale_factor = 9 / sqrt(2 * N)
		//     magnitude = log10(|X| * scale_factor + 1)
		//
		// Writing the arithmetic out rather than asserting "it looks about right" is the whole
		// point here: an earlier version of this check asserted the result would be in 0..1,
		// from a reading of upstream's comment, and that was simply wrong -- the comment describes
		// the *input* range, and the `9` is an empirical boost, so a full-scale sine legitimately
		// exceeds 1 (measured 1.863).  A scaling that had been silently altered would have
		// *passed* that wrong assertion while failing this one.
		const float expected = std::log10((static_cast<float>(count) / 2.0f)
		                                  * (9.0f / std::sqrt(2.0f * static_cast<float>(count)))
		                                  + 1.0f);
		note("expected from upstream's formula: " + std::to_string(expected));
		check(std::fabs(largest - expected) < 0.01f,
		      "a full-scale sine scales exactly as the desktop's formula says");

		// The magnitudes are a logarithmic scale, so they must be non-negative: log10 of something
		// below 1 is negative, and the `+1` inside is what prevents that.  A renderer drawing
		// negative heights is a real failure mode, and it is invisible in a plot.
		bool all_non_negative = true;
		for (float value : magnitudes) {
			if (value < 0.0f)
				all_non_negative = false;
		}
		check(all_non_negative, "no magnitude is negative, so a renderer's heights are valid");
	}

	// -----------------------------------------------------------------------
	// 3. Silence, and a signal that is not silence
	// -----------------------------------------------------------------------
	{
		std::vector<float> silence(static_cast<size_t>(count), 0.0f);
		std::vector<float> magnitudes(static_cast<size_t>(bins), 0.0f);
		agi_spectrum_magnitudes(silence.data(), count, magnitudes.data(), bins);

		float largest = 0.0f;
		for (float value : magnitudes) {
			if (value > largest)
				largest = value;
		}
		// Silence must map to ~0 rather than to a floor, or a silent passage would draw as noise.
		check(largest < 0.01f, "silence produces magnitudes of essentially zero");
	}

	// -----------------------------------------------------------------------
	// 4. Bad arguments are refused rather than computed anyway
	// -----------------------------------------------------------------------
	{
		std::vector<float> samples = sine_on_bin(count, 4);
		std::vector<float> magnitudes(static_cast<size_t>(bins), 0.0f);

		check(agi_spectrum_magnitudes(nullptr, count, magnitudes.data(), bins) < 0,
		      "a null sample buffer is refused");
		check(agi_spectrum_magnitudes(samples.data(), count, nullptr, bins) < 0,
		      "a null output buffer is refused");
		check(agi_spectrum_magnitudes(samples.data(), count, magnitudes.data(), bins / 2) < 0,
		      "an output buffer too small for the bins is refused");

		// Not a power of two: the transform cannot do it, and rounding the caller's window length
		// silently would change the frequency resolution without saying so.
		check(agi_spectrum_magnitudes(samples.data(), count - 1, magnitudes.data(), bins) < 0,
		      "a window length that is not a power of two is refused");
		check(agi_spectrum_magnitudes(samples.data(), 0, magnitudes.data(), bins) < 0,
		      "a zero-length window is refused");

		check(agi_spectrum_bin_count(0) < 0, "a zero derivation size is refused");
		check(agi_spectrum_bin_count(-3) < 0, "a negative derivation size is refused");
		check(agi_spectrum_bin_count(99) < 0, "an absurd derivation size is refused");
	}

	std::printf("spectrum checks: %d failed\n", failures);
	return failures;
}
