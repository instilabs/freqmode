// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace fm {
inline constexpr double pi = 3.14159265358979323846;
inline constexpr double tau = 2.0 * pi;
inline constexpr float gain = 0.18f;
inline constexpr float sustain = 0.35f;
inline constexpr float maxIndex = 8.0f;
inline constexpr int maxOrder = 20;
struct Ratio { const char* label; double value; };
inline constexpr std::array<Ratio, 11> ratios {{{"1:4", 0.25}, {"1:2", 0.5}, {"2:3", 2.0 / 3.0},
    {"1:1", 1.0}, {"3:2", 1.5}, {"2:1", 2.0}, {"5:2", 2.5}, {"3:1", 3.0}, {"4:1", 4.0},
    {"5:1", 5.0}, {"8:1", 8.0}}};
inline constexpr int defaultRatio = 5;
inline double midiHz(int note) { return 440.0 * std::exp2((note - 69) / 12.0); }

// J_n(x) for the editor's bounded range (|n| <= 20, 0 <= x <= 8).
// Recurrence between terms of the power series, avoiding platform library differences.
inline double bessel(int n, double x) {
    const auto order = std::abs(n);
    const auto half = x * 0.5;
    double term = 1.0;
    for (int k = 1; k <= order; ++k) term *= half / k;
    auto sum = term;
    for (int k = 1; k <= 35; ++k) {
        term *= -half * half / (k * (k + order));
        sum += term;
        if (std::abs(term) < 1.0e-16) break;
    }
    return n < 0 && (order % 2 != 0) ? -sum : sum;
}

struct Partial { double hz = 0.0; double coefficient = 0.0; };
struct Partials {
    std::array<Partial, 2 * maxOrder + 1> lines {};
    std::size_t count = 0;
};
// For a zero-phase sine carrier, negative frequencies fold with a sign flip.
// Sum overlapping predictions before taking magnitudes, and omit identically-zero DC.
inline Partials sidebands(double carrier, double ratio, double index) {
    Partials result;
    for (int order = -maxOrder; order <= maxOrder; ++order) {
        const auto signedHz = carrier + order * carrier * ratio;
        if (std::abs(signedHz) < 1.0e-7) continue;
        const auto hz = std::abs(signedHz);
        const auto signedMagnitude = (signedHz < 0.0 ? -1.0 : 1.0) * bessel(order, index);
        auto found = std::size_t {0};
        while (found < result.count && std::abs(result.lines[found].hz - hz) > 1.0e-7) ++found;
        if (found == result.count) result.lines[result.count++] = {hz, signedMagnitude};
        else result.lines[found].coefficient += signedMagnitude;
    }
    return result;
}

struct Settings { double ratio = 2.0; float index = 1.2f, attackMs = 12.0f, decayMs = 350.0f; bool hold = true; };
class Oscillator {
public:
    void start(double frequency, float velocity, double rate, Settings initial) {
        sampleRate = rate;
        step = tau * frequency / rate;
        smoothing = 1.0 - std::exp(-1.0 / (0.015 * rate));
        carrierPhase = modPhase = 0.0;
        smoothRatio = initial.ratio;
        smoothIndex = initial.index;
        target = initial;
        level = std::clamp(velocity, 0.0f, 1.0f) * gain;
        age = releaseAge = 0.0;
        releasing = false;
        active = true;
    }
    void set(Settings settings) { target = settings; }
    void release() {
        if (releasing || ! active) return;
        releasedAtLevel = std::min(age / 0.006, 1.0);
        releasing = true;
    }
    bool isActive() const { return active; }
    float next() {
        if (! active) return 0.0f;
        const auto dt = 1.0 / sampleRate;
        const auto attack = std::max(0.001, target.attackMs * 0.001);
        const auto decay = std::max(0.001, target.decayMs * 0.001);
        const auto modulation = target.hold ? 1.0 : (age < attack ? age / attack
            : 1.0 - (1.0 - sustain) * std::clamp((age - attack) / decay, 0.0, 1.0));
        const auto amp = releasing ? releasedAtLevel * std::max(1.0 - releaseAge / 0.1, 0.0)
                                   : std::min(age / 0.006, 1.0);
        smoothRatio += (target.ratio - smoothRatio) * smoothing;
        smoothIndex += (target.index - smoothIndex) * smoothing;
        const auto sample = static_cast<float>(level * amp * std::sin(carrierPhase + modulation * smoothIndex * std::sin(modPhase)));
        carrierPhase = wrap(carrierPhase + step);
        modPhase = wrap(modPhase + step * smoothRatio);
        age += dt;
        if (releasing) {
            releaseAge += dt;
            if (releaseAge >= 0.1) active = false;
        }
        return sample;
    }
private:
    static double wrap(double phase) { return phase < tau ? phase : phase - tau * std::floor(phase / tau); }
    Settings target;
    double sampleRate = 44100.0, step = 0.0, smoothing = 1.0;
    double carrierPhase = 0.0, modPhase = 0.0, smoothRatio = 2.0, smoothIndex = 0.0;
    double age = 0.0, releaseAge = 0.0, releasedAtLevel = 0.0;
    float level = 0.0f;
    bool active = false, releasing = false;
};
} // namespace fm
