#pragma once

#include "oceanscribe/protocol/audio_spectrum.hpp"

#include <span>

namespace oceanscribe::asr {

[[nodiscard]] protocol::AudioSpectrum AnalyzeSpectrum(
    std::span<const float> samples,
    float sample_rate = 16000.0F);

} // namespace oceanscribe::asr
