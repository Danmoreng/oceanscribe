#include "audio_spectrum.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>

namespace oceanscribe::asr {

namespace {

constexpr std::size_t kWindowSize = 1024;
constexpr std::array<float, protocol::kAudioSpectrumBandCount + 1> kBandEdgesHz{
    60.0F, 100.0F, 160.0F, 250.0F, 400.0F, 630.0F,
    1000.0F, 1600.0F, 2500.0F, 4000.0F, 6000.0F, 7800.0F,
};

void FftInPlace(std::array<std::complex<float>, kWindowSize>& values) {
    std::size_t reversed = 0;
    for (std::size_t index = 1; index < values.size(); ++index) {
        std::size_t bit = values.size() >> 1;
        while ((reversed & bit) != 0U) {
            reversed ^= bit;
            bit >>= 1;
        }
        reversed ^= bit;
        if (index < reversed) std::swap(values[index], values[reversed]);
    }
    for (std::size_t block_size = 2; block_size <= values.size(); block_size <<= 1) {
        const float angle = -2.0F * std::numbers::pi_v<float> /
            static_cast<float>(block_size);
        const std::complex<float> step(std::cos(angle), std::sin(angle));
        for (std::size_t start = 0; start < values.size(); start += block_size) {
            std::complex<float> factor(1.0F, 0.0F);
            const std::size_t half = block_size / 2;
            for (std::size_t offset = 0; offset < half; ++offset) {
                const std::complex<float> even = values[start + offset];
                const std::complex<float> odd = factor * values[start + offset + half];
                values[start + offset] = even + odd;
                values[start + offset + half] = even - odd;
                factor *= step;
            }
        }
    }
}

} // namespace

protocol::AudioSpectrum AnalyzeSpectrum(std::span<const float> samples, float sample_rate) {
    protocol::AudioSpectrum bands{};
    if (sample_rate <= 0.0F || samples.size() < 64) return bands;
    if (samples.size() > kWindowSize) samples = samples.last(kWindowSize);

    std::array<std::complex<float>, kWindowSize> spectrum{};
    double mean_sum = 0.0;
    for (const float sample : samples) mean_sum += sample;
    const float mean = static_cast<float>(mean_sum / static_cast<double>(samples.size()));
    const std::size_t padding = kWindowSize - samples.size();
    float window_sum = 0.0F;
    for (std::size_t index = 0; index < samples.size(); ++index) {
        const float window = 0.5F * (1.0F - std::cos(
            2.0F * std::numbers::pi_v<float> * static_cast<float>(index) /
            static_cast<float>(samples.size() - 1)));
        spectrum[padding + index] = std::complex<float>((samples[index] - mean) * window, 0.0F);
        window_sum += window;
    }
    FftInPlace(spectrum);

    const float bin_hz = sample_rate / static_cast<float>(kWindowSize);
    const float nyquist = sample_rate * 0.5F;
    for (std::size_t band = 0; band < bands.size(); ++band) {
        if (kBandEdgesHz[band] >= nyquist) break;
        const std::size_t first_bin = std::max<std::size_t>(
            1, static_cast<std::size_t>(std::ceil(kBandEdgesHz[band] / bin_hz)));
        const std::size_t last_bin = std::min<std::size_t>(
            kWindowSize / 2 - 1,
            static_cast<std::size_t>(std::floor(
                std::min(kBandEdgesHz[band + 1], nyquist) / bin_hz)));
        if (last_bin < first_bin) continue;
        double power_sum = 0.0;
        for (std::size_t bin = first_bin; bin <= last_bin; ++bin) {
            power_sum += std::norm(spectrum[bin]);
        }
        const float mean_power = static_cast<float>(
            power_sum / static_cast<double>(last_bin - first_bin + 1));
        const float amplitude = window_sum > 0.0F
            ? 2.0F * std::sqrt(mean_power) / window_sum : 0.0F;
        const float decibels = 20.0F * std::log10(std::max(amplitude, 0.000001F));
        const float normalized = std::clamp((decibels + 65.0F) / 55.0F, 0.0F, 1.0F);
        bands[band] = normalized < 0.035F ? 0.0F : normalized;
    }
    return bands;
}

} // namespace oceanscribe::asr
