#pragma once

#include "app/cleanup_mode.hpp"
#include "app/worker_process.hpp"
#include "oceanscribe/protocol/audio_spectrum.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>

namespace oceanscribe::app {

struct AppConfig {
    std::filesystem::path asr_worker;
    std::filesystem::path rewrite_worker;
    std::filesystem::path asr_model;
    std::filesystem::path rewrite_model;
    std::string language = "auto";
    CleanupMode cleanup_mode = CleanupMode::Off;
    bool asr_use_gpu = false;
    bool rewrite_use_gpu = false;
    std::chrono::milliseconds worker_ready_timeout = std::chrono::seconds(90);
    std::chrono::milliseconds final_cleanup_timeout = std::chrono::seconds(35);
};

enum class WorkerState {
    Stopped,
    Starting,
    Ready,
    Failed,
};

enum class DictationMode {
    Starting,
    Ready,
    StartingRecording,
    Recording,
    Finalizing,
    Complete,
    Cancelling,
    Error,
};

struct PipelineDebugSnapshot {
    std::uint64_t asr_event_count = 0;
    std::string asr_stage = "Waiting for Nemotron output";
    std::string nemotron_text;
    std::string rewrite_request_id;
    std::string rewrite_request_status = "No rewrite request yet";
    std::string rewrite_request_json;
    std::string rewrite_response_request_id;
    std::string rewrite_response_json;
    std::string rewrite_decision = "No rewrite response yet";
    std::string composed_text;
};

struct AppSnapshot {
    DictationMode mode = DictationMode::Starting;
    CleanupMode cleanup_mode = CleanupMode::Off;
    WorkerState asr_worker_state = WorkerState::Starting;
    WorkerState rewrite_worker_state = WorkerState::Stopped;
    bool rewrite_in_progress = false;
    bool insertion_confirmation_required = false;
    float audio_rms = 0.0F;
    float audio_peak = 0.0F;
    protocol::AudioSpectrum audio_bands{};
    std::string status = "Starting local speech recognition...";
    std::string live_text;
    std::string raw_final_text;
    std::string error;
    std::string asr_model_name;
    std::string rewrite_model_name;
    std::string language = "auto";
    bool asr_use_gpu = false;
    bool rewrite_use_gpu = false;
    std::optional<bool> requested_asr_use_gpu;
    std::optional<bool> requested_rewrite_use_gpu;
    std::string device_change_error;
    PipelineDebugSnapshot pipeline_debug;
};

class AppController {
public:
    AppController() = default;
    ~AppController();

    AppController(const AppController&) = delete;
    AppController& operator=(const AppController&) = delete;

    bool start(const AppConfig& config);
    void set_startup_error(std::string message);
    void toggle_recording();
    void cancel_recording();
    void set_language(std::string language);
    bool set_cleanup_mode(CleanupMode mode);
    bool set_asr_device(bool use_gpu);
    bool set_rewrite_device(bool use_gpu);
    void tick();
    [[nodiscard]] AppSnapshot snapshot() const;

private:
    struct ActiveRewrite {
        std::string id;
    };

    struct DeviceChange {
        bool requested_use_gpu = false;
        bool previous_use_gpu = false;
        bool rolling_back = false;
        std::string failure;
    };

    bool start_asr_worker(const AppConfig& config, std::string& error);
    bool start_rewrite_worker(const AppConfig& config, std::string& error);
    bool start_recording_locked(bool clear_transcript);
    bool stop_for_language_change_locked();
    void handle_asr_message(const nlohmann::json& message);
    void handle_rewrite_message(const nlohmann::json& message);
    void update_ready_state_locked();
    void handle_asr_start_failure_locked(std::string error);
    void handle_rewrite_start_failure_locked(std::string error);
    void queue_asr_rollback_locked(std::string error);
    void queue_rewrite_rollback_locked(std::string error);
    void refresh_transcript_locked();
    bool dispatch_final_cleanup_locked();
    void clear_active_rewrite_locked();
    void complete_with_raw_fallback_locked(std::string status, std::string error = {});
    void finish_dictation_locked();
    void set_error_locked(std::string message);
    std::string next_id_locked(const char* prefix);

    mutable std::mutex mutex_;
    AppSnapshot state_;
    WorkerProcess asr_;
    WorkerProcess rewrite_;
    AppConfig config_;
    std::string finished_asr_text_;
    std::string current_asr_hypothesis_;
    std::optional<ActiveRewrite> active_rewrite_;
    std::optional<DeviceChange> asr_device_change_;
    std::optional<DeviceChange> rewrite_device_change_;
    std::optional<std::chrono::steady_clock::time_point> asr_ready_deadline_;
    std::optional<std::chrono::steady_clock::time_point> rewrite_ready_deadline_;
    std::optional<std::chrono::steady_clock::time_point> final_cleanup_deadline_;
    std::uint64_t request_sequence_ = 0;
    bool asr_rollback_queued_ = false;
    bool rewrite_rollback_queued_ = false;
    bool language_restart_pending_ = false;
    std::string session_id_;
    std::string dictation_id_;
};

[[nodiscard]] bool CanCancel(const AppSnapshot& snapshot);
[[nodiscard]] bool CanSetLanguage(const AppSnapshot& snapshot);
[[nodiscard]] bool CanSetCleanupMode(const AppSnapshot& snapshot);
[[nodiscard]] bool CanSetComputeDevice(const AppSnapshot& snapshot);
[[nodiscard]] const std::string& TextForInsertion(const AppSnapshot& snapshot);

} // namespace oceanscribe::app
