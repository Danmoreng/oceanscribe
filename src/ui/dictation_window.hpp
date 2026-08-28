#pragma once

namespace oceanscribe::app {
class AppController;
struct AppSettings;
}

namespace oceanscribe::ui {

int RunDictationWindow(
    app::AppController& controller,
    app::AppSettings& settings);

} // namespace oceanscribe::ui
