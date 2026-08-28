#include "workers/asr/audio_spectrum.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <numbers>

namespace {

constexpr float kSampleRate = 16000.0F;

oceanscribe::protocol::AudioSpectrum AnalyzeTone(float frequency) {
    std::array<float, 1024> samples{};
    for (std::size_t index = 0; index < samples.size(); ++index) {
        samples[index] = 0.20F * std::sin(
            2.0F * std::numbers::pi_v<float> * frequency *
            static_cast<float>(index) / kSampleRate);
    }
    return oceanscribe::asr::AnalyzeSpectrum(samples, kSampleRate);
}

std::size_t StrongestBand(const oceanscribe::protocol::AudioSpectrum& bands) {
    return static_cast<std::size_t>(
        std::distance(bands.begin(), std::max_element(bands.begin(), bands.end())));
}

} // namespace

int main() {
    const std::array<float, 1024> silence{};
    const auto silent_bands = oceanscribe::asr::AnalyzeSpectrum(silence, kSampleRate);
    assert(std::all_of(silent_bands.begin(), silent_bands.end(),
        [](float value) { return value == 0.0F; }));

    const auto low = AnalyzeTone(200.0F);
    assert(StrongestBand(low) == 2);
    assert(low[2] > 0.5F);

    const auto speech_mid = AnalyzeTone(1200.0F);
    assert(StrongestBand(speech_mid) == 6);
    assert(speech_mid[6] > 0.5F);

    const auto high = AnalyzeTone(5000.0F);
    assert(StrongestBand(high) == 9);
    assert(high[9] > 0.5F);
}
