#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

// Streaming Hann STFT. One 1024-sample window at a time; retain the strongest
// magnitude in each of 32 linear bands per 40 ms, never the full PCM.
class MediaSpectrum {
    static constexpr int N = 1024;
    static constexpr int Bands = 32;
    std::array<float, N> samples{}, real{}, imag{};
    std::array<uint8_t, Bands> row{};
    int used = 0;
    int64_t frames = 0, column = 0;

    struct Tables {
        float window[N], cosine[N / 2], sine[N / 2];
        int reversed[N]{};
        Tables() {
            for (int i = 0; i < N; ++i) {
                const double angle = 6.283185307179586 * i / N;
                window[i] = float(0.5 - 0.5 * std::cos(angle));
                if (i < N / 2) {
                    cosine[i] = float(std::cos(angle));
                    sine[i] = float(-std::sin(angle));
                }
                for (int bit = 1; bit < N; bit *= 2)
                    reversed[i] = 2 * reversed[i] + ((i & bit) != 0);
            }
        }
    };

    void transform(int rate) {
        static const Tables t;
        for (int i = 0; i < N; ++i) {
            real[t.reversed[i]] = samples[i] * t.window[i];
            imag[i] = 0;
        }
        for (int half = 1; half < N; half *= 2) {
            for (int base = 0; base < N; base += half * 2) {
                for (int j = 0; j < half; ++j) {
                    const int a = base + j, b = a + half, k = j * N / (half * 2);
                    const float x = real[b] * t.cosine[k] - imag[b] * t.sine[k];
                    const float y = real[b] * t.sine[k] + imag[b] * t.cosine[k];
                    real[b] = real[a] - x; imag[b] = imag[a] - y;
                    real[a] += x; imag[a] += y;
                }
            }
        }
        float power[Bands]{};
        for (int k = 1; k < N / 2; ++k) {
            const int band = k * rate / (N * 250);
            if (band >= Bands) break;
            power[band] = std::max(power[band], real[k] * real[k] + imag[k] * imag[k]);
        }
        for (int b = 0; b < Bands; ++b) {
            if (power[b] <= 0) continue;
            const float db = 10.f * std::log10(power[b] * (16.f / (N * N)));
            row[b] = std::max(row[b], uint8_t(std::clamp((db + 80.f) * 3.1875f, 0.f, 255.f)));
        }
    }

    void emit() {
        bytes.insert(bytes.end(), row.begin(), row.end());
        row.fill(0);
        ++column;
    }

public:
    std::vector<uint8_t> bytes; // drained into each step result
    // Represent delayed tracks with empty columns, not a buffer of silent PCM.
    void startAt(int64_t offset, int rate) {
        frames = offset;
        column = frames * 25 / rate;
        bytes.resize(static_cast<size_t>(column) * Bands);
    }
    void push(float value, int rate) {
        samples[used++] = value;
        ++frames;
        if (used == N) {
            transform(rate);
            std::copy_n(samples.begin() + N / 2, N / 2, samples.begin());
            used = N / 2;
        }
        if (frames * 25 >= (column + 1) * rate) {
            if (frames < N || rate < 16000) {
                std::fill(samples.begin() + used, samples.end(), 0.f);
                transform(rate);
            }
            emit();
        }
    }
    void finish(int rate) {
        if (frames > (column * rate + 24) / 25) {
            std::fill(samples.begin() + used, samples.end(), 0.f);
            transform(rate);
            emit();
        }
    }
};
