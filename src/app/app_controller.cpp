#include "app/app_controller.hpp"
#include "app/language_catalog.hpp"
#include "oceanscribe/protocol/jsonl_protocol.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <sstream>
#include <utility>

namespace oceanscribe::app {

namespace {

std::size_t ApproximateWordCount(std::string_view text) {
    std::size_t count = 0;
    bool in_word = false;
    for (const unsigned char value : text) {
        const bool whitespace = std::isspace(value) != 0;
        if (!whitespace && !in_word) ++count;
        in_word = !whitespace;
    }
    return count;
}

std::string FileName(const std::filesystem::path& path) {
    return path.filename().string();
}

std::string AppendTranscript(std::string prefix, std::string_view suffix) {
    if (suffix.empty()) return prefix;
    if (!prefix.empty() && !std::isspace(static_cast<unsigned char>(prefix.back())) &&
        !std::isspace(static_cast<unsigned char>(suffix.front()))) {
        prefix.push_back(' ');
    }
    prefix.append(suffix);
    return prefix;
}

} // namespace

AppController::~AppController() {
    std::string ignored;
    if (asr_.running()) {
        asr_.send({{"v", protocol::kVersion}, {"type", "shutdown"}, {"id", "ui-shutdown-asr"}}, ignored);
    }
    if (rewrite_.running()) {
        rewrite_.send({{"v", protocol::kVersion}, {"type", "shutdown"}, {"id", "ui-shutdown-rewrite"}}, ignored);
    }
    asr_.stop();
    rewrite_.stop();
}

bool AppController::start(const AppConfig& config) {
    {
        std::lock_guard lock(mutex_);
        config_ = config;
        const std::string language = CanonicalLanguageCode(config.language);
        config_.language = language.empty() ? "auto" : language;
        state_ = {};
        state_.asr_model_name = FileName(config.asr_model);
        state_.rewrite_model_name = FileName(config.rewrite_model);
        state_.language = config_.language;
        state_.cleanup_mode = config.cleanup_mode;
        state_.asr_use_gpu = config.asr_use_gpu;
        state_.rewrite_use_gpu = config.rewrite_use_gpu;
        state_.asr_worker_state = WorkerState::Starting;
        state_.rewrite_worker_state = config.cleanup_mode == CleanupMode::Ai
            ? WorkerState::Starting : WorkerState::Stopped;
        const auto now = std::chrono::steady_clock::now();
        asr_ready_deadline_ = now + config_.worker_ready_timeout;
        rewrite_ready_deadline_ = config.cleanup_mode == CleanupMode::Ai
            ? std::optional(now + config_.worker_ready_timeout) : std::nullopt;
        final_cleanup_deadline_.reset();
        asr_device_change_.reset();
        rewrite_device_change_.reset();
        asr_rollback_queued_ = false;
        rewrite_rollback_queued_ = false;
        language_restart_pending_ = false;
        active_rewrite_.reset();
        session_id_.clear();
        dictation_id_.clear();
        finished_asr_text_.clear();
        current_asr_hypothesis_.clear();
    }

    std::string error;
    if (!start_asr_worker(config, error)) {
        std::lock_guard lock(mutex_);
        handle_asr_start_failure_locked(std::move(error));
        return false;
    }
    if (config.cleanup_mode == CleanupMode::Ai && !start_rewrite_worker(config, error)) {
        std::lock_guard lock(mutex_);
        handle_rewrite_start_failure_locked(std::move(error));
    }
    return true;
}

bool AppController::start_asr_worker(const AppConfig& config, std::string& error) {
    std::vector<std::string> arguments = {
        "--stdio", "--model", config.asr_model.string(), "--protocol-version",
        std::to_string(protocol::kVersion)};
    if (config.asr_use_gpu) arguments.push_back("--gpu");
    return asr_.start(
        config.asr_worker.string(), arguments,
        [this](const nlohmann::json& message) { handle_asr_message(message); }, error);
}

bool AppController::start_rewrite_worker(const AppConfig& config, std::string& error) {
    std::vector<std::string> arguments = {
        "--stdio", "--model", config.rewrite_model.string(), "--protocol-version",
        std::to_string(protocol::kVersion),
        "--context-size", "4096"};
    if (config.rewrite_use_gpu) {
        arguments.insert(arguments.end(), {"--gpu-layers", "99"});
    }
    return rewrite_.start(
        config.rewrite_worker.string(), arguments,
        [this](const nlohmann::json& message) { handle_rewrite_message(message); }, error);
}

void AppController::set_startup_error(std::string message) {
    std::lock_guard lock(mutex_);
    set_error_locked(std::move(message));
}

void AppController::toggle_recording() {
    std::lock_guard lock(mutex_);
    if (state_.mode == DictationMode::Ready || state_.mode == DictationMode::Complete) {
        start_recording_locked(true);
        return;
    }
    if (state_.mode != DictationMode::Recording) return;

    std::string error;
    state_.mode = DictationMode::Finalizing;
    state_.audio_rms = 0.0F;
    state_.audio_peak = 0.0F;
    state_.audio_bands.fill(0.0F);
    state_.status = "Finalizing speech recognition...";
    if (!asr_.send({
            {"v", protocol::kVersion}, {"type", "stop"}, {"id", next_id_locked("stop")},
            {"sessionId", session_id_}}, error)) {
        set_error_locked(std::move(error));
    }
}

bool AppController::start_recording_locked(bool clear_transcript) {
    if (clear_transcript) {
        finished_asr_text_.clear();
        current_asr_hypothesis_.clear();
        state_.pipeline_debug = {};
        state_.live_text.clear();
        state_.raw_final_text.clear();
        state_.insertion_confirmation_required = false;
        state_.error.clear();
        dictation_id_ = next_id_locked("dictation");
        language_restart_pending_ = false;
        clear_active_rewrite_locked();
        final_cleanup_deadline_.reset();
    }
    current_asr_hypothesis_.clear();
    session_id_ = next_id_locked("session");
    state_.audio_rms = 0.0F;
    state_.audio_peak = 0.0F;
    state_.audio_bands.fill(0.0F);
    state_.mode = DictationMode::StartingRecording;
    state_.status = state_.cleanup_mode == CleanupMode::Ai
        ? "Opening the microphone - cleanup runs after dictation"
        : "Opening the default microphone...";

    std::string error;
    if (!asr_.send({
            {"v", protocol::kVersion}, {"type", "start"}, {"id", next_id_locked("start")},
            {"sessionId", session_id_}, {"language", state_.language}}, error)) {
        language_restart_pending_ = false;
        set_error_locked(std::move(error));
        return false;
    }
    return true;
}

bool AppController::stop_for_language_change_locked() {
    language_restart_pending_ = true;
    if (state_.mode == DictationMode::StartingRecording) {
        state_.status = "Waiting for the microphone before switching language...";
        return true;
    }
    if (state_.mode != DictationMode::Recording) return false;
    state_.mode = DictationMode::Finalizing;
    state_.audio_rms = 0.0F;
    state_.audio_peak = 0.0F;
    state_.audio_bands.fill(0.0F);
    state_.status = "Switching speech recognition language...";
    std::string error;
    if (!asr_.send({
            {"v", protocol::kVersion}, {"type", "stop"}, {"id", next_id_locked("language-stop")},
            {"sessionId", session_id_}}, error)) {
        language_restart_pending_ = false;
        set_error_locked(std::move(error));
        return false;
    }
    return true;
}

void AppController::cancel_recording() {
    std::lock_guard lock(mutex_);
    if (state_.mode == DictationMode::Complete &&
        state_.insertion_confirmation_required) {
        finished_asr_text_.clear();
        current_asr_hypothesis_.clear();
        clear_active_rewrite_locked();
        final_cleanup_deadline_.reset();
        state_.mode = DictationMode::Ready;
        state_.status = "Cleanup result discarded - ready for another dictation";
        state_.live_text.clear();
        state_.raw_final_text.clear();
        state_.insertion_confirmation_required = false;
        state_.pipeline_debug = {};
        session_id_.clear();
        dictation_id_.clear();
        return;
    }
    if (state_.mode != DictationMode::Recording &&
        state_.mode != DictationMode::StartingRecording) return;
    state_.mode = DictationMode::Cancelling;
    state_.audio_rms = 0.0F;
    state_.audio_peak = 0.0F;
    state_.audio_bands.fill(0.0F);
    state_.status = "Cancelling dictation...";
    std::string error;
    if (!asr_.send({
            {"v", protocol::kVersion}, {"type", "cancel"}, {"id", next_id_locked("cancel")},
            {"sessionId", session_id_}}, error)) {
        set_error_locked(std::move(error));
    }
}

void AppController::set_language(std::string language) {
    std::lock_guard lock(mutex_);
    const std::string canonical = CanonicalLanguageCode(language);
    if (!CanSetLanguage(state_) || canonical.empty() || canonical == state_.language) return;
    state_.language = canonical;
    if (state_.mode == DictationMode::Recording ||
        state_.mode == DictationMode::StartingRecording) {
        stop_for_language_change_locked();
    } else if (state_.mode == DictationMode::Finalizing && language_restart_pending_) {
        state_.status = "Switching speech recognition language...";
    } else if (state_.mode == DictationMode::Ready || state_.mode == DictationMode::Complete) {
        state_.status = "Language changed - ready for dictation";
    }
}

bool AppController::set_cleanup_mode(CleanupMode mode) {
    AppConfig config;
    bool stop_worker = false;
    bool start_worker = false;
    {
        std::lock_guard lock(mutex_);
        if (!CanSetCleanupMode(state_)) return false;
        if (state_.cleanup_mode == mode &&
            (mode == CleanupMode::Off ||
             state_.rewrite_worker_state == WorkerState::Starting ||
             state_.rewrite_worker_state == WorkerState::Ready)) return true;
        config_.cleanup_mode = mode;
        config = config_;
        state_.cleanup_mode = mode;
        state_.error.clear();
        clear_active_rewrite_locked();
        final_cleanup_deadline_.reset();
        if (mode == CleanupMode::Off) {
            state_.rewrite_worker_state = WorkerState::Stopped;
            state_.requested_rewrite_use_gpu.reset();
            rewrite_ready_deadline_.reset();
            rewrite_device_change_.reset();
            rewrite_rollback_queued_ = false;
            state_.status = "AI cleanup disabled - ready for raw dictation";
            stop_worker = true;
        } else {
            state_.rewrite_worker_state = WorkerState::Starting;
            rewrite_ready_deadline_ = std::chrono::steady_clock::now() +
                config_.worker_ready_timeout;
            state_.status = "Starting AI cleanup model...";
            start_worker = true;
        }
    }

    if (stop_worker) {
        std::string ignored;
        rewrite_.send({{"v", protocol::kVersion}, {"type", "shutdown"}, {"id", "disable-rewrite"}}, ignored);
        rewrite_.stop();
        return true;
    }
    if (start_worker) {
        rewrite_.stop();
        std::string error;
        if (!start_rewrite_worker(config, error)) {
            std::lock_guard lock(mutex_);
            handle_rewrite_start_failure_locked(std::move(error));
        }
    }
    return true;
}

bool AppController::set_asr_device(bool use_gpu) {
    AppConfig config;
    {
        std::lock_guard lock(mutex_);
        if (!CanSetComputeDevice(state_)) return false;
        if (asr_device_change_) return asr_device_change_->requested_use_gpu == use_gpu;
        if (config_.asr_use_gpu == use_gpu &&
            state_.asr_worker_state == WorkerState::Ready) return true;
        config = config_;
        config.asr_use_gpu = use_gpu;
        if (config_.asr_use_gpu != use_gpu) {
            asr_device_change_ = DeviceChange{use_gpu, config_.asr_use_gpu};
            state_.requested_asr_use_gpu = use_gpu;
        }
        state_.asr_worker_state = WorkerState::Starting;
        asr_ready_deadline_ = std::chrono::steady_clock::now() +
            config_.worker_ready_timeout;
        state_.mode = DictationMode::Starting;
        state_.error.clear();
        state_.device_change_error.clear();
        state_.status = use_gpu
            ? "Restarting speech recognition on GPU..."
            : "Restarting speech recognition on CPU...";
    }
    std::string ignored;
    if (asr_.running()) {
        asr_.send({{"v", protocol::kVersion}, {"type", "shutdown"}, {"id", "ui-restart-asr"}}, ignored);
    }
    asr_.stop();
    std::string error;
    if (!start_asr_worker(config, error)) {
        std::lock_guard lock(mutex_);
        handle_asr_start_failure_locked(std::move(error));
    }
    return true;
}

bool AppController::set_rewrite_device(bool use_gpu) {
    AppConfig config;
    bool restart = false;
    {
        std::lock_guard lock(mutex_);
        if (!CanSetComputeDevice(state_)) return false;
        if (rewrite_device_change_) return rewrite_device_change_->requested_use_gpu == use_gpu;
        if (config_.rewrite_use_gpu == use_gpu &&
            (state_.cleanup_mode == CleanupMode::Off ||
             state_.rewrite_worker_state == WorkerState::Ready)) return true;
        restart = state_.cleanup_mode == CleanupMode::Ai;
        if (!restart) {
            config_.rewrite_use_gpu = use_gpu;
            state_.rewrite_use_gpu = use_gpu;
            state_.device_change_error.clear();
            return true;
        }
        config = config_;
        config.rewrite_use_gpu = use_gpu;
        if (config_.rewrite_use_gpu != use_gpu) {
            rewrite_device_change_ = DeviceChange{use_gpu, config_.rewrite_use_gpu};
            state_.requested_rewrite_use_gpu = use_gpu;
        }
        state_.rewrite_worker_state = WorkerState::Starting;
        rewrite_ready_deadline_ = std::chrono::steady_clock::now() +
            config_.worker_ready_timeout;
        clear_active_rewrite_locked();
        final_cleanup_deadline_.reset();
        state_.error.clear();
        state_.device_change_error.clear();
        state_.status = use_gpu
            ? "Restarting AI cleanup on GPU..."
            : "Restarting AI cleanup on CPU...";
    }
    std::string ignored;
    if (rewrite_.running()) {
        rewrite_.send({{"v", protocol::kVersion}, {"type", "shutdown"}, {"id", "ui-restart-rewrite"}}, ignored);
    }
    rewrite_.stop();
    std::string error;
    if (!start_rewrite_worker(config, error)) {
        std::lock_guard lock(mutex_);
        handle_rewrite_start_failure_locked(std::move(error));
    }
    return true;
}

void AppController::tick() {
    bool stop_asr = false;
    bool stop_rewrite = false;
    bool restart_asr = false;
    bool restart_rewrite = false;
    AppConfig asr_config;
    AppConfig rewrite_config;
    {
        std::lock_guard lock(mutex_);
        const auto now = std::chrono::steady_clock::now();
        if (state_.asr_worker_state == WorkerState::Starting &&
            asr_ready_deadline_ && now >= *asr_ready_deadline_) {
            handle_asr_start_failure_locked("Speech recognition worker startup timed out.");
            stop_asr = true;
        }
        if (state_.rewrite_worker_state == WorkerState::Starting &&
            rewrite_ready_deadline_ && now >= *rewrite_ready_deadline_) {
            handle_rewrite_start_failure_locked("AI cleanup worker startup timed out.");
            stop_rewrite = true;
        }
        if (state_.mode == DictationMode::Finalizing && final_cleanup_deadline_ &&
            now >= *final_cleanup_deadline_) {
            const std::string timed_out_id = active_rewrite_
                ? active_rewrite_->id : state_.pipeline_debug.rewrite_request_id;
            state_.pipeline_debug.rewrite_response_request_id = timed_out_id;
            state_.pipeline_debug.rewrite_response_json.clear();
            state_.pipeline_debug.rewrite_request_status = "Timed out";
            clear_active_rewrite_locked();
            final_cleanup_deadline_.reset();
            state_.rewrite_worker_state = WorkerState::Failed;
            rewrite_ready_deadline_.reset();
            state_.pipeline_debug.rewrite_decision =
                "Preserved raw: final cleanup timed out without changing the dictation.";
            complete_with_raw_fallback_locked(
                "Cleanup timed out - review the raw transcript and press Enter to insert",
                "AI cleanup timed out; the complete raw transcript was preserved.");
            stop_rewrite = true;
        }

        if (state_.asr_worker_state == WorkerState::Failed) stop_asr = true;
        if (state_.rewrite_worker_state == WorkerState::Failed) stop_rewrite = true;

        if (asr_rollback_queued_ && asr_device_change_) {
            asr_rollback_queued_ = false;
            restart_asr = true;
            stop_asr = true;
            asr_config = config_;
            asr_config.asr_use_gpu = asr_device_change_->previous_use_gpu;
            state_.asr_worker_state = WorkerState::Starting;
            asr_ready_deadline_ = now + config_.worker_ready_timeout;
        }
        if (rewrite_rollback_queued_ && rewrite_device_change_) {
            rewrite_rollback_queued_ = false;
            restart_rewrite = true;
            stop_rewrite = true;
            rewrite_config = config_;
            rewrite_config.rewrite_use_gpu = rewrite_device_change_->previous_use_gpu;
            state_.rewrite_worker_state = WorkerState::Starting;
            rewrite_ready_deadline_ = now + config_.worker_ready_timeout;
        }
    }

    if (stop_asr) asr_.stop();
    if (stop_rewrite) rewrite_.stop();
    if (restart_asr) {
        std::string error;
        if (!start_asr_worker(asr_config, error)) {
            std::lock_guard lock(mutex_);
            handle_asr_start_failure_locked(std::move(error));
        }
    }
    if (restart_rewrite) {
        std::string error;
        if (!start_rewrite_worker(rewrite_config, error)) {
            std::lock_guard lock(mutex_);
            handle_rewrite_start_failure_locked(std::move(error));
        }
    }
}

AppSnapshot AppController::snapshot() const {
    std::lock_guard lock(mutex_);
    return state_;
}

void AppController::handle_asr_message(const nlohmann::json& message) {
    std::lock_guard lock(mutex_);
    const std::string type = message.value("type", "");
    if (type == "loading_model") {
        state_.status = "Loading speech recognition model...";
    } else if (type == "ready") {
        if (state_.asr_worker_state != WorkerState::Starting) return;
        state_.asr_worker_state = WorkerState::Ready;
        asr_ready_deadline_.reset();
        std::string rollback_notice;
        if (asr_device_change_) {
            if (asr_device_change_->rolling_back) {
                rollback_notice = asr_device_change_->failure +
                    " The previous speech recognition device was restored.";
                state_.device_change_error = rollback_notice;
                state_.error = rollback_notice;
            } else {
                config_.asr_use_gpu = asr_device_change_->requested_use_gpu;
                state_.asr_use_gpu = config_.asr_use_gpu;
                state_.device_change_error.clear();
                state_.error.clear();
            }
            state_.requested_asr_use_gpu.reset();
            asr_device_change_.reset();
        }
        update_ready_state_locked();
        if (!rollback_notice.empty()) {
            state_.status = "Speech recognition device restored - ready for dictation";
        }
    } else if (type == "recording_started") {
        if (message.value("sessionId", "") != session_id_) return;
        state_.mode = DictationMode::Recording;
        if (state_.cleanup_mode != CleanupMode::Ai) {
            state_.status = "Listening - raw transcription";
        } else if (state_.rewrite_worker_state == WorkerState::Ready) {
            state_.status = "Listening - cleanup will run after dictation";
        } else if (state_.rewrite_worker_state == WorkerState::Starting) {
            state_.status = "Listening - cleanup model is still loading";
        } else {
            state_.status = "Listening - cleanup unavailable; raw transcript will be preserved";
        }
        if (language_restart_pending_) stop_for_language_change_locked();
    } else if (type == "audio_level") {
        if (state_.mode == DictationMode::Recording &&
            message.value("sessionId", "") == session_id_) {
            state_.audio_rms = std::clamp(message.value("rms", 0.0F), 0.0F, 1.0F);
            state_.audio_peak = std::clamp(message.value("peak", 0.0F), 0.0F, 1.0F);
            if (const auto iterator = message.find("bands");
                iterator != message.end() && iterator->is_array()) {
                const std::size_t count = std::min(iterator->size(), state_.audio_bands.size());
                for (std::size_t index = 0; index < count; ++index) {
                    state_.audio_bands[index] = std::clamp(
                        (*iterator)[index].get<float>(), 0.0F, 1.0F);
                }
                std::fill(
                    state_.audio_bands.begin() + static_cast<std::ptrdiff_t>(count),
                    state_.audio_bands.end(), 0.0F);
            }
        }
    } else if (type == "transcript_update") {
        if (message.value("sessionId", "") != session_id_) return;
        ++state_.pipeline_debug.asr_event_count;
        state_.pipeline_debug.asr_stage = "Nemotron partial hypothesis";
        state_.pipeline_debug.nemotron_text = message.value("text", "");
        current_asr_hypothesis_ = state_.pipeline_debug.nemotron_text;
        refresh_transcript_locked();
    } else if (type == "recording_finalized") {
        if (message.value("sessionId", "") != session_id_) return;
        state_.audio_rms = 0.0F;
        state_.audio_peak = 0.0F;
        state_.audio_bands.fill(0.0F);
        ++state_.pipeline_debug.asr_event_count;
        state_.pipeline_debug.asr_stage = "Nemotron final hypothesis";
        state_.pipeline_debug.nemotron_text = message.value("text", "");
        finished_asr_text_ = AppendTranscript(
            std::move(finished_asr_text_), state_.pipeline_debug.nemotron_text);
        current_asr_hypothesis_.clear();
        state_.raw_final_text = finished_asr_text_;
        refresh_transcript_locked();
        if (language_restart_pending_) {
            language_restart_pending_ = false;
            start_recording_locked(false);
            return;
        }
        if (state_.raw_final_text.empty()) {
            clear_active_rewrite_locked();
            final_cleanup_deadline_.reset();
            state_.mode = DictationMode::Complete;
            state_.status = "No speech recognized - press Enter to try again";
        } else {
            finish_dictation_locked();
        }
    } else if (type == "recording_cancelled") {
        finished_asr_text_.clear();
        current_asr_hypothesis_.clear();
        clear_active_rewrite_locked();
        final_cleanup_deadline_.reset();
        state_.mode = DictationMode::Ready;
        state_.audio_rms = 0.0F;
        state_.audio_peak = 0.0F;
        state_.audio_bands.fill(0.0F);
        state_.status = "Cancelled - ready for another dictation";
        state_.live_text.clear();
        state_.raw_final_text.clear();
        state_.insertion_confirmation_required = false;
        state_.pipeline_debug = {};
        language_restart_pending_ = false;
        session_id_.clear();
        dictation_id_.clear();
    } else if (type == "warning") {
        state_.status = message.value("message", "Audio processing warning");
    } else if (type == "error") {
        const std::string text = message.value("message", "Speech worker error");
        if (state_.asr_worker_state == WorkerState::Starting) {
            handle_asr_start_failure_locked(text);
            return;
        }
        if (message.value("recoverable", false) &&
            message.value("code", "") == "MICROPHONE_UNAVAILABLE") {
            state_.mode = DictationMode::Ready;
            state_.audio_rms = 0.0F;
            state_.audio_peak = 0.0F;
            state_.audio_bands.fill(0.0F);
            state_.status = "Microphone unavailable - check the default input and try again";
            state_.error = text;
            session_id_.clear();
        } else {
            state_.asr_worker_state = WorkerState::Failed;
            asr_ready_deadline_.reset();
            set_error_locked(text);
        }
    }
}

void AppController::handle_rewrite_message(const nlohmann::json& message) {
    std::lock_guard lock(mutex_);
    if (state_.cleanup_mode != CleanupMode::Ai) return;
    const std::string type = message.value("type", "");
    if (type == "ready") {
        if (state_.rewrite_worker_state != WorkerState::Starting) return;
        state_.rewrite_worker_state = WorkerState::Ready;
        rewrite_ready_deadline_.reset();
        std::string rollback_notice;
        if (rewrite_device_change_) {
            if (rewrite_device_change_->rolling_back) {
                rollback_notice = rewrite_device_change_->failure +
                    " The previous AI cleanup device was restored.";
                state_.device_change_error = rollback_notice;
                state_.error = rollback_notice;
            } else {
                config_.rewrite_use_gpu = rewrite_device_change_->requested_use_gpu;
                state_.rewrite_use_gpu = config_.rewrite_use_gpu;
                state_.device_change_error.clear();
                state_.error.clear();
            }
            state_.requested_rewrite_use_gpu.reset();
            rewrite_device_change_.reset();
        } else {
            state_.error.clear();
        }
        if (state_.mode == DictationMode::Recording) {
            state_.status = "Listening - cleanup will run after dictation";
        } else if (state_.mode == DictationMode::Finalizing &&
                   !state_.raw_final_text.empty() && !active_rewrite_) {
            dispatch_final_cleanup_locked();
        } else if (state_.mode == DictationMode::Ready) {
            state_.status = rollback_notice.empty()
                ? "Ready - AI cleanup loaded"
                : "AI cleanup device restored - ready";
        }
    } else if (type == "rewrite_completed") {
        if (!active_rewrite_ || message.value("requestId", "") != active_rewrite_->id) return;
        const std::string completed_id = active_rewrite_->id;
        state_.pipeline_debug.rewrite_response_request_id = completed_id;
        state_.pipeline_debug.rewrite_response_json = message.dump(2);
        clear_active_rewrite_locked();
        final_cleanup_deadline_.reset();
        const std::string cleaned = message.value("text", "");
        if (cleaned.empty()) {
            state_.pipeline_debug.rewrite_decision =
                "Preserved raw: final cleanup returned an empty transcript.";
            complete_with_raw_fallback_locked(
                "Cleanup returned no text - review the raw transcript and press Enter to insert",
                "AI cleanup returned an empty result; the complete raw transcript was preserved.");
            return;
        }
        state_.live_text = cleaned;
        state_.pipeline_debug.composed_text = cleaned;
        state_.pipeline_debug.rewrite_request_status = "Completed";
        state_.pipeline_debug.rewrite_decision =
            "Accepted: the complete final transcript was replaced by the cleanup result.";
        state_.error.clear();
        final_cleanup_deadline_.reset();
        state_.insertion_confirmation_required = true;
        state_.mode = DictationMode::Complete;
        state_.status = "Cleanup complete - review the text and press Enter to insert";
    } else if (type == "error") {
        const std::string failed_id = active_rewrite_
            ? active_rewrite_->id : state_.pipeline_debug.rewrite_request_id;
        state_.pipeline_debug.rewrite_response_request_id = failed_id;
        state_.pipeline_debug.rewrite_response_json = message.dump(2);
        state_.pipeline_debug.rewrite_request_status = "Worker returned an error";
        const bool fatal = !message.value("recoverable", false) ||
            message.value("code", "") == "WORKER_EXITED" ||
            message.value("code", "") == "MODEL_LOAD_FAILED";
        clear_active_rewrite_locked();
        state_.pipeline_debug.rewrite_decision =
            "Preserved raw: final cleanup failed without changing the dictation.";
        if (fatal) {
            if (state_.rewrite_worker_state == WorkerState::Starting) {
                handle_rewrite_start_failure_locked(
                    message.value("message", "Rewrite worker failed during startup"));
                return;
            }
            state_.rewrite_worker_state = WorkerState::Failed;
            rewrite_ready_deadline_.reset();
        }
        const std::string error = message.value("message", "Rewrite worker error");
        state_.error = error;
        if (state_.mode == DictationMode::Finalizing && !state_.raw_final_text.empty()) {
            complete_with_raw_fallback_locked(
                "Cleanup failed - review the raw transcript and press Enter to insert", error);
        } else if (state_.mode == DictationMode::Ready || state_.mode == DictationMode::Complete) {
            state_.status = "AI cleanup unavailable - raw dictation remains ready";
        }
    }
}

void AppController::update_ready_state_locked() {
    if (state_.asr_worker_state == WorkerState::Ready &&
        state_.mode == DictationMode::Starting) {
        state_.mode = DictationMode::Ready;
        if (state_.cleanup_mode != CleanupMode::Ai) {
            state_.status = "Ready - raw dictation; AI cleanup is off";
        } else if (state_.rewrite_worker_state == WorkerState::Ready) {
            state_.status = "Ready - AI cleanup loaded";
        } else if (state_.rewrite_worker_state == WorkerState::Starting) {
            state_.status = "Ready - AI cleanup is loading; raw dictation is available";
        } else {
            state_.status = "Ready - AI cleanup unavailable; raw dictation is available";
        }
    } else if (state_.asr_worker_state == WorkerState::Starting) {
        state_.status = "Loading speech recognition model...";
    }
}

void AppController::queue_asr_rollback_locked(std::string error) {
    if (!asr_device_change_ || asr_device_change_->rolling_back) return;
    asr_device_change_->rolling_back = true;
    asr_device_change_->failure = std::move(error);
    asr_rollback_queued_ = true;
    asr_ready_deadline_.reset();
    state_.requested_asr_use_gpu.reset();
    state_.device_change_error = asr_device_change_->failure;
    state_.error = asr_device_change_->failure;
    state_.status = "Speech recognition device failed - restoring the previous device...";
}

void AppController::queue_rewrite_rollback_locked(std::string error) {
    if (!rewrite_device_change_ || rewrite_device_change_->rolling_back) return;
    rewrite_device_change_->rolling_back = true;
    rewrite_device_change_->failure = std::move(error);
    rewrite_rollback_queued_ = true;
    rewrite_ready_deadline_.reset();
    state_.requested_rewrite_use_gpu.reset();
    state_.device_change_error = rewrite_device_change_->failure;
    state_.error = rewrite_device_change_->failure;
    state_.status = "AI cleanup device failed - restoring the previous device...";
}

void AppController::handle_asr_start_failure_locked(std::string error) {
    asr_ready_deadline_.reset();
    if (asr_device_change_ && !asr_device_change_->rolling_back) {
        queue_asr_rollback_locked(std::move(error));
        return;
    }
    if (asr_device_change_) {
        error = asr_device_change_->failure +
            " Restoring the previous speech recognition device also failed: " + error;
        state_.requested_asr_use_gpu.reset();
        asr_device_change_.reset();
        asr_rollback_queued_ = false;
        state_.device_change_error = error;
    }
    state_.asr_worker_state = WorkerState::Failed;
    set_error_locked(std::move(error));
}

void AppController::handle_rewrite_start_failure_locked(std::string error) {
    rewrite_ready_deadline_.reset();
    if (rewrite_device_change_ && !rewrite_device_change_->rolling_back) {
        queue_rewrite_rollback_locked(std::move(error));
        return;
    }
    if (rewrite_device_change_) {
        error = rewrite_device_change_->failure +
            " Restoring the previous AI cleanup device also failed: " + error;
        state_.requested_rewrite_use_gpu.reset();
        rewrite_device_change_.reset();
        rewrite_rollback_queued_ = false;
        state_.device_change_error = error;
    }
    state_.rewrite_worker_state = WorkerState::Failed;
    state_.error = std::move(error);
    if (state_.mode == DictationMode::Finalizing && !state_.raw_final_text.empty()) {
        state_.pipeline_debug.rewrite_decision =
            "Preserved raw: the cleanup worker could not become ready.";
        complete_with_raw_fallback_locked(
            "Cleanup unavailable - review the raw transcript and press Enter to insert",
            state_.error);
    } else {
        state_.status = "AI cleanup unavailable - raw dictation remains ready";
    }
}

void AppController::refresh_transcript_locked() {
    state_.live_text = AppendTranscript(finished_asr_text_, current_asr_hypothesis_);
    state_.pipeline_debug.composed_text = state_.live_text;
}

bool AppController::dispatch_final_cleanup_locked() {
    if (active_rewrite_ || state_.rewrite_worker_state != WorkerState::Ready ||
        state_.cleanup_mode != CleanupMode::Ai || state_.raw_final_text.empty()) return false;
    ActiveRewrite active;
    active.id = next_id_locked("rewrite-final");
    active_rewrite_ = active;
    state_.rewrite_in_progress = true;
    state_.status = "Cleaning up the complete dictation...";

    const nlohmann::json command = {
            {"v", protocol::kVersion}, {"type", "rewrite"}, {"id", active.id},
            {"requestId", active.id}, {"sessionId", dictation_id_},
            {"language", state_.language},
            {"text", state_.raw_final_text}};
    state_.pipeline_debug.rewrite_request_id = active.id;
    const std::size_t word_count = ApproximateWordCount(state_.raw_final_text);
    std::ostringstream request_status;
    request_status << "Pending one final model response for the complete transcript: "
                   << word_count << " approximate words / "
                   << state_.raw_final_text.size() << " UTF-8 bytes.";
    state_.pipeline_debug.rewrite_request_status = request_status.str();
    state_.pipeline_debug.rewrite_request_json = command.dump(2);

    std::string error;
    if (!rewrite_.send(command, error)) {
        state_.pipeline_debug.rewrite_request_status =
            "Dispatch failed before the rewrite worker accepted the request: " + error;
        clear_active_rewrite_locked();
        if (!rewrite_.running()) {
            state_.rewrite_worker_state = WorkerState::Failed;
        }
        complete_with_raw_fallback_locked(
            "Cleanup could not start - review the raw transcript and press Enter to insert",
            std::move(error));
        return false;
    }
    return true;
}

void AppController::clear_active_rewrite_locked() {
    active_rewrite_.reset();
    state_.rewrite_in_progress = false;
}

void AppController::complete_with_raw_fallback_locked(std::string status, std::string error) {
    final_cleanup_deadline_.reset();
    state_.live_text = state_.raw_final_text;
    state_.pipeline_debug.composed_text = state_.raw_final_text;
    state_.insertion_confirmation_required = true;
    state_.mode = DictationMode::Complete;
    state_.status = std::move(status);
    state_.error = std::move(error);
}

void AppController::finish_dictation_locked() {
    clear_active_rewrite_locked();
    if (state_.cleanup_mode == CleanupMode::Ai) {
        final_cleanup_deadline_ = std::chrono::steady_clock::now() +
            config_.final_cleanup_timeout;
        state_.insertion_confirmation_required = true;
        if (state_.rewrite_worker_state == WorkerState::Failed ||
            state_.rewrite_worker_state == WorkerState::Stopped) {
            complete_with_raw_fallback_locked(
                "Cleanup unavailable - review the raw transcript and press Enter to insert",
                state_.error.empty() ? "AI cleanup is unavailable." : state_.error);
        } else if (state_.rewrite_worker_state == WorkerState::Ready) {
            dispatch_final_cleanup_locked();
        } else {
            state_.status = "Waiting for the cleanup model to finish loading...";
        }
        return;
    }
    final_cleanup_deadline_.reset();
    state_.live_text = state_.raw_final_text;
    state_.insertion_confirmation_required = false;
    state_.status = "Dictation complete using the final raw transcript";
    state_.mode = DictationMode::Complete;
}

void AppController::set_error_locked(std::string message) {
    final_cleanup_deadline_.reset();
    state_.mode = DictationMode::Error;
    state_.audio_rms = 0.0F;
    state_.audio_peak = 0.0F;
    state_.audio_bands.fill(0.0F);
    state_.status = "OceanScribe needs attention";
    state_.error = std::move(message);
}

std::string AppController::next_id_locked(const char* prefix) {
    return std::string(prefix) + "-" + std::to_string(++request_sequence_);
}

bool CanCancel(const AppSnapshot& snapshot) {
    return snapshot.mode == DictationMode::Recording ||
        snapshot.mode == DictationMode::StartingRecording ||
        (snapshot.mode == DictationMode::Complete &&
         snapshot.insertion_confirmation_required);
}

bool CanSetLanguage(const AppSnapshot& snapshot) {
    return snapshot.mode == DictationMode::Starting || snapshot.mode == DictationMode::Ready ||
        snapshot.mode == DictationMode::StartingRecording ||
        snapshot.mode == DictationMode::Recording || snapshot.mode == DictationMode::Finalizing ||
        snapshot.mode == DictationMode::Complete || snapshot.mode == DictationMode::Error;
}

bool CanSetCleanupMode(const AppSnapshot& snapshot) {
    return snapshot.mode == DictationMode::Starting || snapshot.mode == DictationMode::Ready ||
        snapshot.mode == DictationMode::Complete || snapshot.mode == DictationMode::Error;
}

bool CanSetComputeDevice(const AppSnapshot& snapshot) {
    return CanSetCleanupMode(snapshot);
}

const std::string& TextForInsertion(const AppSnapshot& snapshot) {
    if (!snapshot.live_text.empty()) return snapshot.live_text;
    return snapshot.raw_final_text;
}

} // namespace oceanscribe::app
