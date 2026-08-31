#pragma once

#include "ui/settings_model.hpp"

#include <string>

namespace oceanscribe::app {
class AppController;
struct AppSnapshot;
}

namespace oceanscribe::ui {

struct SettingsActionResult {
    bool persist = false;
    bool appearance_changed = false;
    bool theme_changed = false;
    bool overlay_scale_changed = false;
};

[[nodiscard]] SettingsViewModel BuildSettingsViewModel(
    const app::AppSnapshot& snapshot,
    const app::AppSettings& settings,
    std::string notice = {});

[[nodiscard]] SettingsActionResult ApplySettingsAction(
    SettingsAction action,
    app::AppController& controller,
    app::AppSettings& settings,
    app::PendingDeviceSettings& pending_devices);

} // namespace oceanscribe::ui
