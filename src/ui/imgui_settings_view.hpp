#pragma once

#include "ui/settings_model.hpp"

#include <optional>

namespace oceanscribe::ui {

struct ImGuiSettingsViewResult {
    SettingsAction action = SettingsAction::NoAction;
    bool language_menu_open = false;
    bool hotkey_capture_active = false;
    std::optional<app::GlobalHotkey> record_hotkey;
};

ImGuiSettingsViewResult RenderImGuiSettingsView(const SettingsViewModel& model);

} // namespace oceanscribe::ui
