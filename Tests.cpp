// SPDX-License-Identifier: AGPL-3.0-only
#include "FM.h"
#include <cstdlib>
#include <iostream>
#include <vector>

static void near(double actual, double expected, double tolerance, const char* description) {
    if (! std::isfinite(actual) || std::abs(actual - expected) > tolerance) {
        std::cerr << description << ": got " << actual << ", expected " << expected << '\n';
        std::exit(1);
    }
}
static double partial(const fm::Partials& spectrum, double hz) {
    for (std::size_t i = 0; i < spectrum.count; ++i)
        if (std::abs(spectrum.lines[i].hz - hz) < 1e-7) return spectrum.lines[i].coefficient;
    return 0.0;
}
static double measure(const std::vector<float>& buffer, double rate, double hz) {
    double s = 0.0, c = 0.0;
    for (std::size_t i = 0; i < buffer.size(); ++i) {
        const auto phase = fm::tau * hz * static_cast<double>(i) / rate;
        s += std::sin(phase) * buffer[i]; c += std::cos(phase) * buffer[i];
    }
    return std::hypot(s, c) * 2.0 / static_cast<double>(buffer.size());
}
int main() {
    near(fm::midiHz(69), 440.0, 1e-12, "A4 note");
    near(fm::bessel(0, 0), 1, 1e-12, "zero index carrier");
    near(fm::bessel(1, 0), 0, 1e-12, "zero index sideband");
    near(fm::bessel(0, 2.404825557695773), 0, 1e-12, "first carrier null");
    near(fm::bessel(1, 1), 0.44005058574493, 1e-12, "J1 fixture");
    near(fm::bessel(-3, 1), -0.0195633539826684, 1e-12, "negative odd order");
    near(fm::bessel(0, 8), 0.171650807137554, 1e-12, "upper-bound fixture");
    const auto collision = fm::sidebands(440, 1.0, 1.0);
    near(partial(collision, 440), fm::bessel(0, 1) - fm::bessel(2, 1), 1e-12, "folded overlap");
    near(partial(collision, 0), 0, 1e-12, "zero DC");
    for (const auto rate : { 44100, 48000, 96000 }) {
        fm::Oscillator oscillator;
        constexpr double peak = 2.404825557695773 / fm::sustain;
        constexpr float velocity = 0.8f;
        fm::Settings settings { 1.5, static_cast<float>(peak), 1.0f, 10.0f, false };
        oscillator.start(440, velocity, rate, settings);
        for (int i = 0; i < rate / 5; ++i) oscillator.next();
        std::vector<float> rendered(static_cast<std::size_t>(rate));
        for (auto& sample : rendered) sample = oscillator.next();
        const auto predicted = fm::sidebands(440, settings.ratio, peak * fm::sustain);
        for (const auto hz : { 220.0, 440.0, 880.0, 1100.0, 1760.0 }) {
            const auto expected = std::abs(partial(predicted, hz)) * fm::gain * velocity;
            near(measure(rendered, rate, hz), expected, 1e-6, "rendered partial amplitude");
        }
        oscillator.release();
        for (int i = 0; i <= rate / 10 + 1; ++i) oscillator.next();
        near(oscillator.next(), 0.0, 1e-12, "release reaches silence");
        near(oscillator.isActive() ? 1.0 : 0.0, 0.0, 0.0, "release closes voice");
    }
    std::cout << "FM tests passed at 44.1, 48 and 96 kHz\n";
}
