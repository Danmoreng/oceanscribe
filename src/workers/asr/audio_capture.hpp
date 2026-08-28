#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <miniaudio.h>

#include "oceanscribe/protocol/audio_spectrum.hpp"

namespace oceanscribe::asr {

class AudioRingBuffer {
public:
    explicit AudioRingBuffer(std::size_t capacity_samples);

    std::size_t push(const float* samples, std::size_t count);
    std::size_t pop(float* destination, std::size_t count);
    void clear();
    [[nodiscard]] std::size_t available() const;
    [[nodiscard]] std::size_t dropped_samples() const { return dropped_samples_.load(); }

private:
    std::vector<float> data_;
    const std::size_t capacity_;
    std::atomic<std::size_t> read_index_{0};
    std::atomic<std::size_t> write_index_{0};
    std::atomic<std::size_t> dropped_samples_{0};
};

class AudioCapture {
public:
    explicit AudioCapture(AudioRingBuffer& ring) : ring_(ring) {}
    ~AudioCapture();

    bool start(std::string& error);
    void stop();
    [[nodiscard]] bool running() const { return running_; }
    [[nodiscard]] float rms_level() const {
        return rms_level_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] float peak_level() const {
        return peak_level_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] protocol::AudioSpectrum spectrum_bands() const;

private:
    static void data_callback(
        ma_device* device,
        void* output,
        const void* input,
        ma_uint32 frame_count);

    AudioRingBuffer& ring_;
    ma_device device_{};
    bool initialized_ = false;
    std::atomic<bool> running_{false};
    std::atomic<float> rms_level_{0.0F};
    std::atomic<float> peak_level_{0.0F};
    static constexpr std::size_t kSpectrumWindowSize = 1024;
    std::array<std::atomic<float>, kSpectrumWindowSize> spectrum_samples_{};
    std::atomic<std::uint64_t> spectrum_write_count_{0};
};

} // namespace oceanscribe::asr
