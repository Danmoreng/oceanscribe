#pragma once

#include "app/app_controller.hpp"
#include "app/settings.hpp"
#include "ui/audio_visualizer.hpp"

#include <chrono>
#include <optional>
#include <string>

#include "imgui.h"

namespace oceanscribe::ui {

inline constexpr int kOverlayMinimumWidth = 560;
inline constexpr int kOverlayMinimumHeight = 180;
inline constexpr int kOverlayMaximumWidth = 1600;
inline constexpr int kOverlayMaximumHeight = 900;
inline constexpr float kOverlayHeaderHeight = 42.0F;
inline constexpr float kOverlayFooterHeight = 44.0F;
inline constexpr float kOverlayResizeHitZone = 8.0F;

struct OverlayRect {
    float left = 0.0F;
    float top = 0.0F;
    float right = 0.0F;
    float bottom = 0.0F;

    [[nodiscard]] bool contains(float x, float y) const {
        return x >= left && x < right && y >= top && y < bottom;
    }
};

struct OverlayAnimationState {
    float low_level = 0.0F;
    float mid_level = 0.0F;
    protocol::AudioSpectrum spectrum_bands{};
    float phase = 0.0F;
    std::chrono::steady_clock::time_point last_frame{};
};

struct OverlayViewState {
    OverlayRect language_button;
    OverlayRect settings_button;
    OverlayRect language_menu;
    bool language_menu_open = false;
    int language_menu_scroll = 0;
    int language_highlight = -1;
};

struct OverlayViewModel {
    const app::AppSnapshot& snapshot;
    app::OverlayAppearance appearance = app::OverlayAppearance::Solid;
    app::ColorTheme theme = app::ColorTheme::Dark;
    std::string hotkey_label;
    std::string notice;
    int width = 0;
    int height = 0;
    float scale = 1.0F;
    ImTextureID visualizer_texture = ImTextureID_Invalid;
    bool flip_visualizer_vertically = false;
};

struct OverlayViewResult {
    bool accept = false;
    bool cancel = false;
    bool open_settings = false;
    std::optional<std::string> selected_language;
};

void UpdateOverlayAnimation(
    OverlayAnimationState& animation,
    const app::AppSnapshot& snapshot);

[[nodiscard]] AudioVisualizerParams MakeAudioVisualizerParams(
    const OverlayAnimationState& animation,
    const OverlayViewModel& model);

void SetOverlayLanguageMenuOpen(
    OverlayViewState& state,
    bool open,
    const app::AppSnapshot& snapshot,
    int pixel_height,
    float scale);
void ScrollOverlayLanguageMenu(
    OverlayViewState& state,
    int delta,
    int pixel_height,
    float scale);
void MoveOverlayLanguageHighlight(
    OverlayViewState& state,
    int delta,
    const app::AppSnapshot& snapshot,
    int pixel_height,
    float scale);
[[nodiscard]] std::optional<std::string> SelectOverlayHighlightedLanguage(
    OverlayViewState& state);

[[nodiscard]] OverlayViewResult RenderImGuiOverlayView(
    const OverlayViewModel& model,
    OverlayViewState& state);

} // namespace oceanscribe::ui
