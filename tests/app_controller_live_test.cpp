#include "app/app_controller.hpp"
#include "ui/settings_actions.hpp"

#include <cassert>
#include <chrono>
#include <functional>
#include <iostream>
#include <thread>

namespace {

using namespace std::chrono_literals;

oceanscribe::app::AppSnapshot wait_until(
    oceanscribe::app::AppController& controller,
    const std::function<bool(const oceanscribe::app::AppSnapshot&)>& predicate,
    std::chrono::milliseconds timeout = 10s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do {
        controller.tick();
        const auto state = controller.snapshot();
        if (predicate(state)) return state;
        std::this_thread::sleep_for(20ms);
    } while (std::chrono::steady_clock::now() < deadline);
    const auto state = controller.snapshot();
    std::cerr << "Controller timeout: mode=" << static_cast<int>(state.mode)
              << " status=" << state.status
              << " error=" << state.error
              << " requestStatus=" << state.pipeline_debug.rewrite_request_status
              << " decision=" << state.pipeline_debug.rewrite_decision << '\n';
    assert(false && "controller state timed out");
    return {};
}

oceanscribe::app::AppConfig config(oceanscribe::app::CleanupMode mode) {
    oceanscribe::app::AppConfig result;
    result.asr_worker = OCEANSCRIBE_FAKE_ASR_WORKER;
    result.rewrite_worker = OCEANSCRIBE_FAKE_REWRITE_WORKER;
    result.asr_model = "unused-asr.gguf";
    result.rewrite_model = "unused-rewrite.gguf";
    result.language = "de-DE";
    result.cleanup_mode = mode;
    return result;
}

} // namespace

int main() {
    using oceanscribe::app::CleanupMode;
    using oceanscribe::app::DictationMode;

    oceanscribe::app::AppController raw_controller;
    assert(raw_controller.start(config(CleanupMode::Off)));
    const auto raw_ready = wait_until(raw_controller, [](const auto& state) {
        return state.mode == DictationMode::Ready;
    });
    assert(raw_ready.asr_worker_state == oceanscribe::app::WorkerState::Ready);
    assert(raw_ready.rewrite_worker_state == oceanscribe::app::WorkerState::Stopped);
    assert(raw_ready.cleanup_mode == CleanupMode::Off);

    oceanscribe::app::AppSettings shared_settings;
    oceanscribe::app::PendingDeviceSettings shared_pending_devices;
    const auto theme_change = oceanscribe::ui::ApplySettingsAction(
        oceanscribe::ui::SettingsAction::ThemeLight,
        raw_controller,
        shared_settings,
        shared_pending_devices);
    assert(theme_change.persist && theme_change.theme_changed);
    assert(shared_settings.color_theme == oceanscribe::app::ColorTheme::Light);
    const auto scale_change = oceanscribe::ui::ApplySettingsAction(
        oceanscribe::ui::SettingsAction::OverlayScale150,
        raw_controller,
        shared_settings,
        shared_pending_devices);
    assert(scale_change.persist && scale_change.overlay_scale_changed);
    assert(shared_settings.overlay_scale_percent == 150);
    const auto shared_settings_model = oceanscribe::ui::BuildSettingsViewModel(
        raw_controller.snapshot(), shared_settings, "test notice");
    assert(shared_settings_model.settings.color_theme == oceanscribe::app::ColorTheme::Light);
    assert(shared_settings_model.settings.overlay_scale_percent == 150);
    assert(shared_settings_model.notice == "test notice");

    raw_controller.toggle_recording();
    const auto raw_recording = wait_until(raw_controller, [](const auto& state) {
        return state.mode == DictationMode::Recording &&
            state.live_text.find("llama_rewriter.cpp weiter 1") != std::string::npos;
    });
    assert(!raw_recording.rewrite_in_progress);
    assert(raw_recording.pipeline_debug.asr_event_count >= 1);
    assert(raw_recording.pipeline_debug.asr_stage == "Nemotron partial hypothesis");
    assert(raw_recording.pipeline_debug.nemotron_text.find(
        "llama_rewriter.cpp weiter 1") != std::string::npos);
    assert(raw_recording.pipeline_debug.rewrite_request_json.empty());
    raw_controller.toggle_recording();
    const auto raw_complete = wait_until(raw_controller, [](const auto& state) {
        return state.mode == DictationMode::Complete;
    });
    assert(raw_complete.raw_final_text ==
        "Ich teste die lokale Spracherkennung mit mehreren stabilen Wörtern im Diktat und llama_rewriter.cpp weiter final 1");
    assert(raw_complete.live_text == raw_complete.raw_final_text);
    assert(oceanscribe::app::TextForInsertion(raw_complete) == raw_complete.live_text);

    assert(raw_controller.set_cleanup_mode(CleanupMode::Ai));
    const auto cleanup_ready = wait_until(raw_controller, [](const auto& state) {
        return state.rewrite_worker_state == oceanscribe::app::WorkerState::Ready;
    });
    assert(cleanup_ready.cleanup_mode == CleanupMode::Ai);

    assert(raw_controller.set_asr_device(true));
    wait_until(raw_controller, [](const auto& state) {
        return state.mode == DictationMode::Ready && state.asr_use_gpu;
    });
    assert(raw_controller.set_rewrite_device(true));
    const auto both_gpu = wait_until(raw_controller, [](const auto& state) {
        return state.rewrite_worker_state == oceanscribe::app::WorkerState::Ready &&
            state.rewrite_use_gpu;
    });
    assert(both_gpu.asr_use_gpu);

    raw_controller.toggle_recording();
    const auto ai_recording = wait_until(raw_controller, [](const auto& state) {
        return state.mode == DictationMode::Recording &&
            state.live_text.find("llama_rewriter.cpp weiter ") != std::string::npos;
    });
    assert(ai_recording.audio_rms > 0.17F && ai_recording.audio_peak > 0.71F);
    assert(!ai_recording.rewrite_in_progress);
    assert(ai_recording.pipeline_debug.rewrite_request_json.empty());
    raw_controller.toggle_recording();
    const auto cleaning = wait_until(raw_controller, [](const auto& state) {
        return state.mode == DictationMode::Finalizing && state.rewrite_in_progress;
    });
    assert(cleaning.pipeline_debug.rewrite_request_json.find(
        "\"type\": \"rewrite\"") != std::string::npos);
    assert(cleaning.pipeline_debug.rewrite_request_json.find(
        "\"text\"") != std::string::npos);
    assert(cleaning.pipeline_debug.rewrite_request_status.find(
        "Pending one final model response") != std::string::npos);
    const auto cleaned_complete = wait_until(raw_controller, [](const auto& state) {
        return state.mode == DictationMode::Complete;
    });
    assert(cleaned_complete.raw_final_text.find("weiter final ") != std::string::npos);
    assert(cleaned_complete.live_text ==
        "Cleaned: " + cleaned_complete.raw_final_text);
    assert(oceanscribe::app::TextForInsertion(cleaned_complete) == cleaned_complete.live_text);
    assert(cleaned_complete.pipeline_debug.rewrite_decision.find(
        "Accepted") != std::string::npos);
    const std::string committed = cleaned_complete.live_text;
    std::this_thread::sleep_for(200ms);
    assert(raw_controller.snapshot().live_text == committed);

    raw_controller.set_language("en-US");
    raw_controller.toggle_recording();
    wait_until(raw_controller, [](const auto& state) {
        return state.mode == DictationMode::Recording &&
            state.live_text.find("further ") != std::string::npos;
    });
    raw_controller.set_language("de-DE");
    const auto switched = wait_until(raw_controller, [](const auto& state) {
        return state.mode == DictationMode::Recording && state.language == "de-DE" &&
            state.live_text.find("further final ") != std::string::npos &&
            state.live_text.find("weiter ") != std::string::npos;
    });
    assert(switched.live_text.find("I am testing") != std::string::npos);
    raw_controller.toggle_recording();
    const auto switched_final = wait_until(raw_controller, [](const auto& state) {
        return state.mode == DictationMode::Complete;
    });
    assert(switched_final.raw_final_text.find("further final ") != std::string::npos);
    assert(switched_final.raw_final_text.find("weiter final ") != std::string::npos);
    assert(switched_final.live_text.starts_with("Cleaned: "));
    assert(switched_final.live_text.find("weiter final ") != std::string::npos);

    assert(raw_controller.set_cleanup_mode(CleanupMode::Off));
    const auto disabled = raw_controller.snapshot();
    assert(disabled.cleanup_mode == CleanupMode::Off);
    assert(disabled.rewrite_worker_state == oceanscribe::app::WorkerState::Stopped);
    assert(raw_controller.set_rewrite_device(false));

    auto rewrite_failure_config = config(CleanupMode::Ai);
    rewrite_failure_config.rewrite_model = "fail-rewrite.gguf";
    oceanscribe::app::AppController rewrite_failure_controller;
    assert(rewrite_failure_controller.start(rewrite_failure_config));
    wait_until(rewrite_failure_controller, [](const auto& state) {
        return state.mode == DictationMode::Ready &&
            state.rewrite_worker_state == oceanscribe::app::WorkerState::Ready;
    });
    rewrite_failure_controller.toggle_recording();
    wait_until(rewrite_failure_controller, [](const auto& state) {
        return state.mode == DictationMode::Recording &&
            state.live_text.find("llama_rewriter.cpp") != std::string::npos;
    });
    rewrite_failure_controller.toggle_recording();
    const auto failed_complete = wait_until(rewrite_failure_controller, [](const auto& state) {
        return state.mode == DictationMode::Complete && !state.error.empty();
    });
    assert(failed_complete.pipeline_debug.rewrite_decision.find(
        "Preserved raw") != std::string::npos);
    assert(failed_complete.live_text.find("weiter final 1") != std::string::npos);

    auto truncating_config = config(CleanupMode::Ai);
    truncating_config.rewrite_model = "truncate-rewrite.gguf";
    oceanscribe::app::AppController truncating_controller;
    assert(truncating_controller.start(truncating_config));
    wait_until(truncating_controller, [](const auto& state) {
        return state.mode == DictationMode::Ready &&
            state.rewrite_worker_state == oceanscribe::app::WorkerState::Ready;
    });
    truncating_controller.toggle_recording();
    wait_until(truncating_controller, [](const auto& state) {
        return state.mode == DictationMode::Recording &&
            state.live_text.find("Ich teste die lokale Spracherkennung") != std::string::npos;
    });
    truncating_controller.toggle_recording();
    const auto preserved_complete = wait_until(truncating_controller, [](const auto& state) {
        return state.mode == DictationMode::Complete;
    });
    assert(preserved_complete.live_text == preserved_complete.raw_final_text);
    assert(preserved_complete.pipeline_debug.rewrite_decision.find(
        "Preserved raw") != std::string::npos);

    auto load_failure_config = config(CleanupMode::Ai);
    load_failure_config.rewrite_model = "fail-load-rewrite.gguf";
    oceanscribe::app::AppController load_failure_controller;
    assert(load_failure_controller.start(load_failure_config));
    const auto load_failure_ready = wait_until(load_failure_controller, [](const auto& state) {
        return state.mode == DictationMode::Ready;
    });
    assert(load_failure_ready.asr_worker_state == oceanscribe::app::WorkerState::Ready);
    assert(load_failure_ready.rewrite_worker_state == oceanscribe::app::WorkerState::Failed);
    assert(!load_failure_ready.error.empty());
    assert(load_failure_controller.set_cleanup_mode(CleanupMode::Off));
    assert(load_failure_controller.set_cleanup_mode(CleanupMode::Ai));
    const auto retried_failure = wait_until(load_failure_controller, [](const auto& state) {
        return state.mode == DictationMode::Ready &&
            state.rewrite_worker_state == oceanscribe::app::WorkerState::Failed &&
            !state.error.empty();
    });
    assert(retried_failure.cleanup_mode == CleanupMode::Ai);

    auto recovery_config = config(CleanupMode::Off);
    recovery_config.asr_model = "fail-gpu-asr.gguf";
    oceanscribe::app::AppController recovery_controller;
    assert(recovery_controller.start(recovery_config));
    wait_until(recovery_controller, [](const auto& state) {
        return state.mode == DictationMode::Ready;
    });
    assert(recovery_controller.set_asr_device(true));
    const auto recovered = wait_until(recovery_controller, [](const auto& state) {
        return state.mode == DictationMode::Ready &&
            state.asr_worker_state == oceanscribe::app::WorkerState::Ready &&
            !state.requested_asr_use_gpu;
    });
    assert(!recovered.asr_use_gpu);
    assert(recovered.rewrite_worker_state == oceanscribe::app::WorkerState::Stopped);
    assert(recovered.device_change_error.find("simulated ASR GPU startup failure") !=
        std::string::npos);
    assert(recovery_controller.set_asr_device(true));
    const auto retried_gpu = recovery_controller.snapshot();
    assert(retried_gpu.requested_asr_use_gpu == true);
    wait_until(recovery_controller, [](const auto& state) {
        return state.mode == DictationMode::Ready &&
            state.asr_worker_state == oceanscribe::app::WorkerState::Ready &&
            !state.requested_asr_use_gpu && !state.asr_use_gpu;
    });

    auto rewrite_recovery_config = config(CleanupMode::Ai);
    rewrite_recovery_config.rewrite_model = "fail-gpu-rewrite.gguf";
    oceanscribe::app::AppController rewrite_recovery_controller;
    assert(rewrite_recovery_controller.start(rewrite_recovery_config));
    wait_until(rewrite_recovery_controller, [](const auto& state) {
        return state.mode == DictationMode::Ready &&
            state.rewrite_worker_state == oceanscribe::app::WorkerState::Ready;
    });
    assert(rewrite_recovery_controller.set_rewrite_device(true));
    const auto rewrite_recovered = wait_until(rewrite_recovery_controller, [](const auto& state) {
        return state.rewrite_worker_state == oceanscribe::app::WorkerState::Ready &&
            !state.requested_rewrite_use_gpu && !state.rewrite_use_gpu &&
            !state.device_change_error.empty();
    });
    assert(rewrite_recovered.device_change_error.find(
        "simulated rewrite GPU startup failure") != std::string::npos);

    auto asr_timeout_config = config(CleanupMode::Off);
    asr_timeout_config.asr_model = "hang-ready-asr.gguf";
    asr_timeout_config.worker_ready_timeout = 200ms;
    oceanscribe::app::AppController asr_timeout_controller;
    assert(asr_timeout_controller.start(asr_timeout_config));
    const auto asr_timeout = wait_until(asr_timeout_controller, [](const auto& state) {
        return state.mode == DictationMode::Error &&
            state.asr_worker_state == oceanscribe::app::WorkerState::Failed;
    });
    assert(asr_timeout.error.find("startup timed out") != std::string::npos);
    assert(oceanscribe::app::CanSetComputeDevice(asr_timeout));

    auto rewrite_timeout_config = config(CleanupMode::Ai);
    rewrite_timeout_config.rewrite_model = "hang-ready-rewrite.gguf";
    rewrite_timeout_config.worker_ready_timeout = 200ms;
    oceanscribe::app::AppController rewrite_timeout_controller;
    assert(rewrite_timeout_controller.start(rewrite_timeout_config));
    const auto rewrite_timeout = wait_until(rewrite_timeout_controller, [](const auto& state) {
        return state.mode == DictationMode::Ready &&
            state.rewrite_worker_state == oceanscribe::app::WorkerState::Failed;
    });
    assert(rewrite_timeout.error.find("startup timed out") != std::string::npos);

    auto cleanup_deadline_config = config(CleanupMode::Ai);
    cleanup_deadline_config.rewrite_model = "slow-ready-rewrite.gguf";
    cleanup_deadline_config.worker_ready_timeout = 5s;
    cleanup_deadline_config.final_cleanup_timeout = 250ms;
    oceanscribe::app::AppController cleanup_deadline_controller;
    assert(cleanup_deadline_controller.start(cleanup_deadline_config));
    wait_until(cleanup_deadline_controller, [](const auto& state) {
        return state.mode == DictationMode::Ready &&
            state.rewrite_worker_state == oceanscribe::app::WorkerState::Starting;
    });
    cleanup_deadline_controller.toggle_recording();
    wait_until(cleanup_deadline_controller, [](const auto& state) {
        return state.mode == DictationMode::Recording && !state.live_text.empty();
    });
    cleanup_deadline_controller.toggle_recording();
    const auto cleanup_timed_out = wait_until(cleanup_deadline_controller, [](const auto& state) {
        return state.mode == DictationMode::Complete &&
            state.pipeline_debug.rewrite_request_status == "Timed out";
    });
    assert(cleanup_timed_out.live_text == cleanup_timed_out.raw_final_text);
    assert(cleanup_timed_out.error.find("timed out") != std::string::npos);

    std::cout << "Final cleanup controller tests passed\n";
    return 0;
}
