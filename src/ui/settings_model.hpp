#pragma once

#include "app/settings.hpp"

#include <cstddef>
#include <string>

namespace oceanscribe::ui {

enum class SettingsAction {
    NoAction,
    Close,
    ToggleLanguageMenu,
    CleanupOff,
    CleanupAi,
    OverlayGlass,
    OverlaySolid,
    ThemeDark,
    ThemeLight,
    AsrCpu,
    AsrGpu,
    RewriteCpu,
    RewriteGpu,
    LanguageOptionBase = 1000,
};

inline SettingsAction LanguageSelectionAction(std::size_t index) {
    return static_cast<SettingsAction>(
        static_cast<int>(SettingsAction::LanguageOptionBase) + static_cast<int>(index));
}

inline bool IsLanguageSelection(SettingsAction action) {
    return static_cast<int>(action) >= static_cast<int>(SettingsAction::LanguageOptionBase);
}

inline std::size_t LanguageSelectionIndex(SettingsAction action) {
    return static_cast<std::size_t>(
        static_cast<int>(action) - static_cast<int>(SettingsAction::LanguageOptionBase));
}

struct SettingsViewModel {
    app::AppSettings settings;
    std::string asr_model_name;
    std::string rewrite_model_name;
    bool device_controls_enabled = true;
    bool language_menu_open = false;
    int language_menu_scroll = 0;
    int language_menu_highlight = -1;
    bool language_select_hovered = false;
    bool hotkey_capture_active = false;
    std::string notice;
};

} // namespace oceanscribe::ui
