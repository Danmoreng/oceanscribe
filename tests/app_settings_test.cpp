#include "app/settings.hpp"
#include "app/app_controller.hpp"
#include "app/language_catalog.hpp"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>

int main() {
    assert(oceanscribe::app::kLanguageOptions.size() == 33);
    assert(oceanscribe::app::CanonicalLanguageCode("DE_de") == "de-DE");
    assert(oceanscribe::app::CanonicalLanguageCode("pt-br") == "pt-BR");
    assert(oceanscribe::app::CanonicalLanguageCode("el-GR").empty());

    const auto suffix = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("oceanscribe-settings-test-" + suffix + ".json");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    std::filesystem::remove(path.string() + ".tmp", ignored);

    oceanscribe::app::AppSettings expected;
    expected.language = "de-DE";
    expected.cleanup_mode = oceanscribe::app::CleanupMode::Ai;
    expected.asr_device = oceanscribe::app::ComputeDevice::Gpu;
    expected.rewrite_device = oceanscribe::app::ComputeDevice::Cpu;
    expected.overlay_appearance = oceanscribe::app::OverlayAppearance::Solid;
    expected.color_theme = oceanscribe::app::ColorTheme::Light;
    expected.overlay_scale_percent = 150;
    expected.record_hotkey = oceanscribe::app::GlobalHotkey{"F8", true, false, true, false};
    expected.overlay_position = oceanscribe::app::ScreenPosition{321, 654};
    expected.overlay_size = oceanscribe::app::ScreenSize{880, 440};
    std::string error;
    assert(oceanscribe::app::SaveSettings(path, expected, error));

    const auto loaded = oceanscribe::app::LoadSettings(path);
    assert(loaded.language == "de-DE");
    assert(loaded.cleanup_mode == oceanscribe::app::CleanupMode::Ai);
    assert(loaded.asr_device == oceanscribe::app::ComputeDevice::Gpu);
    assert(loaded.rewrite_device == oceanscribe::app::ComputeDevice::Cpu);
    assert(loaded.overlay_appearance == oceanscribe::app::OverlayAppearance::Solid);
    assert(loaded.color_theme == oceanscribe::app::ColorTheme::Light);
    assert(loaded.overlay_scale_percent == 150);
    assert(oceanscribe::app::OverlayScaleFactor(loaded) == 1.5F);
    assert(loaded.record_hotkey == expected.record_hotkey);
    assert(oceanscribe::app::GlobalHotkeyName(loaded.record_hotkey) == "Ctrl+Shift+F8");
    assert(loaded.overlay_position.has_value());
    assert(loaded.overlay_position->x == 321);
    assert(loaded.overlay_position->y == 654);
    assert(loaded.overlay_size.has_value());
    assert(loaded.overlay_size->width == 880);
    assert(loaded.overlay_size->height == 440);

    {
        std::ofstream invalid(path, std::ios::binary | std::ios::trunc);
        invalid << R"({"language":"unsupported","asrDevice":"other","rewriteDevice":4,"overlayScalePercent":999,"overlayPosition":{"x":"bad","y":2},"overlaySize":{"width":100,"height":99999}})";
    }
    const auto defaults = oceanscribe::app::LoadSettings(path);
    assert(defaults.language == "auto");
    assert(defaults.cleanup_mode == oceanscribe::app::CleanupMode::Off);
    assert(defaults.asr_device == oceanscribe::app::ComputeDevice::Cpu);
    assert(defaults.rewrite_device == oceanscribe::app::ComputeDevice::Cpu);
    assert(defaults.overlay_appearance == oceanscribe::app::OverlayAppearance::Solid);
    assert(defaults.color_theme == oceanscribe::app::ColorTheme::Dark);
    assert(defaults.overlay_scale_percent == 100);
    assert(defaults.record_hotkey == oceanscribe::app::GlobalHotkey{});
    assert(oceanscribe::app::GlobalHotkeyName(defaults.record_hotkey) == "Alt+R");
    assert(!defaults.overlay_position.has_value());
    assert(defaults.overlay_size.has_value());
    assert(defaults.overlay_size->width == 560);
    assert(defaults.overlay_size->height == 180);

    {
        std::ofstream legacy(path, std::ios::binary | std::ios::trunc);
        legacy << R"({"language":"en"})";
    }
    const auto legacy = oceanscribe::app::LoadSettings(path);
    assert(legacy.language == "en-US");
    assert(legacy.overlay_appearance == oceanscribe::app::OverlayAppearance::Solid);
    assert(legacy.color_theme == oceanscribe::app::ColorTheme::Dark);
    assert(legacy.overlay_scale_percent == 100);
    assert(legacy.overlay_size == oceanscribe::app::kDefaultOverlaySize);

    oceanscribe::app::AppSettings reconciled;
    oceanscribe::app::PendingDeviceSettings pending;
    pending.asr_device = oceanscribe::app::ComputeDevice::Gpu;
    oceanscribe::app::AppSnapshot snapshot;
    snapshot.asr_use_gpu = true;
    snapshot.asr_worker_state = oceanscribe::app::WorkerState::Starting;
    snapshot.requested_asr_use_gpu = true;
    snapshot.mode = oceanscribe::app::DictationMode::Starting;
    std::string notice;
    assert(!oceanscribe::app::ReconcilePendingDeviceSettings(
        snapshot, pending, reconciled, notice));
    assert(reconciled.asr_device == oceanscribe::app::ComputeDevice::Cpu);
    assert(pending.asr_device.has_value());

    snapshot.requested_asr_use_gpu.reset();
    snapshot.asr_worker_state = oceanscribe::app::WorkerState::Failed;
    snapshot.asr_use_gpu = false;
    snapshot.device_change_error = "simulated rollback";
    assert(!oceanscribe::app::ReconcilePendingDeviceSettings(
        snapshot, pending, reconciled, notice));
    assert(reconciled.asr_device == oceanscribe::app::ComputeDevice::Cpu);
    assert(!pending.asr_device.has_value());
    assert(notice == "simulated rollback");

    pending.asr_device = oceanscribe::app::ComputeDevice::Gpu;
    snapshot.mode = oceanscribe::app::DictationMode::Ready;
    snapshot.asr_worker_state = oceanscribe::app::WorkerState::Ready;
    snapshot.asr_use_gpu = true;
    snapshot.device_change_error.clear();
    assert(oceanscribe::app::ReconcilePendingDeviceSettings(
        snapshot, pending, reconciled, notice));
    assert(reconciled.asr_device == oceanscribe::app::ComputeDevice::Gpu);
    assert(!pending.asr_device.has_value());
    assert(notice.empty());

    std::filesystem::remove(path, ignored);
    std::cout << "Application settings tests passed\n";
    return 0;
}
