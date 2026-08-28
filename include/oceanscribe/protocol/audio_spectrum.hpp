#pragma once

#include <array>
#include <cstddef>

namespace oceanscribe::protocol {

inline constexpr std::size_t kAudioSpectrumBandCount = 11;
using AudioSpectrum = std::array<float, kAudioSpectrumBandCount>;

} // namespace oceanscribe::protocol
