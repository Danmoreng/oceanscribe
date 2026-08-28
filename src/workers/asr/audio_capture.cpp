#include "audio_capture.hpp"
#include "audio_spectrum.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace oceanscribe::asr {

AudioRingBuffer::AudioRingBuffer(std::size_t capacity_samples)
    : data_(capacity_samples + 1), capacity_(capacity_samples + 1) {}

std::size_t AudioRingBuffer::push(const float* samples, std::size_t count) {
    if (!samples || count == 0) {
        return 0;
    }

    std::size_t written = 0;
    auto write = write_index_.load(std::memory_order_relaxed);
    const auto read = read_index_.load(std::memory_order_acquire);
    while (written < count) {
        const auto next = (write + 1) % capacity_;
        if (next == read) {
            dropped_samples_.fetch_add(count - written, std::memory_order_relaxed);
            break;
        }
        data_[write] = samples[written++];
        write = next;
    }
    write_index_.store(write, std::memory_order_release);
    return written;
}

std::size_t AudioRingBuffer::pop(float* destination, std::size_t count) {
    if (!destination || count == 0) {
        return 0;
    }

    std::size_t read = read_index_.load(std::memory_order_relaxed);
    const auto write = write_index_.load(std::memory_order_acquire);
    std::size_t copied = 0;
    while (copied < count && read != write) {
        destination[copied++] = data_[read];
        read = (read + 1) % capacity_;
    }
    read_index_.store(read, std::memory_order_release);
    return copied;
}

void AudioRingBuffer::clear() {
    const auto write = write_index_.load(std::memory_order_acquire);
    read_index_.store(write, std::memory_order_release);
    dropped_samples_.store(0, std::memory_order_relaxed);
}

std::size_t AudioRingBuffer::available() const {
    const auto read = read_index_.load(std::memory_order_acquire);
    const auto write = write_index_.load(std::memory_order_acquire);
    return write >= read ? write - read : capacity_ - read + write;
}

AudioCapture::~AudioCapture() {
    stop();
}

bool AudioCapture::start(std::string& error) {
    if (running_) {
        return true;
    }

    rms_level_.store(0.0F, std::memory_order_relaxed);
    peak_level_.store(0.0F, std::memory_order_relaxed);
    spectrum_write_count_.store(0, std::memory_order_relaxed);
    for (auto& sample : spectrum_samples_) sample.store(0.0F, std::memory_order_relaxed);

    auto config = ma_device_config_init(ma_device_type_capture);
    config.capture.format = ma_format_f32;
    config.capture.channels = 1;
    config.sampleRate = 16000;
    config.dataCallback = &AudioCapture::data_callback;
    config.pUserData = this;

    const auto result = ma_device_init(nullptr, &config, &device_);
    if (result != MA_SUCCESS) {
        error = "No default capture device could be opened (miniaudio error " +
            std::to_string(result) + ")";
        return false;
    }
    initialized_ = true;

    const auto start_result = ma_device_start(&device_);
    if (start_result != MA_SUCCESS) {
        error = "Capture device could not be started (miniaudio error " +
            std::to_string(start_result) + ")";
        ma_device_uninit(&device_);
        initialized_ = false;
        return false;
    }
    running_ = true;
    return true;
}

void AudioCapture::stop() {
    running_ = false;
    if (!initialized_) {
        return;
    }
    ma_device_stop(&device_);
    ma_device_uninit(&device_);
    initialized_ = false;
    rms_level_.store(0.0F, std::memory_order_relaxed);
    peak_level_.store(0.0F, std::memory_order_relaxed);
    spectrum_write_count_.store(0, std::memory_order_relaxed);
}

protocol::AudioSpectrum AudioCapture::spectrum_bands() const {
    const std::uint64_t written = spectrum_write_count_.load(std::memory_order_acquire);
    const std::size_t available = static_cast<std::size_t>(
        std::min<std::uint64_t>(written, kSpectrumWindowSize));
    std::array<float, kSpectrumWindowSize> samples{};
    const std::uint64_t first = written - available;
    for (std::size_t index = 0; index < available; ++index) {
        samples[index] = spectrum_samples_[static_cast<std::size_t>(
            (first + index) % kSpectrumWindowSize)].load(std::memory_order_relaxed);
    }
    return AnalyzeSpectrum(std::span<const float>(samples.data(), available));
}

void AudioCapture::data_callback(
    ma_device* device,
    void*,
    const void* input,
    ma_uint32 frame_count) {
    auto* capture = static_cast<AudioCapture*>(device->pUserData);
    if (!capture || !input || !capture->running_) {
        return;
    }
    const auto* samples = static_cast<const float*>(input);
    double square_sum = 0.0;
    float peak = 0.0F;
    for (ma_uint32 index = 0; index < frame_count; ++index) {
        const float sample = samples[index];
        square_sum += static_cast<double>(sample) * static_cast<double>(sample);
        peak = std::max(peak, std::abs(sample));
    }
    const float rms = frame_count > 0
        ? static_cast<float>(std::sqrt(square_sum / static_cast<double>(frame_count)))
        : 0.0F;
    capture->rms_level_.store(std::clamp(rms, 0.0F, 1.0F), std::memory_order_relaxed);
    capture->peak_level_.store(std::clamp(peak, 0.0F, 1.0F), std::memory_order_relaxed);
    const std::uint64_t write = capture->spectrum_write_count_.load(std::memory_order_relaxed);
    for (ma_uint32 index = 0; index < frame_count; ++index) {
        capture->spectrum_samples_[static_cast<std::size_t>(
            (write + index) % kSpectrumWindowSize)].store(samples[index], std::memory_order_relaxed);
    }
    capture->spectrum_write_count_.store(write + frame_count, std::memory_order_release);
    capture->ring_.push(samples, frame_count);
}

} // namespace oceanscribe::asr
