#include "ui/dictation_window.hpp"

#include "app/app_controller.hpp"
#include "app/language_catalog.hpp"
#include "app/settings.hpp"
#include "platform/linux/linux_imgui_renderer.hpp"
#include "platform/linux/linux_x11.hpp"
#include "ui/imgui_settings_view.hpp"
#include "ui/audio_visualizer.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "GLFW/glfw3.h"
#define GLFW_EXPOSE_NATIVE_X11
#include "GLFW/glfw3native.h"
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include "backends/imgui_impl_glfw.h"
#include "imgui.h"

namespace oceanscribe::ui {

namespace {

constexpr int kDefaultWidth = app::kDefaultOverlaySize.width;
constexpr int kDefaultHeight = app::kDefaultOverlaySize.height;
constexpr int kMinimumWidth = 560;
constexpr int kMinimumHeight = 180;
constexpr int kMaximumWidth = 1600;
constexpr int kMaximumHeight = 900;
constexpr float kHeaderHeight = 42.0F;
constexpr float kFooterHeight = 44.0F;
constexpr float kPanelRadius = 18.0F;
constexpr float kResizeHitZone = 8.0F;

struct FloatRect {
    float left = 0.0F;
    float top = 0.0F;
    float right = 0.0F;
    float bottom = 0.0F;

    [[nodiscard]] bool contains(float x, float y) const {
        return x >= left && x < right && y >= top && y < bottom;
    }
};

enum ResizeEdge : unsigned int {
    ResizeNone = 0,
    ResizeLeft = 1U << 0,
    ResizeRight = 1U << 1,
    ResizeTop = 1U << 2,
    ResizeBottom = 1U << 3,
};

struct Palette {
    ImU32 panel;
    ImU32 elevated;
    ImU32 elevated_hover;
    ImU32 text;
    ImU32 muted;
    ImU32 subtle;
    ImU32 footer;
    ImU32 selected;
    ImU32 menu;
};

constexpr Palette kDarkPalette{
    IM_COL32(14, 17, 23, 224),
    IM_COL32(31, 36, 47, 235),
    IM_COL32(43, 51, 66, 245),
    IM_COL32(244, 246, 250, 255),
    IM_COL32(158, 167, 184, 255),
    IM_COL32(107, 117, 136, 210),
    IM_COL32(11, 14, 19, 205),
    IM_COL32(24, 74, 116, 255),
    IM_COL32(20, 24, 32, 255),
};

constexpr Palette kLightPalette{
    IM_COL32(248, 250, 253, 235),
    IM_COL32(210, 220, 233, 255),
    IM_COL32(190, 205, 224, 255),
    IM_COL32(25, 32, 45, 255),
    IM_COL32(79, 92, 112, 255),
    IM_COL32(128, 143, 164, 210),
    IM_COL32(231, 236, 244, 245),
    IM_COL32(165, 195, 224, 255),
    IM_COL32(226, 233, 242, 255),
};

struct WindowState {
    app::AppController* controller = nullptr;
    GLFWwindow* window = nullptr;
    GLFWwindow* settings_window = nullptr;
    app::AppSettings* settings = nullptr;
    linux_x11::LinuxImGuiRenderer renderer;
    linux_x11::LinuxImGuiRenderer settings_renderer;
    linux_x11::X11Desktop desktop;
    linux_x11::TargetContext target;
    app::AppSnapshot snapshot;
    SettingsViewModel settings_model;
    app::PendingDeviceSettings pending_devices;
    FloatRect language_button;
    FloatRect settings_button;
    FloatRect language_menu;
    bool language_menu_open = false;
    int language_menu_scroll = 0;
    int language_highlight = -1;
    bool session_active = false;
    bool dragging = false;
    unsigned int resize_edges = ResizeNone;
    int drag_window_x = 0;
    int drag_window_y = 0;
    int drag_window_width = kDefaultWidth;
    int drag_window_height = kDefaultHeight;
    int drag_pointer_x = 0;
    int drag_pointer_y = 0;
    float ocean_low_level = 0.0F;
    float ocean_mid_level = 0.0F;
    protocol::AudioSpectrum spectrum_bands{};
    float ocean_phase = 0.0F;
    std::chrono::steady_clock::time_point ocean_last_frame{};
    bool ocean_shader_error_reported = false;
};

const Palette& PaletteFor(app::ColorTheme theme) {
    return theme == app::ColorTheme::Light ? kLightPalette : kDarkPalette;
}

ImVec4 ToVec4(ImU32 color) { return ImGui::ColorConvertU32ToFloat4(color); }

const char* StatusLabel(const app::AppSnapshot& snapshot) {
    if ((snapshot.mode == app::DictationMode::StartingRecording ||
         snapshot.mode == app::DictationMode::Finalizing) &&
        snapshot.status.find("Switching") != std::string::npos) {
        return "Switching language";
    }
    switch (snapshot.mode) {
    case app::DictationMode::Starting: return "Loading local models";
    case app::DictationMode::Ready: return "Ready";
    case app::DictationMode::StartingRecording: return "Opening microphone";
    case app::DictationMode::Recording: return "Listening";
    case app::DictationMode::Finalizing:
        return snapshot.rewrite_in_progress ? "Cleaning up" : "Finalizing";
    case app::DictationMode::Complete:
        return snapshot.insertion_confirmation_required ? "Review result" : "Complete";
    case app::DictationMode::Cancelling: return "Cancelling";
    case app::DictationMode::Error: return "Needs attention";
    }
    return "OceanScribe";
}

ImU32 StatusColor(const app::AppSnapshot& snapshot) {
    switch (snapshot.mode) {
    case app::DictationMode::Recording: return IM_COL32(39, 133, 204, 255);
    case app::DictationMode::Complete: return IM_COL32(73, 214, 158, 255);
    case app::DictationMode::Error: return IM_COL32(255, 186, 85, 255);
    default: return IM_COL32(76, 143, 204, 255);
    }
}

std::string DisplayText(const app::AppSnapshot& snapshot) {
    if (snapshot.mode == app::DictationMode::StartingRecording ||
        snapshot.mode == app::DictationMode::Recording ||
        snapshot.mode == app::DictationMode::Finalizing) {
        return snapshot.live_text;
    }
    return !snapshot.rewritten_text.empty() ? snapshot.rewritten_text : snapshot.live_text;
}

std::string PlaceholderText(
    const app::AppSnapshot& snapshot, std::string_view hotkey_label) {
    if (snapshot.mode == app::DictationMode::Starting) {
        return "Preparing local speech recognition...";
    }
    if (snapshot.mode == app::DictationMode::Ready ||
        snapshot.mode == app::DictationMode::Complete) {
        return "Press " + std::string(hotkey_label) +
            " in any text field to start dictation.";
    }
    if (snapshot.mode == app::DictationMode::Error && !snapshot.error.empty()) {
        return snapshot.error;
    }
    return "Speak naturally. Your words will appear here.";
}

void ConfigureOverlayWindow(GLFWwindow* window) {
    Display* display = glfwGetX11Display();
    const Window xwindow = glfwGetX11Window(window);
    if (!display || xwindow == None) return;

    XWMHints hints{};
    hints.flags = InputHint;
    hints.input = False;
    XSetWMHints(display, xwindow, &hints);

    const Atom window_type = XInternAtom(display, "_NET_WM_WINDOW_TYPE", False);
    const Atom notification = XInternAtom(display, "_NET_WM_WINDOW_TYPE_NOTIFICATION", False);
    XChangeProperty(
        display, xwindow, window_type, XA_ATOM, 32, PropModeReplace,
        reinterpret_cast<const unsigned char*>(&notification), 1);

    const Atom state = XInternAtom(display, "_NET_WM_STATE", False);
    const std::array<Atom, 3> states{
        XInternAtom(display, "_NET_WM_STATE_ABOVE", False),
        XInternAtom(display, "_NET_WM_STATE_SKIP_TASKBAR", False),
        XInternAtom(display, "_NET_WM_STATE_SKIP_PAGER", False),
    };
    XChangeProperty(
        display, xwindow, state, XA_ATOM, 32, PropModeReplace,
        reinterpret_cast<const unsigned char*>(states.data()),
        static_cast<int>(states.size()));
    XFlush(display);
}

void SetWindowAbove(GLFWwindow* window, bool enabled) {
    Display* display = glfwGetX11Display();
    const Window xwindow = glfwGetX11Window(window);
    if (!display || xwindow == None) return;
    const Atom state = XInternAtom(display, "_NET_WM_STATE", False);
    const Atom above = XInternAtom(display, "_NET_WM_STATE_ABOVE", False);
    XEvent event{};
    event.xclient.type = ClientMessage;
    event.xclient.window = xwindow;
    event.xclient.message_type = state;
    event.xclient.format = 32;
    event.xclient.data.l[0] = enabled ? 1 : 0; // _NET_WM_STATE_ADD / REMOVE
    event.xclient.data.l[1] = static_cast<long>(above);
    event.xclient.data.l[2] = 0;
    event.xclient.data.l[3] = 1; // normal application source
    XSendEvent(
        display, DefaultRootWindow(display), False,
        SubstructureRedirectMask | SubstructureNotifyMask, &event);
    XFlush(display);
}

void RaiseWindow(GLFWwindow* window) {
    Display* display = glfwGetX11Display();
    const Window xwindow = glfwGetX11Window(window);
    if (!display || xwindow == None) return;
    XMapRaised(display, xwindow);
    XRaiseWindow(display, xwindow);
    XFlush(display);
}

void PersistSettings(WindowState& state) {
    std::string error;
    if (!app::SaveSettings(*state.settings, error)) {
        state.settings_model.notice = std::move(error);
    } else {
        state.settings_model.notice.clear();
    }
}

void PersistOverlayGeometry(WindowState& state) {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    glfwGetWindowPos(state.window, &x, &y);
    glfwGetWindowSize(state.window, &width, &height);
    state.settings->overlay_position = app::ScreenPosition{x, y};
    state.settings->overlay_size = app::ScreenSize{width, height};
    PersistSettings(state);
}

void SelectLanguage(WindowState& state, int option) {
    if (option < 0 || option >= static_cast<int>(app::kLanguageOptions.size())) return;
    state.controller->set_language(std::string(app::kLanguageOptions[option].code));
    state.settings->language = state.controller->snapshot().language;
    state.language_menu_open = false;
    state.language_highlight = -1;
    PersistSettings(state);
}

void ShowSettings(WindowState& state) {
    if (!state.settings_window) return;
    state.language_menu_open = false;
    SetWindowAbove(state.window, true);
    glfwShowWindow(state.settings_window);
    SetWindowAbove(state.settings_window, true);
    RaiseWindow(state.settings_window);
    glfwFocusWindow(state.settings_window);
}

void HideSettings(WindowState& state) {
    state.settings_model.language_menu_open = false;
    state.settings_model.hotkey_capture_active = false;
    glfwHideWindow(state.settings_window);
    SetWindowAbove(state.settings_window, false);
    SetWindowAbove(state.window, true);
}

void ApplySettingsAction(WindowState& state, SettingsAction action) {
    if (action == SettingsAction::Close) {
        HideSettings(state);
        return;
    }
    if (action == SettingsAction::ToggleLanguageMenu) {
        state.settings_model.language_menu_open = !state.settings_model.language_menu_open;
        if (state.settings_model.language_menu_open) {
            state.settings_model.language_menu_highlight = static_cast<int>(
                app::LanguageOptionIndex(state.snapshot.language));
            state.settings_model.language_menu_scroll = std::clamp(
                state.settings_model.language_menu_highlight - 3,
                0,
                static_cast<int>(app::kLanguageOptions.size()) - 8);
        } else {
            state.settings_model.language_menu_highlight = -1;
        }
        return;
    }
    if (IsLanguageSelection(action)) {
        state.settings_model.language_menu_open = false;
        state.settings_model.language_menu_highlight = -1;
        SelectLanguage(state, static_cast<int>(LanguageSelectionIndex(action)));
        return;
    }
    if (action == SettingsAction::CleanupOff || action == SettingsAction::CleanupAi) {
        const app::CleanupMode mode = action == SettingsAction::CleanupAi
            ? app::CleanupMode::Ai : app::CleanupMode::Off;
        if (state.controller->set_cleanup_mode(mode)) {
            state.settings->cleanup_mode = mode;
            PersistSettings(state);
        }
        return;
    }
    if (action == SettingsAction::OverlayGlass ||
        action == SettingsAction::OverlaySolid) {
        state.settings->overlay_appearance = action == SettingsAction::OverlaySolid
            ? app::OverlayAppearance::Solid : app::OverlayAppearance::Glass;
        PersistSettings(state);
        return;
    }
    if (action == SettingsAction::ThemeDark || action == SettingsAction::ThemeLight) {
        state.settings->color_theme = action == SettingsAction::ThemeLight
            ? app::ColorTheme::Light : app::ColorTheme::Dark;
        PersistSettings(state);
        return;
    }
    bool changed = false;
    if (action == SettingsAction::AsrCpu || action == SettingsAction::AsrGpu) {
        const bool gpu = action == SettingsAction::AsrGpu;
        changed = state.controller->set_asr_device(gpu);
        if (changed) {
            state.pending_devices.asr_device = gpu
                ? app::ComputeDevice::Gpu : app::ComputeDevice::Cpu;
        }
    } else if (action == SettingsAction::RewriteCpu ||
               action == SettingsAction::RewriteGpu) {
        const bool gpu = action == SettingsAction::RewriteGpu;
        changed = state.controller->set_rewrite_device(gpu);
        if (changed) {
            state.pending_devices.rewrite_device = gpu
                ? app::ComputeDevice::Gpu : app::ComputeDevice::Cpu;
        }
    }
}

void ShowNearTarget(WindowState& state) {
    int width = state.settings->overlay_size
        ? state.settings->overlay_size->width : kDefaultWidth;
    int height = state.settings->overlay_size
        ? state.settings->overlay_size->height : kDefaultHeight;
    width = std::clamp(width, kMinimumWidth, kMaximumWidth);
    height = std::clamp(height, kMinimumHeight, kMaximumHeight);
    int x = state.settings->overlay_position
        ? state.settings->overlay_position->x : state.target.anchor_x - width / 2;
    int y = state.settings->overlay_position
        ? state.settings->overlay_position->y : state.target.anchor_y - height - 20;

    int monitor_count = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&monitor_count);
    GLFWmonitor* chosen = glfwGetPrimaryMonitor();
    const int anchor_x = state.settings->overlay_position ? x + width / 2 : state.target.anchor_x;
    const int anchor_y = state.settings->overlay_position ? y + height / 2 : state.target.anchor_y;
    for (int index = 0; index < monitor_count; ++index) {
        int mx = 0;
        int my = 0;
        int mw = 0;
        int mh = 0;
        glfwGetMonitorWorkarea(monitors[index], &mx, &my, &mw, &mh);
        if (anchor_x >= mx && anchor_x < mx + mw && anchor_y >= my && anchor_y < my + mh) {
            chosen = monitors[index];
            break;
        }
    }

    int mx = 0;
    int my = 0;
    int mw = width;
    int mh = height;
    if (chosen) glfwGetMonitorWorkarea(chosen, &mx, &my, &mw, &mh);
    width = std::min(width, std::max(kMinimumWidth, mw - 16));
    height = std::min(height, std::max(kMinimumHeight, mh - 16));
    if (!state.settings->overlay_position && y < my + 8) y = state.target.anchor_y + 20;
    x = std::clamp(x, mx + 8, std::max(mx + 8, mx + mw - width - 8));
    y = std::clamp(y, my + 8, std::max(my + 8, my + mh - height - 8));

    glfwSetWindowSize(state.window, width, height);
    glfwSetWindowPos(state.window, x, y);
    glfwShowWindow(state.window);
}

void HideOverlay(WindowState& state) {
    state.language_menu_open = false;
    state.language_highlight = -1;
    state.dragging = false;
    state.resize_edges = ResizeNone;
    glfwHideWindow(state.window);
}

void InsertCompletedText(WindowState& state, const app::AppSnapshot& snapshot) {
    const std::string& text = !snapshot.rewritten_text.empty()
        ? snapshot.rewritten_text
        : (!snapshot.raw_final_text.empty() ? snapshot.raw_final_text : snapshot.live_text);
    std::string error;
    if (!text.empty() && !state.desktop.insert_text(state.target, text, error)) {
        std::cerr << "OceanScribe insertion: " << error << '\n';
    }
}

void ToggleDictation(WindowState& state) {
    const app::AppSnapshot snapshot = state.controller->snapshot();
    if (state.session_active && snapshot.mode == app::DictationMode::Complete &&
        snapshot.insertion_confirmation_required) {
        state.session_active = false;
        state.desktop.set_session_hotkeys(false);
        HideOverlay(state);
        InsertCompletedText(state, snapshot);
        return;
    }
    if (snapshot.mode == app::DictationMode::Ready ||
        snapshot.mode == app::DictationMode::Complete) {
        const auto candidate = state.desktop.capture_target();
        if (candidate.valid()) state.target = candidate;
        state.session_active = true;
        state.desktop.set_session_hotkeys(true);
        ShowNearTarget(state);
        state.controller->toggle_recording();
    } else if (snapshot.mode == app::DictationMode::Recording) {
        state.controller->toggle_recording();
    } else if (snapshot.mode == app::DictationMode::Starting ||
               snapshot.mode == app::DictationMode::Error) {
        const auto candidate = state.desktop.capture_target();
        if (candidate.valid()) state.target = candidate;
        ShowNearTarget(state);
    }
}

void CancelDictation(WindowState& state) {
    if (!app::CanCancel(state.controller->snapshot())) return;
    state.controller->cancel_recording();
    state.session_active = false;
    state.desktop.set_session_hotkeys(false);
    HideOverlay(state);
}

void UpdateOcean(WindowState& state) {
    if (state.snapshot.mode != app::DictationMode::Recording &&
        !state.snapshot.rewrite_in_progress) {
        state.ocean_low_level = 0.0F;
        state.ocean_mid_level = 0.0F;
        state.spectrum_bands.fill(0.0F);
        state.ocean_phase = 0.0F;
        state.ocean_last_frame = {};
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    float frame_seconds = 1.0F / 60.0F;
    if (state.ocean_last_frame.time_since_epoch().count() != 0) {
        frame_seconds = std::chrono::duration<float>(now - state.ocean_last_frame).count();
    }
    state.ocean_last_frame = now;
    frame_seconds = std::clamp(frame_seconds, 1.0F / 500.0F, 0.05F);
    const auto normalize_audio = [](float source) {
        const float decibels = 20.0F * std::log10(std::max(source, 0.00001F));
        const float normalized = std::clamp((decibels + 55.0F) / 43.0F, 0.0F, 1.0F);
        return normalized < 0.14F ? 0.0F : std::pow(normalized, 1.05F);
    };
    const bool cleanup = state.snapshot.rewrite_in_progress;
    const float low_target = cleanup
        ? 0.30F + 0.065F * std::sin(state.ocean_phase * 1.35F)
        : normalize_audio(state.snapshot.audio_rms);
    const float mid_target = cleanup
        ? 0.22F + 0.055F * std::sin(state.ocean_phase * 1.85F + 1.2F)
        : normalize_audio(state.snapshot.audio_peak * 0.35F);
    const float frame_count = frame_seconds * 240.0F;
    const auto smoothing = [frame_count](float current, float target) {
        const float per_frame = target >= current ? 0.065F : 0.012F;
        return 1.0F - std::pow(1.0F - per_frame, frame_count);
    };
    state.ocean_low_level += (low_target - state.ocean_low_level) *
        smoothing(state.ocean_low_level, low_target);
    state.ocean_mid_level += (mid_target - state.ocean_mid_level) *
        smoothing(state.ocean_mid_level, mid_target);
    for (std::size_t index = 0; index < state.spectrum_bands.size(); ++index) {
        const float position = static_cast<float>(index) /
            static_cast<float>(state.spectrum_bands.size() - 1);
        float target = state.snapshot.audio_bands[index];
        if (cleanup) {
            const float envelope = 0.58F + 0.42F *
                std::sin(position * 3.14159265F);
            const float traveling = 0.5F + 0.5F *
                std::sin(position * 9.0F - state.ocean_phase * 2.4F);
            target = (0.18F + 0.20F * traveling) * envelope;
        }
        state.spectrum_bands[index] += (target - state.spectrum_bands[index]) *
            smoothing(state.spectrum_bands[index], target);
    }
    const float html_frame_count = frame_seconds * 60.0F;
    const float phase_step = cleanup
        ? html_frame_count * 0.020F
        : html_frame_count * 0.55F *
            (0.005F + (state.ocean_low_level + state.ocean_mid_level) * 0.04F);
    state.ocean_phase = std::fmod(state.ocean_phase + phase_step, 628.3185307F);
}

int VisibleLanguageRows(int height) {
    return std::clamp(static_cast<int>((static_cast<float>(height) - 74.0F) / 34.0F), 3, 7);
}

int MaximumLanguageScroll(int height) {
    return std::max(0, static_cast<int>(app::kLanguageOptions.size()) -
        VisibleLanguageRows(height));
}

void EnsureLanguageVisible(WindowState& state, int height) {
    const int rows = VisibleLanguageRows(height);
    if (state.language_highlight < state.language_menu_scroll) {
        state.language_menu_scroll = state.language_highlight;
    }
    if (state.language_highlight >= state.language_menu_scroll + rows) {
        state.language_menu_scroll = state.language_highlight - rows + 1;
    }
    state.language_menu_scroll = std::clamp(
        state.language_menu_scroll, 0, MaximumLanguageScroll(height));
}

void DrawKeycap(
    ImDrawList* draw_list,
    const Palette& palette,
    ImVec2 position,
    float width,
    std::string_view key) {
    const ImVec2 maximum(position.x + width, position.y + 26.0F);
    draw_list->AddRectFilled(position, maximum, palette.elevated, 8.0F);
    const ImVec2 text_size = ImGui::CalcTextSize(key.data(), key.data() + key.size());
    draw_list->AddText(
        ImVec2(position.x + (width - text_size.x) * 0.5F,
               position.y + (26.0F - text_size.y) * 0.5F),
        palette.text, key.data(), key.data() + key.size());
}

bool FooterActionButton(
    const char* id,
    std::string_view key,
    const char* label,
    ImVec2 position,
    ImVec2 size,
    float key_width,
    const Palette& palette) {
    ImGui::SetCursorScreenPos(position);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.0F);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0F);
    ImGui::PushStyleColor(ImGuiCol_Button, ToVec4(palette.elevated));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ToVec4(palette.elevated_hover));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ToVec4(palette.selected));
    const bool clicked = ImGui::Button(id, size);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 minimum = ImGui::GetItemRectMin();
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(2);

    constexpr float key_height = 20.0F;
    const ImVec2 key_minimum(
        minimum.x + 8.0F, minimum.y + (size.y - key_height) * 0.5F);
    const ImVec2 key_maximum(key_minimum.x + key_width, key_minimum.y + key_height);
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    draw_list->AddRectFilled(
        key_minimum, key_maximum, palette.footer, 5.0F);

    ImFont* key_font = ImGui::GetIO().Fonts->Fonts.back();
    ImFont* label_font = ImGui::GetFont();
    constexpr float key_font_size = 11.5F;
    const float label_font_size = ImGui::GetFontSize();
    ImFontBaked* key_font_baked = key_font->GetFontBaked(key_font_size);
    ImFontBaked* label_font_baked = ImGui::GetFontBaked();
    const float label_top = minimum.y + (size.y - label_font_size) * 0.5F;
    const float shared_baseline = label_top + label_font_baked->Ascent;
    const ImVec2 key_text_size = key_font->CalcTextSizeA(
        key_font_size, 1000.0F, 0.0F, key.data(), key.data() + key.size());
    draw_list->AddText(
        key_font, key_font_size,
        ImVec2(
            key_minimum.x + (key_width - key_text_size.x) * 0.5F,
            shared_baseline - key_font_baked->Ascent),
        palette.text, key.data(), key.data() + key.size());

    draw_list->AddText(
        label_font, label_font_size,
        ImVec2(key_maximum.x + 8.0F, label_top),
        palette.text, label);
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return clicked;
}

float FooterActionButtonWidth(const char* label, float key_width) {
    return 24.0F + key_width + ImGui::CalcTextSize(label).x;
}

bool HeaderButton(
    const char* id,
    const char* label,
    ImVec2 position,
    ImVec2 size,
    const Palette& palette,
    FloatRect& rectangle) {
    ImGui::SetCursorScreenPos(position);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0F);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0F, 0.0F));
    ImGui::PushStyleColor(ImGuiCol_Button, ToVec4(palette.elevated));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ToVec4(palette.elevated_hover));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ToVec4(palette.selected));
    ImGui::PushStyleColor(ImGuiCol_Text, ToVec4(palette.muted));
    const bool clicked = ImGui::Button(id, size);
    const ImVec2 minimum = ImGui::GetItemRectMin();
    const ImVec2 maximum = ImGui::GetItemRectMax();
    rectangle = FloatRect{minimum.x, minimum.y, maximum.x, maximum.y};
    const ImVec2 text = ImGui::CalcTextSize(label);
    ImGui::GetWindowDrawList()->AddText(
        ImVec2(minimum.x + (size.x - text.x) * 0.5F,
               minimum.y + (size.y - text.y) * 0.5F),
        palette.muted, label);
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(2);
    return clicked;
}

void RenderLanguageMenu(
    WindowState& state,
    const Palette& palette,
    ImVec2 origin,
    float width,
    int height) {
    if (!state.language_menu_open) return;
    const int rows = VisibleLanguageRows(height);
    const float menu_width = 292.0F;
    const float menu_height = 28.0F + 34.0F * static_cast<float>(rows);
    const ImVec2 position(origin.x + width - menu_width - 22.0F, origin.y + 39.0F);
    state.language_menu = FloatRect{
        position.x, position.y, position.x + menu_width, position.y + menu_height};
    ImGui::SetCursorScreenPos(position);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 14.0F);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0F, 14.0F));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0F, 0.0F));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0F);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ToVec4(palette.menu));
    ImGui::PushStyleColor(ImGuiCol_Header, ToVec4(palette.selected));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ToVec4(palette.elevated_hover));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ToVec4(palette.selected));
    ImGui::PushStyleColor(ImGuiCol_Text, ToVec4(palette.text));
    if (ImGui::BeginChild(
            "##language-menu", ImVec2(menu_width, menu_height),
            ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar)) {
        for (int row = 0; row < rows; ++row) {
            const int option = state.language_menu_scroll + row;
            if (option >= static_cast<int>(app::kLanguageOptions.size())) break;
            const auto label = app::kLanguageOptions[static_cast<std::size_t>(option)].label;
            ImGui::PushID(option);
            if (ImGui::Selectable(
                    "##language-option", option == state.language_highlight,
                    ImGuiSelectableFlags_None, ImVec2(0.0F, 34.0F))) {
                SelectLanguage(state, option);
            }
            const ImVec2 item_min = ImGui::GetItemRectMin();
            const ImVec2 text_size = ImGui::CalcTextSize(label.data(), label.data() + label.size());
            ImGui::GetWindowDrawList()->AddText(
                ImVec2(item_min.x + 14.0F, item_min.y + (34.0F - text_size.y) * 0.5F),
                palette.text, label.data(), label.data() + label.size());
            if (ImGui::IsItemHovered()) state.language_highlight = option;
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(4);
}

void RenderOverlay(WindowState& state) {
    if (!state.renderer.valid()) return;
    int width = 0;
    int height = 0;
    glfwGetWindowSize(state.window, &width, &height);
    if (width <= 0 || height <= 0) return;

    ImTextureID ocean_texture = ImTextureID_Invalid;
    if (state.snapshot.mode == app::DictationMode::Recording ||
        state.snapshot.rewrite_in_progress) {
        std::string shader_error;
        ocean_texture = state.renderer.render_audio_visualizer(
            AudioVisualizerParams{
                width,
                std::max(1, height - static_cast<int>(kHeaderHeight + kFooterHeight)),
                state.ocean_phase,
                state.ocean_low_level,
                state.ocean_mid_level,
                state.spectrum_bands,
                state.settings->overlay_appearance,
                state.settings->color_theme,
                state.snapshot.rewrite_in_progress,
            },
            shader_error);
        if (ocean_texture == ImTextureID_Invalid &&
            !shader_error.empty() && !state.ocean_shader_error_reported) {
            std::cerr << "OceanScribe 3D equalizer shader: " << shader_error << '\n';
            state.ocean_shader_error_reported = true;
        }
    }

    state.renderer.new_frame();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(0.0F, 0.0F);
    style.WindowBorderSize = 0.0F;
    style.ChildBorderSize = 0.0F;
    style.PopupBorderSize = 0.0F;
    style.ScrollbarSize = 6.0F;
    style.ScrollbarRounding = 3.0F;
    const Palette& palette = PaletteFor(state.settings->color_theme);
    style.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_ScrollbarGrab] = ToVec4(palette.subtle);
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = ToVec4(palette.muted);
    style.Colors[ImGuiCol_ScrollbarGrabActive] = ToVec4(palette.text);

    ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(width), static_cast<float>(height)));
    ImGui::Begin(
        "##oceanscribe-overlay", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
            ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus);

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetWindowPos();
    const ImVec2 extent(origin.x + static_cast<float>(width), origin.y + static_cast<float>(height));
    const ImU32 panel = state.settings->overlay_appearance == app::OverlayAppearance::Solid
        ? (state.settings->color_theme == app::ColorTheme::Light
            ? IM_COL32(248, 250, 253, 255) : IM_COL32(14, 17, 23, 255))
        : palette.panel;
    draw_list->AddRectFilled(origin, extent, panel, kPanelRadius);
    if (ocean_texture != ImTextureID_Invalid) {
        draw_list->AddImage(
            ocean_texture,
            ImVec2(origin.x, origin.y + kHeaderHeight),
            ImVec2(extent.x, extent.y - kFooterHeight),
            ImVec2(0.0F, 1.0F), ImVec2(1.0F, 0.0F));
    }

    draw_list->AddCircleFilled(
        ImVec2(origin.x + 24.0F, origin.y + 21.0F), 4.0F, StatusColor(state.snapshot));
    draw_list->AddText(
        ImVec2(origin.x + 37.0F, origin.y + 12.0F), palette.text, StatusLabel(state.snapshot));

    const std::string language = app::LanguageBadge(state.snapshot.language);
    const float language_width = language == "AUTO" ? 72.0F : 82.0F;
    const float settings_width = 92.0F;
    const float right = extent.x - 16.0F;
    const ImVec2 language_position(right - language_width, origin.y + 7.0F);
    const ImVec2 settings_position(language_position.x - settings_width - 8.0F, origin.y + 7.0F);
    if (HeaderButton(
            "##language", language.c_str(), language_position,
            ImVec2(language_width, 28.0F), palette, state.language_button)) {
        state.language_menu_open = !state.language_menu_open;
        if (state.language_menu_open) {
            state.language_highlight = static_cast<int>(
                app::LanguageOptionIndex(state.snapshot.language));
            state.language_menu_scroll = std::clamp(
                state.language_highlight - 3, 0, MaximumLanguageScroll(height));
        }
    }
    if (HeaderButton(
            "##settings", "Settings", settings_position,
            ImVec2(settings_width, 28.0F), palette, state.settings_button)) {
        ShowSettings(state);
    }

    const std::string display = DisplayText(state.snapshot);
    const std::string hotkey_label = app::GlobalHotkeyName(state.settings->record_hotkey);
    const std::string body = display.empty()
        ? PlaceholderText(state.snapshot, hotkey_label) : display;
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 20.0F, origin.y + kHeaderHeight + 10.0F));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(2.0F, 2.0F));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ToVec4(state.snapshot.mode == app::DictationMode::Error
            ? IM_COL32(255, 186, 85, 255)
            : (display.empty() ? palette.muted : palette.text)));
    if (ImGui::BeginChild(
            "##transcript",
            ImVec2(
                static_cast<float>(width) - 40.0F,
                static_cast<float>(height) - kHeaderHeight - kFooterHeight - 18.0F),
            ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground)) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + static_cast<float>(width) - 56.0F);
        ImGui::TextUnformatted(body.c_str());
        ImGui::PopTextWrapPos();
        if (state.snapshot.mode == app::DictationMode::Recording) {
            ImGui::SetScrollHereY(1.0F);
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();

    const float footer_top = extent.y - kFooterHeight;
    draw_list->AddRectFilled(
        ImVec2(origin.x, footer_top), extent, palette.footer, kPanelRadius,
        ImDrawFlags_RoundCornersBottom);
    const float key_y = footer_top + 9.0F;
    bool accept_clicked = false;
    bool cancel_clicked = false;
    if (state.snapshot.mode == app::DictationMode::Recording) {
        const char* accept_label = state.snapshot.cleanup_mode == app::CleanupMode::Ai
            ? "Finish & clean up" : "Finish & insert";
        const float accept_width = FooterActionButtonWidth(accept_label, 44.0F);
        const float cancel_width = FooterActionButtonWidth("Cancel", 30.0F);
        accept_clicked = FooterActionButton(
            "##accept-dictation", "Enter", accept_label,
            ImVec2(origin.x + 14.0F, footer_top + 6.0F),
            ImVec2(accept_width, 32.0F), 44.0F, palette);
        cancel_clicked = FooterActionButton(
            "##cancel-dictation", "Esc", "Cancel",
            ImVec2(extent.x - 14.0F - cancel_width, footer_top + 6.0F),
            ImVec2(cancel_width, 32.0F), 30.0F, palette);
    } else if (state.snapshot.mode == app::DictationMode::Finalizing) {
        draw_list->AddText(
            ImVec2(origin.x + 20.0F, key_y + 4.0F), palette.muted,
            state.snapshot.rewrite_in_progress
                ? "Cleaning up the complete dictation..."
                : "Finalizing speech recognition...");
    } else if (state.snapshot.mode == app::DictationMode::Complete &&
               state.snapshot.insertion_confirmation_required) {
        const float accept_width = FooterActionButtonWidth("Insert text", 44.0F);
        const float cancel_width = FooterActionButtonWidth("Discard", 30.0F);
        accept_clicked = FooterActionButton(
            "##accept-dictation", "Enter", "Insert text",
            ImVec2(origin.x + 14.0F, footer_top + 6.0F),
            ImVec2(accept_width, 32.0F), 44.0F, palette);
        cancel_clicked = FooterActionButton(
            "##cancel-dictation", "Esc", "Discard",
            ImVec2(extent.x - 14.0F - cancel_width, footer_top + 6.0F),
            ImVec2(cancel_width, 32.0F), 30.0F, palette);
    } else {
        DrawKeycap(
            draw_list, palette, ImVec2(origin.x + 18.0F, key_y),
            112.0F, hotkey_label);
        const char* hint = state.settings_model.notice.empty()
            ? "Start dictation" : state.settings_model.notice.c_str();
        draw_list->AddText(ImVec2(origin.x + 142.0F, key_y + 4.0F), palette.muted, hint);
    }

    RenderLanguageMenu(state, palette, origin, static_cast<float>(width), height);
    ImGui::End();
    ImGui::Render();
    std::string error;
    if (!state.renderer.present(ImGui::GetDrawData(), error)) {
        std::cerr << "OceanScribe ImGui render: " << error << '\n';
    }
    if (accept_clicked) ToggleDictation(state);
    else if (cancel_clicked) CancelDictation(state);
}

unsigned int ResizeEdgesAt(GLFWwindow* window, double x, double y) {
    int width = 0;
    int height = 0;
    glfwGetWindowSize(window, &width, &height);
    unsigned int edges = ResizeNone;
    if (x < kResizeHitZone) edges |= ResizeLeft;
    if (x >= static_cast<double>(width) - kResizeHitZone) edges |= ResizeRight;
    if (y < kResizeHitZone) edges |= ResizeTop;
    if (y >= static_cast<double>(height) - kResizeHitZone) edges |= ResizeBottom;
    return edges;
}

void MouseButtonCallback(GLFWwindow* window, int button, int action, int modifiers) {
    ImGui_ImplGlfw_MouseButtonCallback(window, button, action, modifiers);
    if (button != GLFW_MOUSE_BUTTON_LEFT) return;
    auto* state = static_cast<WindowState*>(glfwGetWindowUserPointer(window));
    if (!state) return;
    double x = 0.0;
    double y = 0.0;
    glfwGetCursorPos(window, &x, &y);

    if (action == GLFW_PRESS) {
        const float cursor_x = static_cast<float>(x);
        const float cursor_y = static_cast<float>(y);
        if (state->language_menu_open &&
            !state->language_menu.contains(cursor_x, cursor_y) &&
            !state->language_button.contains(cursor_x, cursor_y) &&
            !state->settings_button.contains(cursor_x, cursor_y)) {
            state->language_menu_open = false;
            state->language_highlight = -1;
            state->dragging = false;
            state->resize_edges = ResizeNone;
            return;
        }
        state->resize_edges = ResizeEdgesAt(window, x, y);
        const bool over_button = state->language_button.contains(
                static_cast<float>(x), static_cast<float>(y)) ||
            state->settings_button.contains(static_cast<float>(x), static_cast<float>(y));
        if (state->resize_edges == ResizeNone && y < kHeaderHeight &&
            !over_button && !state->language_menu_open) {
            state->dragging = state->desktop.pointer_position(
                state->drag_pointer_x, state->drag_pointer_y);
        } else if (state->resize_edges != ResizeNone) {
            if (!state->desktop.pointer_position(
                    state->drag_pointer_x, state->drag_pointer_y)) {
                state->resize_edges = ResizeNone;
            }
        }
        if (state->dragging || state->resize_edges != ResizeNone) {
            glfwGetWindowPos(window, &state->drag_window_x, &state->drag_window_y);
            glfwGetWindowSize(window, &state->drag_window_width, &state->drag_window_height);
        }
    } else if (action == GLFW_RELEASE) {
        if (state->dragging || state->resize_edges != ResizeNone) PersistOverlayGeometry(*state);
        state->dragging = false;
        state->resize_edges = ResizeNone;
    }
}

void CursorPositionCallback(GLFWwindow* window, double x, double y) {
    ImGui_ImplGlfw_CursorPosCallback(window, x, y);
    auto* state = static_cast<WindowState*>(glfwGetWindowUserPointer(window));
    if (!state || (!state->dragging && state->resize_edges == ResizeNone)) return;
    int pointer_x = 0;
    int pointer_y = 0;
    if (!state->desktop.pointer_position(pointer_x, pointer_y)) return;
    const int dx = pointer_x - state->drag_pointer_x;
    const int dy = pointer_y - state->drag_pointer_y;
    if (state->dragging) {
        glfwSetWindowPos(window, state->drag_window_x + dx, state->drag_window_y + dy);
        return;
    }

    int new_x = state->drag_window_x;
    int new_y = state->drag_window_y;
    int new_width = state->drag_window_width;
    int new_height = state->drag_window_height;
    if ((state->resize_edges & ResizeLeft) != 0U) {
        const int change = std::clamp(dx, state->drag_window_width - kMaximumWidth,
            state->drag_window_width - kMinimumWidth);
        new_x += change;
        new_width -= change;
    } else if ((state->resize_edges & ResizeRight) != 0U) {
        new_width = std::clamp(state->drag_window_width + dx, kMinimumWidth, kMaximumWidth);
    }
    if ((state->resize_edges & ResizeTop) != 0U) {
        const int change = std::clamp(dy, state->drag_window_height - kMaximumHeight,
            state->drag_window_height - kMinimumHeight);
        new_y += change;
        new_height -= change;
    } else if ((state->resize_edges & ResizeBottom) != 0U) {
        new_height = std::clamp(state->drag_window_height + dy, kMinimumHeight, kMaximumHeight);
    }
    glfwSetWindowPos(window, new_x, new_y);
    glfwSetWindowSize(window, new_width, new_height);
}

void ScrollCallback(GLFWwindow* window, double x_offset, double y_offset) {
    ImGui_ImplGlfw_ScrollCallback(window, x_offset, y_offset);
    auto* state = static_cast<WindowState*>(glfwGetWindowUserPointer(window));
    if (!state || !state->language_menu_open || y_offset == 0.0) return;
    int height = 0;
    int width = 0;
    glfwGetWindowSize(window, &width, &height);
    state->language_menu_scroll = std::clamp(
        state->language_menu_scroll + (y_offset < 0.0 ? 1 : -1),
        0, MaximumLanguageScroll(height));
}

void KeyCallback(GLFWwindow* window, int key, int scancode, int action, int modifiers) {
    ImGui_ImplGlfw_KeyCallback(window, key, scancode, action, modifiers);
    if (action != GLFW_PRESS && action != GLFW_REPEAT) return;
    auto* state = static_cast<WindowState*>(glfwGetWindowUserPointer(window));
    if (!state || !state->language_menu_open) return;
    int width = 0;
    int height = 0;
    glfwGetWindowSize(window, &width, &height);
    if (key == GLFW_KEY_ESCAPE) {
        state->language_menu_open = false;
        state->language_highlight = -1;
    } else if (key == GLFW_KEY_UP || key == GLFW_KEY_DOWN) {
        if (state->language_highlight < 0) {
            state->language_highlight = static_cast<int>(
                app::LanguageOptionIndex(state->snapshot.language));
        }
        state->language_highlight = std::clamp(
            state->language_highlight + (key == GLFW_KEY_UP ? -1 : 1),
            0, static_cast<int>(app::kLanguageOptions.size()) - 1);
        EnsureLanguageVisible(*state, height);
    } else if ((key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) &&
               state->language_highlight >= 0) {
        SelectLanguage(*state, state->language_highlight);
    }
}

void CharCallback(GLFWwindow* window, unsigned int codepoint) {
    ImGui_ImplGlfw_CharCallback(window, codepoint);
}

void CursorEnterCallback(GLFWwindow* window, int entered) {
    ImGui_ImplGlfw_CursorEnterCallback(window, entered);
}

void FocusCallback(GLFWwindow* window, int focused) {
    ImGui_ImplGlfw_WindowFocusCallback(window, focused);
}

void SettingsCloseCallback(GLFWwindow* window) {
    glfwSetWindowShouldClose(window, GLFW_FALSE);
    auto* state = static_cast<WindowState*>(glfwGetWindowUserPointer(window));
    if (state) HideSettings(*state);
    else glfwHideWindow(window);
}

void RenderSettings(WindowState& state) {
    state.settings_renderer.new_frame();
    const ImGuiSettingsViewResult result = RenderImGuiSettingsView(state.settings_model);
    state.settings_model.language_menu_open = result.language_menu_open;
    state.settings_model.hotkey_capture_active = result.hotkey_capture_active;
    ImGui::Render();
    std::string error;
    if (!state.settings_renderer.present(ImGui::GetDrawData(), error)) {
        std::cerr << "OceanScribe ImGui settings render: " << error << '\n';
    }
    if (result.action != SettingsAction::NoAction) ApplySettingsAction(state, result.action);
    if (result.record_hotkey) {
        std::string hotkey_error;
        if (state.desktop.set_record_hotkey(*result.record_hotkey, hotkey_error)) {
            state.settings->record_hotkey = *result.record_hotkey;
            PersistSettings(state);
        } else {
            state.settings_model.notice = std::move(hotkey_error);
        }
    }
}

} // namespace

int RunDictationWindow(app::AppController& controller, app::AppSettings& settings) {
    glfwSetErrorCallback([](int, const char* description) {
        std::cerr << "GLFW: " << description << '\n';
    });
    if (!glfwInit()) {
        std::cerr << "Could not initialize GLFW. Is an X11 graphical session available?\n";
        return 1;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    glfwWindowHint(GLFW_FLOATING, GLFW_TRUE);
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    glfwWindowHint(GLFW_TRANSPARENT_FRAMEBUFFER, GLFW_TRUE);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHintString(GLFW_X11_CLASS_NAME, "oceanscribe");
    glfwWindowHintString(GLFW_X11_INSTANCE_NAME, "oceanscribe");
    GLFWwindow* window = glfwCreateWindow(kDefaultWidth, kDefaultHeight, "OceanScribe", nullptr, nullptr);
    if (!window) {
        glfwTerminate();
        return 1;
    }
    glfwSetWindowSizeLimits(window, kMinimumWidth, kMinimumHeight, kMaximumWidth, kMaximumHeight);
    ConfigureOverlayWindow(window);

    glfwWindowHint(GLFW_DECORATED, GLFW_TRUE);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    // Keep the native settings window above the always-on-top overlay while it
    // is open. It still retains the window manager's normal title bar/chrome.
    glfwWindowHint(GLFW_FLOATING, GLFW_TRUE);
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_TRUE);
    glfwWindowHint(GLFW_TRANSPARENT_FRAMEBUFFER, GLFW_FALSE);
    GLFWwindow* settings_window = glfwCreateWindow(640, 742, "OceanScribe Settings", nullptr, window);
    if (!settings_window) {
        glfwDestroyWindow(window);
        glfwTerminate();
        return 1;
    }

    WindowState state;
    state.controller = &controller;
    state.window = window;
    state.settings_window = settings_window;
    state.settings = &settings;
    state.snapshot = controller.snapshot();
    std::string renderer_error;
    if (!state.renderer.initialize(window, renderer_error)) {
        std::cerr << renderer_error << '\n';
        glfwDestroyWindow(settings_window);
        glfwDestroyWindow(window);
        glfwTerminate();
        return 1;
    }

    if (!state.settings_renderer.initialize(settings_window, renderer_error, true)) {
        std::cerr << renderer_error << '\n';
        state.renderer.shutdown();
        glfwDestroyWindow(settings_window);
        glfwDestroyWindow(window);
        glfwTerminate();
        return 1;
    }

    std::string desktop_error;
    if (!state.desktop.initialize(
            glfwGetX11Window(window), settings.record_hotkey, desktop_error)) {
        std::cerr << desktop_error << '\n';
        state.settings_renderer.shutdown();
        state.renderer.shutdown();
        glfwDestroyWindow(settings_window);
        glfwDestroyWindow(window);
        glfwTerminate();
        return 1;
    }
    state.desktop.set_settings_window(glfwGetX11Window(settings_window));
    if (settings.overlay_size) {
        glfwSetWindowSize(
            window,
            std::clamp(settings.overlay_size->width, kMinimumWidth, kMaximumWidth),
            std::clamp(settings.overlay_size->height, kMinimumHeight, kMaximumHeight));
    }
    if (settings.overlay_position) {
        glfwSetWindowPos(window, settings.overlay_position->x, settings.overlay_position->y);
    }

    glfwSetWindowUserPointer(window, &state);
    glfwSetMouseButtonCallback(window, MouseButtonCallback);
    glfwSetCursorPosCallback(window, CursorPositionCallback);
    glfwSetScrollCallback(window, ScrollCallback);
    glfwSetKeyCallback(window, KeyCallback);
    glfwSetCharCallback(window, CharCallback);
    glfwSetCursorEnterCallback(window, CursorEnterCallback);
    glfwSetWindowFocusCallback(window, FocusCallback);
    glfwSetWindowUserPointer(settings_window, &state);
    glfwSetWindowCloseCallback(settings_window, SettingsCloseCallback);
    std::cerr << "OceanScribe is ready in the background. "
              << app::GlobalHotkeyName(settings.record_hotkey) << " toggles dictation; "
                 "Ctrl+Alt+Q quits.\n";

    while (!glfwWindowShouldClose(window)) {
        for (const auto command : state.desktop.poll_commands()) {
            switch (command) {
            case linux_x11::DesktopCommand::Toggle:
                if (state.session_active) {
                    const auto candidate = state.desktop.capture_target();
                    if (candidate.valid()) state.target = candidate;
                }
                ToggleDictation(state);
                break;
            case linux_x11::DesktopCommand::Accept:
                if (state.language_menu_open && state.language_highlight >= 0) {
                    SelectLanguage(state, state.language_highlight);
                } else {
                    if (state.session_active) {
                        const auto candidate = state.desktop.capture_target();
                        if (candidate.valid()) state.target = candidate;
                    }
                    ToggleDictation(state);
                }
                break;
            case linux_x11::DesktopCommand::Cancel:
                if (state.language_menu_open) {
                    state.language_menu_open = false;
                    state.language_highlight = -1;
                } else {
                    CancelDictation(state);
                }
                break;
            case linux_x11::DesktopCommand::Quit:
                glfwSetWindowShouldClose(window, GLFW_TRUE);
                break;
            }
        }

        if (state.session_active) {
            const auto candidate = state.desktop.capture_target();
            if (candidate.valid()) state.target = candidate;
        }
        controller.tick();
        state.snapshot = controller.snapshot();
        if (app::ReconcilePendingDeviceSettings(
                state.snapshot, state.pending_devices, settings, state.settings_model.notice)) {
            PersistSettings(state);
        }
        state.settings_model.settings = settings;
        state.settings_model.settings.language = state.snapshot.language;
        state.settings_model.settings.cleanup_mode = state.snapshot.cleanup_mode;
        state.settings_model.settings.asr_device = state.snapshot.asr_use_gpu
            ? app::ComputeDevice::Gpu : app::ComputeDevice::Cpu;
        state.settings_model.settings.rewrite_device = state.snapshot.rewrite_use_gpu
            ? app::ComputeDevice::Gpu : app::ComputeDevice::Cpu;
        state.settings_model.asr_model_name = state.snapshot.asr_model_name;
        state.settings_model.rewrite_model_name = state.snapshot.rewrite_model_name;
        state.settings_model.device_controls_enabled = app::CanSetComputeDevice(state.snapshot);
        UpdateOcean(state);

        if (state.session_active && state.snapshot.mode == app::DictationMode::Complete &&
            !state.snapshot.insertion_confirmation_required) {
            state.session_active = false;
            state.desktop.set_session_hotkeys(false);
            HideOverlay(state);
            InsertCompletedText(state, state.snapshot);
        } else if (state.session_active && state.snapshot.mode == app::DictationMode::Error) {
            state.session_active = false;
            state.desktop.set_session_hotkeys(false);
            HideOverlay(state);
        }

        if (glfwGetWindowAttrib(window, GLFW_VISIBLE)) RenderOverlay(state);
        if (glfwGetWindowAttrib(settings_window, GLFW_VISIBLE)) {
            RenderSettings(state);
        }
        glfwWaitEventsTimeout(1.0 / 60.0);
    }

    state.desktop.shutdown();
    state.settings_renderer.shutdown();
    state.renderer.shutdown();
    glfwDestroyWindow(settings_window);
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}

} // namespace oceanscribe::ui
