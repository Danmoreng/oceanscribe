#include "ui/dictation_window.hpp"

#include "app/app_controller.hpp"
#include "app/settings.hpp"
#include "platform/linux/linux_imgui_renderer.hpp"
#include "platform/linux/linux_x11.hpp"
#include "ui/imgui_overlay_view.hpp"
#include "ui/imgui_settings_view.hpp"
#include "ui/settings_actions.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <string>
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

enum ResizeEdge : unsigned int {
    ResizeNone = 0,
    ResizeLeft = 1U << 0,
    ResizeRight = 1U << 1,
    ResizeTop = 1U << 2,
    ResizeBottom = 1U << 3,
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
    OverlayViewState overlay_view;
    OverlayAnimationState animation;
    bool session_active = false;
    bool dragging = false;
    unsigned int resize_edges = ResizeNone;
    int drag_window_x = 0;
    int drag_window_y = 0;
    int drag_window_width = kDefaultWidth;
    int drag_window_height = kDefaultHeight;
    int drag_pointer_x = 0;
    int drag_pointer_y = 0;
    bool ocean_shader_error_reported = false;
};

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
        display,
        xwindow,
        window_type,
        XA_ATOM,
        32,
        PropModeReplace,
        reinterpret_cast<const unsigned char*>(&notification),
        1);

    const Atom state = XInternAtom(display, "_NET_WM_STATE", False);
    const std::array<Atom, 3> states{
        XInternAtom(display, "_NET_WM_STATE_ABOVE", False),
        XInternAtom(display, "_NET_WM_STATE_SKIP_TASKBAR", False),
        XInternAtom(display, "_NET_WM_STATE_SKIP_PAGER", False),
    };
    XChangeProperty(
        display,
        xwindow,
        state,
        XA_ATOM,
        32,
        PropModeReplace,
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
    event.xclient.data.l[0] = enabled ? 1 : 0;
    event.xclient.data.l[1] = static_cast<long>(above);
    event.xclient.data.l[3] = 1;
    XSendEvent(
        display,
        DefaultRootWindow(display),
        False,
        SubstructureRedirectMask | SubstructureNotifyMask,
        &event);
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

void SelectLanguage(WindowState& state, std::string language) {
    state.controller->set_language(std::move(language));
    state.settings->language = state.controller->snapshot().language;
    PersistSettings(state);
}

void ShowSettings(WindowState& state) {
    if (!state.settings_window) return;
    SetOverlayLanguageMenuOpen(
        state.overlay_view, false, state.snapshot, kDefaultHeight, 1.0F);
    SetWindowAbove(state.window, true);
    glfwShowWindow(state.settings_window);
    SetWindowAbove(state.settings_window, true);
    RaiseWindow(state.settings_window);
    glfwFocusWindow(state.settings_window);
}

void HideSettings(WindowState& state) {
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
    const SettingsActionResult result = ui::ApplySettingsAction(
        action,
        *state.controller,
        *state.settings,
        state.pending_devices);
    if (result.persist) PersistSettings(state);
}

void ShowNearTarget(WindowState& state) {
    int width = state.settings->overlay_size
        ? state.settings->overlay_size->width
        : kDefaultWidth;
    int height = state.settings->overlay_size
        ? state.settings->overlay_size->height
        : kDefaultHeight;
    width = std::clamp(width, kOverlayMinimumWidth, kOverlayMaximumWidth);
    height = std::clamp(height, kOverlayMinimumHeight, kOverlayMaximumHeight);
    int x = state.settings->overlay_position
        ? state.settings->overlay_position->x
        : state.target.anchor_x - width / 2;
    int y = state.settings->overlay_position
        ? state.settings->overlay_position->y
        : state.target.anchor_y - height - 20;

    int monitor_count = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&monitor_count);
    GLFWmonitor* chosen = glfwGetPrimaryMonitor();
    const int anchor_x = state.settings->overlay_position
        ? x + width / 2
        : state.target.anchor_x;
    const int anchor_y = state.settings->overlay_position
        ? y + height / 2
        : state.target.anchor_y;
    for (int index = 0; index < monitor_count; ++index) {
        int mx = 0;
        int my = 0;
        int mw = 0;
        int mh = 0;
        glfwGetMonitorWorkarea(monitors[index], &mx, &my, &mw, &mh);
        if (anchor_x >= mx && anchor_x < mx + mw &&
            anchor_y >= my && anchor_y < my + mh) {
            chosen = monitors[index];
            break;
        }
    }

    int mx = 0;
    int my = 0;
    int mw = width;
    int mh = height;
    if (chosen) glfwGetMonitorWorkarea(chosen, &mx, &my, &mw, &mh);
    width = std::min(width, std::max(kOverlayMinimumWidth, mw - 16));
    height = std::min(height, std::max(kOverlayMinimumHeight, mh - 16));
    if (!state.settings->overlay_position && y < my + 8) {
        y = state.target.anchor_y + 20;
    }
    x = std::clamp(x, mx + 8, std::max(mx + 8, mx + mw - width - 8));
    y = std::clamp(y, my + 8, std::max(my + 8, my + mh - height - 8));

    glfwSetWindowSize(state.window, width, height);
    glfwSetWindowPos(state.window, x, y);
    glfwShowWindow(state.window);
}

void HideOverlay(WindowState& state) {
    SetOverlayLanguageMenuOpen(
        state.overlay_view, false, state.snapshot, kDefaultHeight, 1.0F);
    state.dragging = false;
    state.resize_edges = ResizeNone;
    glfwHideWindow(state.window);
}

void InsertCompletedText(WindowState& state, const app::AppSnapshot& snapshot) {
    const std::string& text = app::TextForInsertion(snapshot);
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

void RenderOverlay(WindowState& state) {
    if (!state.renderer.valid()) return;
    int width = 0;
    int height = 0;
    glfwGetWindowSize(state.window, &width, &height);
    if (width <= 0 || height <= 0) return;

    OverlayViewModel model{
        state.snapshot,
        state.settings->overlay_appearance,
        state.settings->color_theme,
        app::GlobalHotkeyName(state.settings->record_hotkey),
        state.settings_model.notice,
        width,
        height,
        1.0F,
    };
    if (state.snapshot.mode == app::DictationMode::Recording ||
        state.snapshot.rewrite_in_progress) {
        std::string shader_error;
        model.visualizer_texture = state.renderer.render_audio_visualizer(
            MakeAudioVisualizerParams(state.animation, model), shader_error);
        model.flip_visualizer_vertically = true;
        if (model.visualizer_texture == ImTextureID_Invalid &&
            !shader_error.empty() && !state.ocean_shader_error_reported) {
            std::cerr << "OceanScribe 3D equalizer shader: " << shader_error << '\n';
            state.ocean_shader_error_reported = true;
        }
    }

    state.renderer.new_frame();
    const OverlayViewResult result = RenderImGuiOverlayView(model, state.overlay_view);
    ImGui::Render();
    std::string error;
    if (!state.renderer.present(ImGui::GetDrawData(), error)) {
        std::cerr << "OceanScribe ImGui render: " << error << '\n';
    }

    if (result.selected_language) SelectLanguage(state, *result.selected_language);
    if (result.open_settings) ShowSettings(state);
    if (result.accept) ToggleDictation(state);
    else if (result.cancel) CancelDictation(state);
}

unsigned int ResizeEdgesAt(GLFWwindow* window, double x, double y) {
    int width = 0;
    int height = 0;
    glfwGetWindowSize(window, &width, &height);
    unsigned int edges = ResizeNone;
    if (x < kOverlayResizeHitZone) edges |= ResizeLeft;
    if (x >= static_cast<double>(width) - kOverlayResizeHitZone) edges |= ResizeRight;
    if (y < kOverlayResizeHitZone) edges |= ResizeTop;
    if (y >= static_cast<double>(height) - kOverlayResizeHitZone) edges |= ResizeBottom;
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
        if (state->overlay_view.language_menu_open &&
            !state->overlay_view.language_menu.contains(cursor_x, cursor_y) &&
            !state->overlay_view.language_button.contains(cursor_x, cursor_y) &&
            !state->overlay_view.settings_button.contains(cursor_x, cursor_y)) {
            SetOverlayLanguageMenuOpen(
                state->overlay_view, false, state->snapshot, kDefaultHeight, 1.0F);
            state->dragging = false;
            state->resize_edges = ResizeNone;
            return;
        }
        state->resize_edges = ResizeEdgesAt(window, x, y);
        const bool over_button = state->overlay_view.language_button.contains(
                cursor_x, cursor_y) ||
            state->overlay_view.settings_button.contains(cursor_x, cursor_y);
        if (state->resize_edges == ResizeNone && y < kOverlayHeaderHeight &&
            !over_button && !state->overlay_view.language_menu_open) {
            state->dragging = state->desktop.pointer_position(
                state->drag_pointer_x, state->drag_pointer_y);
        } else if (state->resize_edges != ResizeNone &&
                   !state->desktop.pointer_position(
                       state->drag_pointer_x, state->drag_pointer_y)) {
            state->resize_edges = ResizeNone;
        }
        if (state->dragging || state->resize_edges != ResizeNone) {
            glfwGetWindowPos(window, &state->drag_window_x, &state->drag_window_y);
            glfwGetWindowSize(window, &state->drag_window_width, &state->drag_window_height);
        }
    } else if (action == GLFW_RELEASE) {
        if (state->dragging || state->resize_edges != ResizeNone) {
            PersistOverlayGeometry(*state);
        }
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
        const int change = std::clamp(
            dx,
            state->drag_window_width - kOverlayMaximumWidth,
            state->drag_window_width - kOverlayMinimumWidth);
        new_x += change;
        new_width -= change;
    } else if ((state->resize_edges & ResizeRight) != 0U) {
        new_width = std::clamp(
            state->drag_window_width + dx,
            kOverlayMinimumWidth,
            kOverlayMaximumWidth);
    }
    if ((state->resize_edges & ResizeTop) != 0U) {
        const int change = std::clamp(
            dy,
            state->drag_window_height - kOverlayMaximumHeight,
            state->drag_window_height - kOverlayMinimumHeight);
        new_y += change;
        new_height -= change;
    } else if ((state->resize_edges & ResizeBottom) != 0U) {
        new_height = std::clamp(
            state->drag_window_height + dy,
            kOverlayMinimumHeight,
            kOverlayMaximumHeight);
    }
    glfwSetWindowPos(window, new_x, new_y);
    glfwSetWindowSize(window, new_width, new_height);
}

void ScrollCallback(GLFWwindow* window, double x_offset, double y_offset) {
    ImGui_ImplGlfw_ScrollCallback(window, x_offset, y_offset);
    auto* state = static_cast<WindowState*>(glfwGetWindowUserPointer(window));
    if (!state || !state->overlay_view.language_menu_open || y_offset == 0.0) return;
    int width = 0;
    int height = 0;
    glfwGetWindowSize(window, &width, &height);
    ScrollOverlayLanguageMenu(
        state->overlay_view, y_offset < 0.0 ? 1 : -1, height, 1.0F);
}

void KeyCallback(GLFWwindow* window, int key, int scancode, int action, int modifiers) {
    ImGui_ImplGlfw_KeyCallback(window, key, scancode, action, modifiers);
    if (action != GLFW_PRESS && action != GLFW_REPEAT) return;
    auto* state = static_cast<WindowState*>(glfwGetWindowUserPointer(window));
    if (!state || !state->overlay_view.language_menu_open) return;
    int width = 0;
    int height = 0;
    glfwGetWindowSize(window, &width, &height);
    if (key == GLFW_KEY_ESCAPE) {
        SetOverlayLanguageMenuOpen(
            state->overlay_view, false, state->snapshot, height, 1.0F);
    } else if (key == GLFW_KEY_UP || key == GLFW_KEY_DOWN) {
        MoveOverlayLanguageHighlight(
            state->overlay_view,
            key == GLFW_KEY_UP ? -1 : 1,
            state->snapshot,
            height,
            1.0F);
    } else if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) {
        if (const auto language = SelectOverlayHighlightedLanguage(state->overlay_view)) {
            SelectLanguage(*state, *language);
        }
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
    state.settings_model.hotkey_capture_active = result.hotkey_capture_active;
    ImGui::Render();
    std::string error;
    if (!state.settings_renderer.present(ImGui::GetDrawData(), error)) {
        std::cerr << "OceanScribe ImGui settings render: " << error << '\n';
    }
    if (result.action != SettingsAction::NoAction) {
        ApplySettingsAction(state, result.action);
    }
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
    GLFWwindow* window = glfwCreateWindow(
        kDefaultWidth, kDefaultHeight, "OceanScribe", nullptr, nullptr);
    if (!window) {
        glfwTerminate();
        return 1;
    }
    glfwSetWindowSizeLimits(
        window,
        kOverlayMinimumWidth,
        kOverlayMinimumHeight,
        kOverlayMaximumWidth,
        kOverlayMaximumHeight);
    ConfigureOverlayWindow(window);

    glfwWindowHint(GLFW_DECORATED, GLFW_TRUE);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    glfwWindowHint(GLFW_FLOATING, GLFW_TRUE);
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_TRUE);
    glfwWindowHint(GLFW_TRANSPARENT_FRAMEBUFFER, GLFW_FALSE);
    GLFWwindow* settings_window = glfwCreateWindow(
        640, 742, "OceanScribe Settings", nullptr, window);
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
            std::clamp(
                settings.overlay_size->width,
                kOverlayMinimumWidth,
                kOverlayMaximumWidth),
            std::clamp(
                settings.overlay_size->height,
                kOverlayMinimumHeight,
                kOverlayMaximumHeight));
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
              << app::GlobalHotkeyName(settings.record_hotkey)
              << " toggles dictation; Ctrl+Alt+Q quits.\n";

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
                if (state.overlay_view.language_menu_open) {
                    if (const auto language =
                            SelectOverlayHighlightedLanguage(state.overlay_view)) {
                        SelectLanguage(state, *language);
                    }
                } else {
                    if (state.session_active) {
                        const auto candidate = state.desktop.capture_target();
                        if (candidate.valid()) state.target = candidate;
                    }
                    ToggleDictation(state);
                }
                break;
            case linux_x11::DesktopCommand::Cancel:
                if (state.overlay_view.language_menu_open) {
                    SetOverlayLanguageMenuOpen(
                        state.overlay_view, false, state.snapshot, kDefaultHeight, 1.0F);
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
                state.snapshot,
                state.pending_devices,
                settings,
                state.settings_model.notice)) {
            PersistSettings(state);
        }
        const bool hotkey_capture_active = state.settings_model.hotkey_capture_active;
        state.settings_model = BuildSettingsViewModel(
            state.snapshot, settings, state.settings_model.notice);
        state.settings_model.hotkey_capture_active = hotkey_capture_active;
        UpdateOverlayAnimation(state.animation, state.snapshot);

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
        if (glfwGetWindowAttrib(settings_window, GLFW_VISIBLE)) RenderSettings(state);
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
