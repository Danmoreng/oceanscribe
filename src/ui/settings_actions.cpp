#include "ui/settings_actions.hpp"

#include "app/app_controller.hpp"
#include "app/language_catalog.hpp"

#include <utility>

namespace oceanscribe::ui {

SettingsViewModel BuildSettingsViewModel(
    const app::AppSnapshot& snapshot,
    const app::AppSettings& settings,
    std::string notice) {
    SettingsViewModel model;
    model.settings = settings;
    model.settings.language = snapshot.language;
    model.settings.cleanup_mode = snapshot.cleanup_mode;
    model.settings.asr_device = snapshot.requested_asr_use_gpu.value_or(snapshot.asr_use_gpu)
        ? app::ComputeDevice::Gpu
        : app::ComputeDevice::Cpu;
    model.settings.rewrite_device = snapshot.requested_rewrite_use_gpu.value_or(
        snapshot.rewrite_use_gpu)
        ? app::ComputeDevice::Gpu
        : app::ComputeDevice::Cpu;
    model.asr_model_name = snapshot.asr_model_name;
    model.rewrite_model_name = snapshot.rewrite_model_name;
    model.device_controls_enabled = app::CanSetComputeDevice(snapshot);
    model.notice = std::move(notice);
    return model;
}

SettingsActionResult ApplySettingsAction(
    SettingsAction action,
    app::AppController& controller,
    app::AppSettings& settings,
    app::PendingDeviceSettings& pending_devices) {
    SettingsActionResult result;
    if (IsLanguageSelection(action)) {
        const std::size_t index = LanguageSelectionIndex(action);
        if (index >= app::kLanguageOptions.size()) return result;
        controller.set_language(std::string(app::kLanguageOptions[index].code));
        settings.language = controller.snapshot().language;
        result.persist = true;
        return result;
    }

    if (action == SettingsAction::CleanupOff || action == SettingsAction::CleanupAi) {
        const app::CleanupMode mode = action == SettingsAction::CleanupAi
            ? app::CleanupMode::Ai
            : app::CleanupMode::Off;
        if (controller.set_cleanup_mode(mode)) {
            settings.cleanup_mode = mode;
            result.persist = true;
        }
        return result;
    }

    if (action == SettingsAction::OverlayGlass || action == SettingsAction::OverlaySolid) {
        settings.overlay_appearance = action == SettingsAction::OverlaySolid
            ? app::OverlayAppearance::Solid
            : app::OverlayAppearance::Glass;
        result.persist = true;
        result.appearance_changed = true;
        return result;
    }

    if (action == SettingsAction::ThemeDark || action == SettingsAction::ThemeLight) {
        settings.color_theme = action == SettingsAction::ThemeLight
            ? app::ColorTheme::Light
            : app::ColorTheme::Dark;
        result.persist = true;
        result.theme_changed = true;
        return result;
    }

    if (action == SettingsAction::OverlayScale100 ||
        action == SettingsAction::OverlayScale125 ||
        action == SettingsAction::OverlayScale150) {
        const int percent = action == SettingsAction::OverlayScale100
            ? 100
            : action == SettingsAction::OverlayScale125 ? 125 : 150;
        if (settings.overlay_scale_percent != percent) {
            settings.overlay_scale_percent = percent;
            result.persist = true;
            result.overlay_scale_changed = true;
        }
        return result;
    }

    if (action == SettingsAction::AsrCpu || action == SettingsAction::AsrGpu) {
        const bool gpu = action == SettingsAction::AsrGpu;
        if (controller.set_asr_device(gpu)) {
            pending_devices.asr_device = gpu
                ? app::ComputeDevice::Gpu
                : app::ComputeDevice::Cpu;
        }
        return result;
    }

    if (action == SettingsAction::RewriteCpu || action == SettingsAction::RewriteGpu) {
        const bool gpu = action == SettingsAction::RewriteGpu;
        if (controller.set_rewrite_device(gpu)) {
            pending_devices.rewrite_device = gpu
                ? app::ComputeDevice::Gpu
                : app::ComputeDevice::Cpu;
        }
    }
    return result;
}

} // namespace oceanscribe::ui
