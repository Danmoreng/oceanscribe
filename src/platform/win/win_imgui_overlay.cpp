#include "platform/win/win_overlay.hpp"

#include "platform/win/win_imgui_renderer.hpp"
#include "ui/imgui_overlay_view.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include <dwmapi.h>
#include <shellscalingapi.h>
#include <windowsx.h>

#include "backends/imgui_impl_win32.h"
#include "imgui.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND window, UINT message, WPARAM w_param, LPARAM l_param);

namespace oceanscribe::win {

namespace {

constexpr wchar_t kOverlayClass[] = L"OceanScribeImGuiOverlayWindow";
constexpr int kDefaultLogicalWidth = app::kDefaultOverlaySize.width;
constexpr int kDefaultLogicalHeight = app::kDefaultOverlaySize.height;

UINT EffectiveDpiForMonitor(HMONITOR monitor) {
    UINT horizontal = 96;
    UINT vertical = 96;
    if (monitor && SUCCEEDED(GetDpiForMonitor(
            monitor, MDT_EFFECTIVE_DPI, &horizontal, &vertical)) && horizontal != 0) {
        return horizontal;
    }
    const UINT system_dpi = GetDpiForSystem();
    return system_dpi == 0 ? 96 : system_dpi;
}

} // namespace

struct WinOverlay::Impl {
    HWND hwnd = nullptr;
    HINSTANCE instance = nullptr;
    UINT dpi = 96;
    WinImGuiRenderer renderer;
    app::AppSnapshot snapshot;
    app::OverlayAppearance appearance = app::OverlayAppearance::Solid;
    app::ColorTheme theme = app::ColorTheme::Dark;
    float content_scale = 1.0F;
    std::string notice;
    std::string hotkey_label = "Alt+R";
    std::function<void(std::string)> language_handler;
    std::function<void()> settings_handler;
    std::function<void()> accept_handler;
    std::function<void()> cancel_handler;
    std::function<void(POINT, SIZE)> geometry_handler;
    std::optional<POINT> preferred_position;
    std::optional<SIZE> preferred_size;
    ui::OverlayViewState view_state;
    ui::OverlayAnimationState animation;
    HWND language_menu_previous_foreground = nullptr;
    bool moving_window = false;
    POINT drag_start_cursor{};
    RECT drag_start_window{};
    bool ocean_shader_error_reported = false;

    float scale() const {
        return static_cast<float>(dpi) / 96.0F * content_scale;
    }
    float px(float value) const { return value * scale(); }

    void apply_language_menu_activation(bool open) {
        if (open) {
            language_menu_previous_foreground = GetForegroundWindow();
            if (language_menu_previous_foreground == hwnd) {
                language_menu_previous_foreground = nullptr;
            }
            LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style & ~WS_EX_NOACTIVATE);
            SetWindowPos(
                hwnd, nullptr, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
            SetForegroundWindow(hwnd);
            SetFocus(hwnd);
        } else {
            LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_NOACTIVATE);
            SetWindowPos(
                hwnd, nullptr, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
            if (language_menu_previous_foreground &&
                IsWindow(language_menu_previous_foreground)) {
                SetForegroundWindow(language_menu_previous_foreground);
            }
            language_menu_previous_foreground = nullptr;
        }
    }

    void set_language_menu_open(bool open) {
        if (view_state.language_menu_open == open) return;
        RECT client{};
        GetClientRect(hwnd, &client);
        ui::SetOverlayLanguageMenuOpen(
            view_state, open, snapshot, client.bottom - client.top, scale());
        apply_language_menu_activation(open);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void choose_highlighted_language() {
        const auto language = ui::SelectOverlayHighlightedLanguage(view_state);
        if (!language) return;
        apply_language_menu_activation(false);
        InvalidateRect(hwnd, nullptr, FALSE);
        if (language_handler) language_handler(*language);
    }

    void move_language_highlight(int delta) {
        RECT client{};
        GetClientRect(hwnd, &client);
        ui::MoveOverlayLanguageHighlight(
            view_state, delta, snapshot, client.bottom - client.top, scale());
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void apply_rounding() const {
        if (!hwnd) return;
        const int overlay_corner = 1;
        DwmSetWindowAttribute(hwnd, 33, &overlay_corner, sizeof(overlay_corner));
    }

    void notify_geometry() const {
        if (!geometry_handler || !hwnd) return;
        RECT rect{};
        if (!GetWindowRect(hwnd, &rect)) return;
        geometry_handler(
            POINT{rect.left, rect.top},
            SIZE{
                MulDiv(rect.right - rect.left, 96, static_cast<int>(dpi)),
                MulDiv(rect.bottom - rect.top, 96, static_cast<int>(dpi)),
            });
    }

    void render() {
        if (!renderer.valid()) return;
        RECT client{};
        GetClientRect(hwnd, &client);
        const int pixel_width = client.right - client.left;
        const int pixel_height = client.bottom - client.top;
        if (pixel_width <= 0 || pixel_height <= 0) return;
        std::string resize_error;
        if (!renderer.resize(pixel_width, pixel_height, resize_error)) {
            OutputDebugStringA(
                ("OceanScribe ImGui resize failed: " + resize_error + "\n").c_str());
            return;
        }

        ui::OverlayViewModel model{
            snapshot,
            appearance,
            theme,
            hotkey_label,
            notice,
            pixel_width,
            pixel_height,
            scale(),
        };
        if (snapshot.mode == app::DictationMode::Recording || snapshot.rewrite_in_progress) {
            std::string shader_error;
            model.visualizer_texture = renderer.render_audio_visualizer(
                ui::MakeAudioVisualizerParams(animation, model), shader_error);
            if (model.visualizer_texture == ImTextureID_Invalid && !shader_error.empty() &&
                !ocean_shader_error_reported) {
                OutputDebugStringA(
                    ("OceanScribe equalizer shader: " + shader_error + "\n").c_str());
                ocean_shader_error_reported = true;
            }
        }

        renderer.new_frame();
        ImGui::GetStyle().FontScaleDpi = scale();
        const bool menu_was_open = view_state.language_menu_open;
        const ui::OverlayViewResult result = ui::RenderImGuiOverlayView(model, view_state);
        const bool menu_is_open = view_state.language_menu_open;
        if (menu_is_open != menu_was_open) {
            view_state.language_menu_open = menu_was_open;
            set_language_menu_open(menu_is_open);
        }
        ImGui::Render();
        std::string present_error;
        if (!renderer.present(ImGui::GetDrawData(), present_error)) {
            OutputDebugStringA(
                ("OceanScribe ImGui present failed: " + present_error + "\n").c_str());
        }

        if (result.selected_language && language_handler) {
            language_handler(*result.selected_language);
        }
        if (result.open_settings && settings_handler) settings_handler();
        if (result.accept && accept_handler) accept_handler();
        else if (result.cancel && cancel_handler) cancel_handler();
    }

    static LRESULT CALLBACK WindowProc(
        HWND window, UINT message, WPARAM w_param, LPARAM l_param) {
        Impl* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(l_param);
            self = create ? static_cast<Impl*>(create->lpCreateParams) : nullptr;
            if (self) {
                self->hwnd = window;
                SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            }
        }
        if (!self) return DefWindowProcW(window, message, w_param, l_param);

        self->renderer.make_current();
        const bool imgui_handled = ImGui::GetCurrentContext() &&
            ImGui_ImplWin32_WndProcHandler(window, message, w_param, l_param);

        switch (message) {
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            BeginPaint(window, &paint);
            self->render();
            EndPaint(window, &paint);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEACTIVATE:
            return self->view_state.language_menu_open ? MA_ACTIVATE : MA_NOACTIVATE;
        case WM_NCCALCSIZE:
            if (w_param) return 0;
            break;
        case WM_NCPAINT:
            return 0;
        case WM_NCHITTEST: {
            RECT window_rect{};
            GetWindowRect(window, &window_rect);
            const int screen_x = GET_X_LPARAM(l_param);
            const int screen_y = GET_Y_LPARAM(l_param);
            const int resize = std::max(
                4,
                static_cast<int>(self->px(ui::kOverlayResizeHitZone)));
            const bool left = screen_x < window_rect.left + resize;
            const bool right = screen_x >= window_rect.right - resize;
            const bool top = screen_y < window_rect.top + resize;
            const bool bottom = screen_y >= window_rect.bottom - resize;
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;

            POINT client_point{screen_x, screen_y};
            ScreenToClient(window, &client_point);
            if (!self->view_state.language_menu_open &&
                client_point.y < static_cast<LONG>(self->px(ui::kOverlayHeaderHeight)) &&
                !self->view_state.language_button.contains(
                    static_cast<float>(client_point.x), static_cast<float>(client_point.y)) &&
                !self->view_state.settings_button.contains(
                    static_cast<float>(client_point.x), static_cast<float>(client_point.y))) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_GETMINMAXINFO: {
            auto* limits = reinterpret_cast<MINMAXINFO*>(l_param);
            limits->ptMinTrackSize.x = MulDiv(
                static_cast<int>(std::lround(
                    static_cast<float>(ui::kOverlayMinimumWidth) * self->content_scale)),
                static_cast<int>(self->dpi),
                96);
            limits->ptMinTrackSize.y = MulDiv(
                static_cast<int>(std::lround(
                    static_cast<float>(ui::kOverlayMinimumHeight) * self->content_scale)),
                static_cast<int>(self->dpi),
                96);
            limits->ptMaxTrackSize.x = MulDiv(
                ui::kOverlayMaximumWidth, static_cast<int>(self->dpi), 96);
            limits->ptMaxTrackSize.y = MulDiv(
                ui::kOverlayMaximumHeight, static_cast<int>(self->dpi), 96);
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(l_param) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_DPICHANGED: {
            self->dpi = static_cast<UINT>(HIWORD(w_param));
            const RECT* suggested = reinterpret_cast<const RECT*>(l_param);
            if (suggested) {
                SetWindowPos(
                    window,
                    HWND_TOPMOST,
                    suggested->left,
                    suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOACTIVATE);
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            const float x = static_cast<float>(GET_X_LPARAM(l_param));
            const float y = static_cast<float>(GET_Y_LPARAM(l_param));
            if (self->view_state.language_menu_open &&
                !self->view_state.language_menu.contains(x, y) &&
                !self->view_state.language_button.contains(x, y) &&
                !self->view_state.settings_button.contains(x, y)) {
                self->set_language_menu_open(false);
                return 0;
            }
            if (y < self->px(ui::kOverlayHeaderHeight) &&
                !self->view_state.language_button.contains(x, y) &&
                !self->view_state.settings_button.contains(x, y) &&
                !self->view_state.language_menu_open) {
                self->moving_window = true;
                GetCursorPos(&self->drag_start_cursor);
                GetWindowRect(window, &self->drag_start_window);
                SetCapture(window);
                return 0;
            }
            break;
        }
        case WM_ENTERSIZEMOVE:
            self->moving_window = true;
            return 0;
        case WM_EXITSIZEMOVE:
            self->moving_window = false;
            self->notify_geometry();
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        case WM_MOUSEMOVE:
            if (self->moving_window && (w_param & MK_LBUTTON) != 0) {
                POINT cursor{};
                GetCursorPos(&cursor);
                SetWindowPos(
                    window,
                    HWND_TOPMOST,
                    self->drag_start_window.left + cursor.x - self->drag_start_cursor.x,
                    self->drag_start_window.top + cursor.y - self->drag_start_cursor.y,
                    0,
                    0,
                    SWP_NOSIZE | SWP_NOACTIVATE);
                return 0;
            }
            break;
        case WM_LBUTTONUP:
            if (self->moving_window) {
                self->moving_window = false;
                ReleaseCapture();
                self->notify_geometry();
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            self->moving_window = false;
            break;
        case WM_MOUSEWHEEL:
            if (self->view_state.language_menu_open) {
                RECT client{};
                GetClientRect(window, &client);
                ui::ScrollOverlayLanguageMenu(
                    self->view_state,
                    -GET_WHEEL_DELTA_WPARAM(w_param) / WHEEL_DELTA,
                    client.bottom - client.top,
                    self->scale());
                InvalidateRect(window, nullptr, FALSE);
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (self->view_state.language_menu_open) {
                if (w_param == VK_ESCAPE) self->set_language_menu_open(false);
                else if (w_param == VK_UP) self->move_language_highlight(-1);
                else if (w_param == VK_DOWN) self->move_language_highlight(1);
                else if (w_param == VK_RETURN) self->choose_highlighted_language();
                return 0;
            }
            break;
        case WM_KILLFOCUS:
            if (self->view_state.language_menu_open) self->set_language_menu_open(false);
            break;
        case WM_SIZE:
            if (w_param != SIZE_MINIMIZED && self->renderer.valid()) {
                std::string error;
                self->renderer.resize(LOWORD(l_param), HIWORD(l_param), error);
            }
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            self->hwnd = nullptr;
            break;
        }
        if (imgui_handled) return 1;
        return DefWindowProcW(window, message, w_param, l_param);
    }
};

WinOverlay::WinOverlay() : impl_(std::make_unique<Impl>()) {}

WinOverlay::~WinOverlay() {
    impl_->renderer.shutdown();
    if (impl_->hwnd) DestroyWindow(impl_->hwnd);
}

bool WinOverlay::create(HINSTANCE instance, std::string& error) {
    impl_->instance = instance;
    WNDCLASSEXW overlay_class{};
    overlay_class.cbSize = sizeof(overlay_class);
    overlay_class.hInstance = instance;
    overlay_class.lpfnWndProc = Impl::WindowProc;
    overlay_class.lpszClassName = kOverlayClass;
    overlay_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&overlay_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        error = "Could not register the OceanScribe ImGui overlay window.";
        return false;
    }

    impl_->hwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
        kOverlayClass,
        L"OceanScribe",
        WS_POPUP | WS_THICKFRAME,
        0, 0, kDefaultLogicalWidth, kDefaultLogicalHeight,
        nullptr, nullptr, instance, impl_.get());
    if (!impl_->hwnd) {
        error = "Could not create the OceanScribe ImGui overlay window.";
        return false;
    }

    impl_->dpi = GetDpiForWindow(impl_->hwnd);
    RECT client{};
    GetClientRect(impl_->hwnd, &client);
    if (!impl_->renderer.initialize(
            impl_->hwnd, client.right - client.left, client.bottom - client.top, error)) {
        return false;
    }
    impl_->apply_rounding();
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(impl_->hwnd, 20, &dark, sizeof(dark));
    return true;
}

void WinOverlay::set_language_handler(std::function<void(std::string)> handler) {
    impl_->language_handler = std::move(handler);
}

void WinOverlay::set_settings_handler(std::function<void()> handler) {
    impl_->settings_handler = std::move(handler);
}

void WinOverlay::set_accept_handler(std::function<void()> handler) {
    impl_->accept_handler = std::move(handler);
}

void WinOverlay::set_cancel_handler(std::function<void()> handler) {
    impl_->cancel_handler = std::move(handler);
}

void WinOverlay::set_geometry_handler(std::function<void(POINT, SIZE)> handler) {
    impl_->geometry_handler = std::move(handler);
}

void WinOverlay::set_preferred_position(std::optional<POINT> position) {
    impl_->preferred_position = position;
}

void WinOverlay::set_preferred_size(std::optional<SIZE> size) {
    impl_->preferred_size = size;
}

void WinOverlay::set_appearance(app::OverlayAppearance appearance) {
    impl_->appearance = appearance;
    if (visible()) InvalidateRect(impl_->hwnd, nullptr, FALSE);
}

void WinOverlay::set_theme(app::ColorTheme theme) {
    impl_->theme = theme;
    const BOOL dark = theme == app::ColorTheme::Dark;
    if (impl_->hwnd) DwmSetWindowAttribute(impl_->hwnd, 20, &dark, sizeof(dark));
    if (visible()) InvalidateRect(impl_->hwnd, nullptr, FALSE);
}

void WinOverlay::set_content_scale(float scale) {
    const float previous = impl_->content_scale;
    impl_->content_scale = std::clamp(scale, 1.0F, 1.5F);
    if (!visible()) return;

    RECT rect{};
    if (GetWindowRect(impl_->hwnd, &rect) && previous > 0.0F) {
        const float ratio = impl_->content_scale / previous;
        const int minimum_width = MulDiv(
            static_cast<int>(std::lround(
                static_cast<float>(ui::kOverlayMinimumWidth) * impl_->content_scale)),
            static_cast<int>(impl_->dpi),
            96);
        const int minimum_height = MulDiv(
            static_cast<int>(std::lround(
                static_cast<float>(ui::kOverlayMinimumHeight) * impl_->content_scale)),
            static_cast<int>(impl_->dpi),
            96);
        const int maximum_width = MulDiv(
            ui::kOverlayMaximumWidth, static_cast<int>(impl_->dpi), 96);
        const int maximum_height = MulDiv(
            ui::kOverlayMaximumHeight, static_cast<int>(impl_->dpi), 96);
        const int width = std::clamp(
            static_cast<int>(std::lround(
                static_cast<float>(rect.right - rect.left) * ratio)),
            minimum_width,
            maximum_width);
        const int height = std::clamp(
            static_cast<int>(std::lround(
                static_cast<float>(rect.bottom - rect.top) * ratio)),
            minimum_height,
            maximum_height);
        SetWindowPos(
            impl_->hwnd,
            HWND_TOPMOST,
            rect.left,
            rect.top,
            width,
            height,
            SWP_NOACTIVATE);
    }
    InvalidateRect(impl_->hwnd, nullptr, FALSE);
}

void WinOverlay::update(const app::AppSnapshot& snapshot, std::string notice) {
    impl_->snapshot = snapshot;
    impl_->notice = std::move(notice);
    if (snapshot.mode != app::DictationMode::Recording && !snapshot.rewrite_in_progress) {
        impl_->animation = {};
    }
    if (visible() && !impl_->moving_window) InvalidateRect(impl_->hwnd, nullptr, FALSE);
}

void WinOverlay::show_near(const TargetContext& target) {
    const POINT placement_anchor = impl_->preferred_position.value_or(target.anchor);
    HMONITOR monitor = MonitorFromPoint(placement_anchor, MONITOR_DEFAULTTONEAREST);
    impl_->dpi = EffectiveDpiForMonitor(monitor);
    SIZE logical_size = impl_->preferred_size.value_or(
        SIZE{kDefaultLogicalWidth, kDefaultLogicalHeight});
    logical_size.cx = std::max(
        logical_size.cx,
        static_cast<LONG>(std::lround(
            static_cast<float>(ui::kOverlayMinimumWidth) * impl_->content_scale)));
    logical_size.cy = std::max(
        logical_size.cy,
        static_cast<LONG>(std::lround(
            static_cast<float>(ui::kOverlayMinimumHeight) * impl_->content_scale)));
    int width = MulDiv(logical_size.cx, static_cast<int>(impl_->dpi), 96);
    int height = MulDiv(logical_size.cy, static_cast<int>(impl_->dpi), 96);
    const int gap = MulDiv(target.caret_anchor ? 12 : 20, static_cast<int>(impl_->dpi), 96);

    MONITORINFO info{};
    info.cbSize = sizeof(info);
    GetMonitorInfoW(monitor, &info);
    width = std::min(width, static_cast<int>(info.rcWork.right - info.rcWork.left) - 16);
    height = std::min(height, static_cast<int>(info.rcWork.bottom - info.rcWork.top) - 16);
    int x = impl_->preferred_position ? impl_->preferred_position->x : target.anchor.x - width / 2;
    int y = impl_->preferred_position ? impl_->preferred_position->y : target.anchor.y - height - gap;
    if (!impl_->preferred_position && y < info.rcWork.top) y = target.anchor.y + gap;
    x = std::clamp(
        x,
        static_cast<int>(info.rcWork.left) + 8,
        static_cast<int>(info.rcWork.right) - width - 8);
    y = std::clamp(
        y,
        static_cast<int>(info.rcWork.top) + 8,
        static_cast<int>(info.rcWork.bottom) - height - 8);

    SetWindowPos(
        impl_->hwnd, HWND_TOPMOST, x, y, width, height,
        SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(impl_->hwnd, nullptr, FALSE);
    UpdateWindow(impl_->hwnd);
}

void WinOverlay::hide() {
    if (impl_->view_state.language_menu_open) impl_->set_language_menu_open(false);
    if (impl_->hwnd) ShowWindow(impl_->hwnd, SW_HIDE);
}

void WinOverlay::set_hotkey_label(std::string label) {
    impl_->hotkey_label = std::move(label);
    if (visible()) InvalidateRect(impl_->hwnd, nullptr, FALSE);
}

HWND WinOverlay::window() const { return impl_->hwnd; }

bool WinOverlay::visible() const {
    return impl_->hwnd && IsWindowVisible(impl_->hwnd);
}

bool WinOverlay::language_menu_open() const {
    return impl_->view_state.language_menu_open;
}

void WinOverlay::animation_frame() {
    if (!visible()) return;
    ui::UpdateOverlayAnimation(impl_->animation, impl_->snapshot);
    InvalidateRect(impl_->hwnd, nullptr, FALSE);
    UpdateWindow(impl_->hwnd);
}

} // namespace oceanscribe::win
