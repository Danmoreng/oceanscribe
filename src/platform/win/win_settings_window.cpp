#include "platform/win/win_settings_window.hpp"

#include "platform/win/resource.h"
#include "platform/win/win_imgui_renderer.hpp"
#include "ui/imgui_settings_view.hpp"

#include <utility>

#include <dwmapi.h>

#include "backends/imgui_impl_win32.h"
#include "imgui.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND window, UINT message, WPARAM w_param, LPARAM l_param);

namespace oceanscribe::win {

namespace {

constexpr wchar_t kSettingsClass[] = L"OceanScribeSettingsWindow";
constexpr int kLogicalWidth = 640;
constexpr int kLogicalHeight = 742;

} // namespace

struct WinSettingsWindow::Impl {
    HWND hwnd = nullptr;
    UINT dpi = 96;
    WinImGuiRenderer renderer;
    ui::SettingsViewModel model;
    std::function<void(ui::SettingsAction)> action_handler;
    std::function<void(app::GlobalHotkey)> hotkey_handler;
    bool language_menu_open = false;

    void apply_native_theme() const {
        if (!hwnd) return;
        const BOOL dark = model.settings.color_theme == app::ColorTheme::Dark;
        DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW);
    }

    void render() {
        if (!renderer.valid() || !hwnd) return;
        RECT client{};
        GetClientRect(hwnd, &client);
        const int width = client.right - client.left;
        const int height = client.bottom - client.top;
        if (width <= 0 || height <= 0) return;
        std::string error;
        if (!renderer.resize(width, height, error)) return;

        renderer.new_frame();
        ImGui::GetStyle().FontScaleDpi = static_cast<float>(dpi) / 96.0F;
        const ui::ImGuiSettingsViewResult result = ui::RenderImGuiSettingsView(model);
        language_menu_open = result.language_menu_open;
        model.hotkey_capture_active = result.hotkey_capture_active;
        ImGui::Render();
        if (!renderer.present(ImGui::GetDrawData(), error)) return;

        if (result.action == ui::SettingsAction::Close) {
            language_menu_open = false;
            model.hotkey_capture_active = false;
            ShowWindow(hwnd, SW_HIDE);
        } else if (result.action != ui::SettingsAction::NoAction && action_handler) {
            action_handler(result.action);
        }
        if (result.record_hotkey && hotkey_handler) hotkey_handler(*result.record_hotkey);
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
        case WM_SIZE:
            if (w_param != SIZE_MINIMIZED && self->renderer.valid()) {
                std::string error;
                self->renderer.resize(LOWORD(l_param), HIWORD(l_param), error);
                InvalidateRect(window, nullptr, FALSE);
            }
            return 0;
        case WM_DPICHANGED: {
            self->dpi = HIWORD(w_param);
            const auto* suggested = reinterpret_cast<RECT*>(l_param);
            if (suggested) {
                SetWindowPos(
                    window, nullptr,
                    suggested->left, suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
            }
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        case WM_CLOSE:
            self->language_menu_open = false;
            self->model.hotkey_capture_active = false;
            ShowWindow(window, SW_HIDE);
            return 0;
        case WM_DESTROY:
            self->renderer.shutdown();
            self->hwnd = nullptr;
            return 0;
        default:
            break;
        }
        if (imgui_handled) return 1;
        return DefWindowProcW(window, message, w_param, l_param);
    }
};

WinSettingsWindow::WinSettingsWindow() : impl_(std::make_unique<Impl>()) {}

WinSettingsWindow::~WinSettingsWindow() {
    if (impl_->hwnd) DestroyWindow(impl_->hwnd);
}

bool WinSettingsWindow::create(HINSTANCE instance, std::string& error) {
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.hInstance = instance;
    window_class.lpfnWndProc = Impl::WindowProc;
    window_class.lpszClassName = kSettingsClass;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_OCEANSCRIBE));
    window_class.hIconSm = static_cast<HICON>(LoadImageW(
        instance, MAKEINTRESOURCEW(IDI_OCEANSCRIBE), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    if (!RegisterClassExW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        error = "Could not register the OceanScribe settings window.";
        return false;
    }

    impl_->dpi = GetDpiForSystem();
    RECT rect{
        0, 0,
        MulDiv(kLogicalWidth, static_cast<int>(impl_->dpi), 96),
        MulDiv(kLogicalHeight, static_cast<int>(impl_->dpi), 96),
    };
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectExForDpi(&rect, style, FALSE, 0, impl_->dpi);
    impl_->hwnd = CreateWindowExW(
        0, kSettingsClass, L"OceanScribe Settings", style,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rect.right - rect.left, rect.bottom - rect.top,
        nullptr, nullptr, instance, impl_.get());
    if (!impl_->hwnd) {
        error = "Could not create the OceanScribe settings window.";
        return false;
    }

    RECT client{};
    GetClientRect(impl_->hwnd, &client);
    if (!impl_->renderer.initialize(
            impl_->hwnd, client.right - client.left, client.bottom - client.top, error)) {
        return false;
    }
    impl_->apply_native_theme();
    return true;
}

void WinSettingsWindow::set_action_handler(
    std::function<void(ui::SettingsAction)> handler) {
    impl_->action_handler = std::move(handler);
}

void WinSettingsWindow::set_hotkey_handler(
    std::function<void(app::GlobalHotkey)> handler) {
    impl_->hotkey_handler = std::move(handler);
}

void WinSettingsWindow::update(ui::SettingsViewModel model) {
    const app::ColorTheme previous_theme = impl_->model.settings.color_theme;
    model.hotkey_capture_active = impl_->model.hotkey_capture_active;
    impl_->model = std::move(model);
    if (impl_->model.settings.color_theme != previous_theme) impl_->apply_native_theme();
    if (visible()) InvalidateRect(impl_->hwnd, nullptr, FALSE);
}

void WinSettingsWindow::show() {
    if (!impl_->hwnd) return;
    ShowWindow(impl_->hwnd, IsIconic(impl_->hwnd) ? SW_RESTORE : SW_SHOW);
    SetWindowPos(
        impl_->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    BringWindowToTop(impl_->hwnd);
    SetForegroundWindow(impl_->hwnd);
    SetActiveWindow(impl_->hwnd);
    SetFocus(impl_->hwnd);
    InvalidateRect(impl_->hwnd, nullptr, FALSE);
}

void WinSettingsWindow::hide() {
    if (!impl_->hwnd) return;
    impl_->language_menu_open = false;
    impl_->model.hotkey_capture_active = false;
    ShowWindow(impl_->hwnd, SW_HIDE);
}

HWND WinSettingsWindow::window() const { return impl_->hwnd; }

bool WinSettingsWindow::visible() const {
    return impl_->hwnd && IsWindowVisible(impl_->hwnd);
}

bool WinSettingsWindow::language_menu_open() const {
    return impl_->language_menu_open;
}

} // namespace oceanscribe::win
