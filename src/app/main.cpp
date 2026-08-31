#include "app/app_controller.hpp"
#include "app/model_discovery.hpp"
#include "app/settings.hpp"
#include "ui/dictation_window.hpp"

#include <chrono>
#include <iostream>
#include <thread>

#include <signal.h>

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);

    auto discovery = oceanscribe::app::DiscoverConfig(argc, argv);
    if (discovery.show_help) {
        std::cout << oceanscribe::app::CommandLineHelp();
        return 0;
    }
    if (discovery.show_version) {
        std::cout << "oceanscribe " << OCEANSCRIBE_RUNTIME_VERSION << '\n';
        return 0;
    }

    auto settings = oceanscribe::app::LoadSettings();
    oceanscribe::app::ApplyStoredSettings(discovery, settings);

    oceanscribe::app::AppController controller;
    if (!discovery.error.empty()) {
        std::cerr << discovery.error << '\n';
        if (discovery.smoke_test) {
            return 2;
        }
        controller.set_startup_error(discovery.error);
    } else {
        if (!controller.start(discovery.config) && discovery.smoke_test) {
            return 1;
        }
    }
    if (discovery.smoke_test) {
        for (int attempt = 0; attempt < 600; ++attempt) {
            controller.tick();
            const auto state = controller.snapshot();
            if (state.asr_worker_state == oceanscribe::app::WorkerState::Ready &&
                (state.cleanup_mode == oceanscribe::app::CleanupMode::Off ||
                 state.rewrite_worker_state == oceanscribe::app::WorkerState::Ready)) {
                std::cout << "OceanScribe UI controller smoke test passed.\n";
                return 0;
            }
            if (state.mode == oceanscribe::app::DictationMode::Error) {
                std::cerr << state.error << '\n';
                return 1;
            }
            if (state.mode == oceanscribe::app::DictationMode::Ready &&
                state.cleanup_mode == oceanscribe::app::CleanupMode::Ai &&
                state.rewrite_worker_state == oceanscribe::app::WorkerState::Failed &&
                !state.error.empty()) {
                std::cerr << state.error << '\n';
                return 1;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        std::cerr << "Timed out while loading the OceanScribe workers.\n";
        return 1;
    }
    return oceanscribe::ui::RunDictationWindow(controller, settings);
}
