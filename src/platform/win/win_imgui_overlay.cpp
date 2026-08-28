#include "platform/win/win_overlay.hpp"

#include "app/language_catalog.hpp"
#include "platform/win/win_imgui_renderer.hpp"
#include "ui/audio_visualizer.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string_view>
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
constexpr int kMinimumLogicalWidth = 560;
constexpr int kMinimumLogicalHeight = 180;
constexpr int kMaximumLogicalWidth = 1600;
constexpr int kMaximumLogicalHeight = 900;
constexpr float kHeaderHeight = 42.0F;
constexpr float kFooterHeight = 44.0F;
constexpr float kPanelRadius = 18.0F;
constexpr float kResizeHitZone = 8.0F;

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

const Palette& PaletteFor(app::ColorTheme theme) {
    return theme == app::ColorTheme::Light ? kLightPalette : kDarkPalette;
}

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

ImVec4 ToVec4(ImU32 color) { return ImGui::ColorConvertU32ToFloat4(color); }

} // namespace

struct WinOverlay::Impl {
    HWND hwnd = nullptr;
    HINSTANCE instance = nullptr;
    UINT dpi = 96;
    WinImGuiRenderer renderer;
    app::AppSnapshot snapshot;
    app::OverlayAppearance appearance = app::OverlayAppearance::Solid;
    app::ColorTheme theme = app::ColorTheme::Dark;
    std::string notice;
    std::string hotkey_label = "Alt+R";
    std::function<void(std::string)> language_handler;
    std::function<void()> settings_handler;
    std::function<void()> accept_handler;
    std::function<void()> cancel_handler;
    std::function<void(POINT, SIZE)> geometry_handler;
    std::optional<POINT> preferred_position;
    std::optional<SIZE> preferred_size;
    bool language_menu_open = false;
    int language_menu_scroll = 0;
    int language_highlight = -1;
    HWND language_menu_previous_foreground = nullptr;
    bool moving_window = false;
    POINT drag_start_cursor{};
    RECT drag_start_window{};
    RECT language_button_pixels{};
    RECT settings_button_pixels{};
    RECT language_menu_pixels{};
    float ocean_low_level = 0.0F;
    float ocean_mid_level = 0.0F;
    protocol::AudioSpectrum spectrum_bands{};
    float ocean_phase = 0.0F;
    float animation_refresh_rate = 60.0F;
    std::chrono::steady_clock::time_point ocean_last_frame{};
    bool ocean_shader_error_reported = false;

    float scale() const { return static_cast<float>(dpi) / 96.0F; }
    float px(float value) const { return value * scale(); }

    int visible_language_rows() const {
        RECT client{};
        if (!hwnd || !GetClientRect(hwnd, &client)) return 6;
        const float logical_height = static_cast<float>(client.bottom) / scale();
        return std::clamp(static_cast<int>((logical_height - 74.0F) / 34.0F), 3, 7);
    }

    int maximum_language_scroll() const {
        return std::max(
            0, static_cast<int>(app::kLanguageOptions.size()) - visible_language_rows());
    }

    void ensure_language_visible(int option) {
        if (option < language_menu_scroll) language_menu_scroll = option;
        if (option >= language_menu_scroll + visible_language_rows()) {
            language_menu_scroll = option - visible_language_rows() + 1;
        }
        language_menu_scroll = std::clamp(
            language_menu_scroll, 0, maximum_language_scroll());
    }

    void choose_language(int option) {
        if (option < 0 || option >= static_cast<int>(app::kLanguageOptions.size())) return;
        if (language_handler) language_handler(std::string(app::kLanguageOptions[option].code));
        set_language_menu_open(false);
    }

    void set_language_menu_open(bool open) {
        if (language_menu_open == open) return;
        language_menu_open = open;
        if (open) {
            language_highlight = static_cast<int>(app::LanguageOptionIndex(snapshot.language));
            language_menu_scroll = std::clamp(
                language_highlight - 3, 0, maximum_language_scroll());
            language_menu_previous_foreground = GetForegroundWindow();
            if (language_menu_previous_foreground == hwnd) {
                language_menu_previous_foreground = nullptr;
            }
            LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style & ~WS_EX_NOACTIVATE);
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
            SetForegroundWindow(hwnd);
            SetFocus(hwnd);
        } else {
            LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_NOACTIVATE);
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
            if (language_menu_previous_foreground &&
                IsWindow(language_menu_previous_foreground)) {
                SetForegroundWindow(language_menu_previous_foreground);
            }
            language_menu_previous_foreground = nullptr;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void move_language_highlight(int delta) {
        if (language_highlight < 0) {
            language_highlight = static_cast<int>(app::LanguageOptionIndex(snapshot.language));
        }
        language_highlight = std::clamp(
            language_highlight + delta,
            0,
            static_cast<int>(app::kLanguageOptions.size()) - 1);
        ensure_language_visible(language_highlight);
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

    void draw_keycap(
        ImDrawList* draw_list,
        const Palette& palette,
        ImVec2 position,
        float width,
        std::string_view key) const {
        const ImVec2 maximum(position.x + px(width), position.y + px(26.0F));
        draw_list->AddRectFilled(position, maximum, palette.elevated, px(8.0F));
        const ImVec2 text_size = ImGui::CalcTextSize(key.data(), key.data() + key.size());
        draw_list->AddText(
            ImVec2(position.x + (px(width) - text_size.x) * 0.5F,
                   position.y + (px(26.0F) - text_size.y) * 0.5F),
            palette.text,
            key.data(),
            key.data() + key.size());
    }

    bool footer_action_button(
        const char* id,
        std::string_view key,
        const char* label,
        ImVec2 position,
        ImVec2 size,
        float key_width,
        const Palette& palette) const {
        ImGui::SetCursorScreenPos(position);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, px(10.0F));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0F);
        ImGui::PushStyleColor(ImGuiCol_Button, ToVec4(palette.elevated));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ToVec4(palette.elevated_hover));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ToVec4(palette.selected));
        const bool clicked = ImGui::Button(id, size);
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 minimum = ImGui::GetItemRectMin();
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(2);

        const float key_height = px(20.0F);
        const ImVec2 key_minimum(
            minimum.x + px(8.0F), minimum.y + (size.y - key_height) * 0.5F);
        const ImVec2 key_maximum(key_minimum.x + px(key_width), key_minimum.y + key_height);
        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        draw_list->AddRectFilled(
            key_minimum, key_maximum, palette.footer, px(5.0F));

        ImFont* key_font = ImGui::GetIO().Fonts->Fonts.back();
        ImFont* label_font = ImGui::GetFont();
        const float key_font_size = px(11.5F);
        const float label_font_size = ImGui::GetFontSize();
        ImFontBaked* key_font_baked = key_font->GetFontBaked(key_font_size);
        ImFontBaked* label_font_baked = ImGui::GetFontBaked();
        const float label_top = minimum.y + (size.y - label_font_size) * 0.5F;
        const float shared_baseline = label_top + label_font_baked->Ascent;
        const ImVec2 key_text_size = key_font->CalcTextSizeA(
            key_font_size, px(1000.0F), 0.0F, key.data(), key.data() + key.size());
        draw_list->AddText(
            key_font, key_font_size,
            ImVec2(
                key_minimum.x + (px(key_width) - key_text_size.x) * 0.5F,
                shared_baseline - key_font_baked->Ascent),
            palette.text, key.data(), key.data() + key.size());

        draw_list->AddText(
            label_font, label_font_size,
            ImVec2(key_maximum.x + px(8.0F), label_top),
            palette.text, label);
        if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        return clicked;
    }

    float footer_action_button_width(const char* label, float key_width) const {
        return px(24.0F + key_width) + ImGui::CalcTextSize(label).x;
    }

    bool header_button(
        const char* id,
        const char* label,
        ImVec2 position,
        ImVec2 size,
        const Palette& palette,
        RECT& pixel_rect) const {
        ImGui::SetCursorScreenPos(position);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, px(8.0F));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(8.0F), 0.0F));
        ImGui::PushStyleColor(ImGuiCol_Button, ToVec4(palette.elevated));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ToVec4(palette.elevated_hover));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ToVec4(palette.selected));
        ImGui::PushStyleColor(ImGuiCol_Text, ToVec4(palette.muted));
        const bool clicked = ImGui::Button(id, size);
        const ImVec2 minimum = ImGui::GetItemRectMin();
        const ImVec2 maximum = ImGui::GetItemRectMax();
        pixel_rect = RECT{
            static_cast<LONG>(minimum.x), static_cast<LONG>(minimum.y),
            static_cast<LONG>(maximum.x), static_cast<LONG>(maximum.y)};
        const ImVec2 text = ImGui::CalcTextSize(label);
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(minimum.x + (size.x - text.x) * 0.5F,
                   minimum.y + (size.y - text.y) * 0.5F),
            palette.muted,
            label);
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(2);
        return clicked;
    }

    void render_language_menu(const Palette& palette, ImVec2 window_position, float width) {
        if (!language_menu_open) return;
        const int rows = visible_language_rows();
        const float menu_width = px(292.0F);
        const float menu_height = px(28.0F + 34.0F * static_cast<float>(rows));
        const ImVec2 menu_position(
            window_position.x + width - menu_width - px(22.0F),
            window_position.y + px(39.0F));
        language_menu_pixels = RECT{
            static_cast<LONG>(menu_position.x),
            static_cast<LONG>(menu_position.y),
            static_cast<LONG>(menu_position.x + menu_width),
            static_cast<LONG>(menu_position.y + menu_height)};
        ImGui::SetCursorScreenPos(menu_position);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, px(14.0F));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0F, px(14.0F)));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0F, 0.0F));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0F);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ToVec4(palette.menu));
        ImGui::PushStyleColor(ImGuiCol_Header, ToVec4(palette.selected));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ToVec4(palette.elevated_hover));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, ToVec4(palette.selected));
        ImGui::PushStyleColor(ImGuiCol_Text, ToVec4(palette.text));
        if (ImGui::BeginChild(
                "##language-menu",
                ImVec2(menu_width, menu_height),
                ImGuiChildFlags_AlwaysUseWindowPadding,
                ImGuiWindowFlags_NoScrollbar)) {
            for (int row = 0; row < rows; ++row) {
                const int option = language_menu_scroll + row;
                if (option >= static_cast<int>(app::kLanguageOptions.size())) break;
                const bool selected = option == language_highlight;
                const auto label = app::kLanguageOptions[static_cast<std::size_t>(option)].label;
                ImGui::PushID(option);
                if (ImGui::Selectable(
                        "##language-option", selected, ImGuiSelectableFlags_None,
                        ImVec2(0.0F, px(34.0F)))) {
                    choose_language(option);
                }
                const ImVec2 item_min = ImGui::GetItemRectMin();
                const ImVec2 text_size = ImGui::CalcTextSize(label.data(), label.data() + label.size());
                ImGui::GetWindowDrawList()->AddText(
                    ImVec2(item_min.x + px(14.0F),
                           item_min.y + (px(34.0F) - text_size.y) * 0.5F),
                    palette.text, label.data(), label.data() + label.size());
                if (ImGui::IsItemHovered()) language_highlight = option;
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar(4);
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
            OutputDebugStringA(("OceanScribe ImGui resize failed: " + resize_error + "\n").c_str());
            return;
        }

        ImTextureID equalizer_texture = ImTextureID_Invalid;
        if (snapshot.mode == app::DictationMode::Recording || snapshot.rewrite_in_progress) {
            std::string shader_error;
            equalizer_texture = renderer.render_audio_visualizer(
                ui::AudioVisualizerParams{
                    pixel_width,
                    std::max(1, pixel_height - static_cast<int>(px(kHeaderHeight + kFooterHeight))),
                    ocean_phase,
                    ocean_low_level,
                    ocean_mid_level,
                    spectrum_bands,
                    appearance,
                    theme,
                    snapshot.rewrite_in_progress,
                },
                shader_error);
            if (equalizer_texture == ImTextureID_Invalid && !shader_error.empty() &&
                !ocean_shader_error_reported) {
                OutputDebugStringA(("OceanScribe equalizer shader: " + shader_error + "\n").c_str());
                ocean_shader_error_reported = true;
            }
        }

        renderer.new_frame();
        ImGuiStyle& style = ImGui::GetStyle();
        style.FontScaleDpi = scale();
        style.WindowPadding = ImVec2(0.0F, 0.0F);
        style.WindowBorderSize = 0.0F;
        style.ChildBorderSize = 0.0F;
        style.PopupBorderSize = 0.0F;
        style.ScrollbarSize = px(6.0F);
        style.ScrollbarRounding = px(3.0F);
        const Palette& palette = PaletteFor(theme);
        style.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
        style.Colors[ImGuiCol_ScrollbarGrab] = ToVec4(palette.subtle);
        style.Colors[ImGuiCol_ScrollbarGrabHovered] = ToVec4(palette.muted);
        style.Colors[ImGuiCol_ScrollbarGrabActive] = ToVec4(palette.text);

        ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
        ImGui::SetNextWindowSize(ImVec2(
            static_cast<float>(pixel_width), static_cast<float>(pixel_height)));
        ImGui::Begin(
            "##oceanscribe-overlay",
            nullptr,
            ImGuiWindowFlags_NoDecoration |
                ImGuiWindowFlags_NoMove |
                ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_NoBackground |
                ImGuiWindowFlags_NoBringToFrontOnFocus |
                ImGuiWindowFlags_NoNavFocus);

        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        const ImVec2 origin = ImGui::GetWindowPos();
        const ImVec2 extent(
            origin.x + static_cast<float>(pixel_width),
            origin.y + static_cast<float>(pixel_height));
        const ImU32 panel = appearance == app::OverlayAppearance::Solid
            ? (theme == app::ColorTheme::Light
                ? IM_COL32(248, 250, 253, 255)
                : IM_COL32(14, 17, 23, 255))
            : palette.panel;
        draw_list->AddRectFilled(origin, extent, panel, px(kPanelRadius));

        const ImVec2 body_min(origin.x, origin.y + px(kHeaderHeight));
        const ImVec2 body_max(extent.x, extent.y - px(kFooterHeight));
        if (equalizer_texture != ImTextureID_Invalid) {
            draw_list->AddImage(equalizer_texture, body_min, body_max);
        }

        draw_list->AddCircleFilled(
            ImVec2(origin.x + px(24.0F), origin.y + px(21.0F)),
            px(4.0F),
            StatusColor(snapshot));
        draw_list->AddText(
            ImVec2(origin.x + px(37.0F), origin.y + px(12.0F)),
            palette.text,
            StatusLabel(snapshot));

        const std::string language = app::LanguageBadge(snapshot.language);
        const float language_width = px(language == "AUTO" ? 72.0F : 82.0F);
        const float settings_width = px(92.0F);
        const float right = extent.x - px(16.0F);
        const ImVec2 language_position(right - language_width, origin.y + px(7.0F));
        const ImVec2 settings_position(
            language_position.x - settings_width - px(8.0F), origin.y + px(7.0F));
        if (header_button(
                "##language", language.c_str(), language_position,
                ImVec2(language_width, px(28.0F)), palette, language_button_pixels)) {
            set_language_menu_open(!language_menu_open);
        }
        if (header_button(
                "##settings", "Settings", settings_position,
                ImVec2(settings_width, px(28.0F)), palette, settings_button_pixels)) {
            if (language_menu_open) set_language_menu_open(false);
            if (settings_handler) settings_handler();
        }

        const std::string display = DisplayText(snapshot);
        const std::string body = display.empty()
            ? PlaceholderText(snapshot, hotkey_label) : display;
        ImGui::SetCursorScreenPos(ImVec2(
            origin.x + px(20.0F),
            origin.y + px(kHeaderHeight + 10.0F)));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(2.0F), px(2.0F)));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(
            ImGuiCol_Text,
            ToVec4(snapshot.mode == app::DictationMode::Error
                ? IM_COL32(255, 186, 85, 255)
                : (display.empty() ? palette.muted : palette.text)));
        if (ImGui::BeginChild(
                "##transcript",
                ImVec2(
                    static_cast<float>(pixel_width) - px(40.0F),
                    static_cast<float>(pixel_height) - px(kHeaderHeight + kFooterHeight + 18.0F)),
                ImGuiChildFlags_None,
                ImGuiWindowFlags_NoBackground)) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() +
                static_cast<float>(pixel_width) - px(56.0F));
            ImGui::TextUnformatted(body.c_str());
            ImGui::PopTextWrapPos();
            if (snapshot.mode == app::DictationMode::Recording) {
                ImGui::SetScrollHereY(1.0F);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar();

        const float footer_top = extent.y - px(kFooterHeight);
        draw_list->AddRectFilled(
            ImVec2(origin.x, footer_top), extent, palette.footer,
            px(kPanelRadius), ImDrawFlags_RoundCornersBottom);
        const float key_y = footer_top + px(9.0F);
        bool accept_clicked = false;
        bool cancel_clicked = false;
        if (snapshot.mode == app::DictationMode::Recording) {
            const char* accept_label = snapshot.cleanup_mode == app::CleanupMode::Ai
                ? "Finish & clean up" : "Finish & insert";
            const float accept_width = footer_action_button_width(accept_label, 44.0F);
            const float cancel_width = footer_action_button_width("Cancel", 30.0F);
            accept_clicked = footer_action_button(
                "##accept-dictation", "Enter", accept_label,
                ImVec2(origin.x + px(14.0F), footer_top + px(6.0F)),
                ImVec2(accept_width, px(32.0F)), 44.0F, palette);
            cancel_clicked = footer_action_button(
                "##cancel-dictation", "Esc", "Cancel",
                ImVec2(extent.x - px(14.0F) - cancel_width, footer_top + px(6.0F)),
                ImVec2(cancel_width, px(32.0F)), 30.0F, palette);
        } else if (snapshot.mode == app::DictationMode::Finalizing) {
            draw_list->AddText(
                ImVec2(origin.x + px(20.0F), key_y + px(4.0F)), palette.muted,
                snapshot.rewrite_in_progress
                    ? "Cleaning up the complete dictation..."
                    : "Finalizing speech recognition...");
        } else if (snapshot.mode == app::DictationMode::Complete &&
                   snapshot.insertion_confirmation_required) {
            const float accept_width = footer_action_button_width("Insert text", 44.0F);
            const float cancel_width = footer_action_button_width("Discard", 30.0F);
            accept_clicked = footer_action_button(
                "##accept-dictation", "Enter", "Insert text",
                ImVec2(origin.x + px(14.0F), footer_top + px(6.0F)),
                ImVec2(accept_width, px(32.0F)), 44.0F, palette);
            cancel_clicked = footer_action_button(
                "##cancel-dictation", "Esc", "Discard",
                ImVec2(extent.x - px(14.0F) - cancel_width, footer_top + px(6.0F)),
                ImVec2(cancel_width, px(32.0F)), 30.0F, palette);
        } else {
            draw_keycap(
                draw_list, palette, ImVec2(origin.x + px(18.0F), key_y),
                112.0F, hotkey_label);
            const char* hint = notice.empty() ? "Start dictation" : notice.c_str();
            draw_list->AddText(
                ImVec2(origin.x + px(142.0F), key_y + px(4.0F)), palette.muted, hint);
        }

        render_language_menu(palette, origin, static_cast<float>(pixel_width));
        ImGui::End();
        ImGui::Render();
        std::string present_error;
        if (!renderer.present(ImGui::GetDrawData(), present_error)) {
            OutputDebugStringA(("OceanScribe ImGui present failed: " + present_error + "\n").c_str());
        }
        if (accept_clicked && accept_handler) accept_handler();
        else if (cancel_clicked && cancel_handler) cancel_handler();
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
            return self->language_menu_open ? MA_ACTIVATE : MA_NOACTIVATE;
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
            const int resize = std::max(4, static_cast<int>(self->px(kResizeHitZone)));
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
            if (!self->language_menu_open &&
                client_point.y < static_cast<LONG>(self->px(kHeaderHeight)) &&
                !PtInRect(&self->language_button_pixels, client_point) &&
                !PtInRect(&self->settings_button_pixels, client_point)) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_GETMINMAXINFO: {
            auto* limits = reinterpret_cast<MINMAXINFO*>(l_param);
            limits->ptMinTrackSize.x = MulDiv(
                kMinimumLogicalWidth, static_cast<int>(self->dpi), 96);
            limits->ptMinTrackSize.y = MulDiv(
                kMinimumLogicalHeight, static_cast<int>(self->dpi), 96);
            limits->ptMaxTrackSize.x = MulDiv(
                kMaximumLogicalWidth, static_cast<int>(self->dpi), 96);
            limits->ptMaxTrackSize.y = MulDiv(
                kMaximumLogicalHeight, static_cast<int>(self->dpi), 96);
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
                    window, HWND_TOPMOST,
                    suggested->left, suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOACTIVATE);
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            const POINT client_point{GET_X_LPARAM(l_param), GET_Y_LPARAM(l_param)};
            if (self->language_menu_open &&
                !PtInRect(&self->language_menu_pixels, client_point) &&
                !PtInRect(&self->language_button_pixels, client_point) &&
                !PtInRect(&self->settings_button_pixels, client_point)) {
                self->set_language_menu_open(false);
                return 0;
            }
            if (client_point.y < static_cast<LONG>(self->px(kHeaderHeight)) &&
                !PtInRect(&self->language_button_pixels, client_point) &&
                !PtInRect(&self->settings_button_pixels, client_point) &&
                !self->language_menu_open) {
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
                    window, HWND_TOPMOST,
                    self->drag_start_window.left + cursor.x - self->drag_start_cursor.x,
                    self->drag_start_window.top + cursor.y - self->drag_start_cursor.y,
                    0, 0,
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
            if (self->language_menu_open) {
                self->language_menu_scroll = std::clamp(
                    self->language_menu_scroll - GET_WHEEL_DELTA_WPARAM(w_param) / WHEEL_DELTA,
                    0,
                    self->maximum_language_scroll());
                InvalidateRect(window, nullptr, FALSE);
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (self->language_menu_open) {
                if (w_param == VK_ESCAPE) self->set_language_menu_open(false);
                else if (w_param == VK_UP) self->move_language_highlight(-1);
                else if (w_param == VK_DOWN) self->move_language_highlight(1);
                else if (w_param == VK_RETURN) self->choose_language(self->language_highlight);
                return 0;
            }
            break;
        case WM_KILLFOCUS:
            if (self->language_menu_open) self->set_language_menu_open(false);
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

void WinOverlay::update(const app::AppSnapshot& snapshot, std::string notice) {
    impl_->snapshot = snapshot;
    impl_->notice = std::move(notice);
    if (snapshot.mode != app::DictationMode::Recording && !snapshot.rewrite_in_progress) {
        impl_->ocean_low_level = 0.0F;
        impl_->ocean_mid_level = 0.0F;
        impl_->spectrum_bands.fill(0.0F);
        impl_->ocean_phase = 0.0F;
        impl_->ocean_last_frame = {};
    }
    if (visible() && !impl_->moving_window) InvalidateRect(impl_->hwnd, nullptr, FALSE);
}

void WinOverlay::show_near(const TargetContext& target) {
    const POINT placement_anchor = impl_->preferred_position.value_or(target.anchor);
    HMONITOR monitor = MonitorFromPoint(placement_anchor, MONITOR_DEFAULTTONEAREST);
    impl_->dpi = EffectiveDpiForMonitor(monitor);
    const SIZE logical_size = impl_->preferred_size.value_or(
        SIZE{kDefaultLogicalWidth, kDefaultLogicalHeight});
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
    x = std::clamp(x, static_cast<int>(info.rcWork.left) + 8,
                   static_cast<int>(info.rcWork.right) - width - 8);
    y = std::clamp(y, static_cast<int>(info.rcWork.top) + 8,
                   static_cast<int>(info.rcWork.bottom) - height - 8);

    SetWindowPos(
        impl_->hwnd, HWND_TOPMOST, x, y, width, height,
        SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(impl_->hwnd, nullptr, FALSE);
    UpdateWindow(impl_->hwnd);
}

void WinOverlay::hide() {
    if (impl_->language_menu_open) impl_->set_language_menu_open(false);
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

bool WinOverlay::language_menu_open() const { return impl_->language_menu_open; }

void WinOverlay::set_animation_refresh_rate(float refresh_rate) {
    impl_->animation_refresh_rate = std::clamp(refresh_rate, 30.0F, 500.0F);
}

void WinOverlay::animation_frame() {
    if (!visible()) return;
    if (impl_->snapshot.mode == app::DictationMode::Recording ||
        impl_->snapshot.rewrite_in_progress) {
        const auto now = std::chrono::steady_clock::now();
        float frame_seconds = 1.0F / impl_->animation_refresh_rate;
        if (impl_->ocean_last_frame.time_since_epoch().count() != 0) {
            frame_seconds = std::chrono::duration<float>(now - impl_->ocean_last_frame).count();
        }
        impl_->ocean_last_frame = now;
        frame_seconds = std::clamp(frame_seconds, 1.0F / 500.0F, 0.05F);
        const auto normalize_audio = [](float source) {
            const float decibels = 20.0F * std::log10(std::max(source, 0.00001F));
            const float normalized = std::clamp((decibels + 55.0F) / 43.0F, 0.0F, 1.0F);
            return normalized < 0.14F ? 0.0F : std::pow(normalized, 1.05F);
        };
        const bool cleanup = impl_->snapshot.rewrite_in_progress;
        const float low_target = cleanup
            ? 0.30F + 0.065F * std::sin(impl_->ocean_phase * 1.35F)
            : normalize_audio(impl_->snapshot.audio_rms);
        const float mid_target = cleanup
            ? 0.22F + 0.055F * std::sin(impl_->ocean_phase * 1.85F + 1.2F)
            : normalize_audio(impl_->snapshot.audio_peak * 0.35F);
        const float frame_count = frame_seconds * 240.0F;
        const auto smoothing = [frame_count](float current, float target) {
            const float per_frame = target >= current ? 0.065F : 0.012F;
            return 1.0F - std::pow(1.0F - per_frame, frame_count);
        };
        impl_->ocean_low_level +=
            (low_target - impl_->ocean_low_level) *
            smoothing(impl_->ocean_low_level, low_target);
        impl_->ocean_mid_level +=
            (mid_target - impl_->ocean_mid_level) *
            smoothing(impl_->ocean_mid_level, mid_target);
        const bool has_frequency_data = !cleanup && std::any_of(
            impl_->snapshot.audio_bands.begin(),
            impl_->snapshot.audio_bands.end(),
            [](float band) { return band > 0.01F; });
        for (std::size_t index = 0; index < impl_->spectrum_bands.size(); ++index) {
            const float position = static_cast<float>(index) /
                static_cast<float>(impl_->spectrum_bands.size() - 1);
            float target = impl_->snapshot.audio_bands[index];
            if (cleanup) {
                const float envelope = 0.58F + 0.42F *
                    std::sin(position * 3.14159265F);
                const float traveling = 0.5F + 0.5F *
                    std::sin(position * 9.0F - impl_->ocean_phase * 2.4F);
                target = (0.18F + 0.20F * traveling) * envelope;
            } else if (!has_frequency_data) {
                const float envelope = 0.52F + 0.48F *
                    std::sin(position * 3.14159265F);
                target = std::clamp(
                    (low_target * 0.78F + mid_target * 0.38F) * envelope,
                    0.0F,
                    1.0F);
            }
            impl_->spectrum_bands[index] += (target - impl_->spectrum_bands[index]) *
                smoothing(impl_->spectrum_bands[index], target);
        }
        const float visual_frame_count = frame_seconds * 60.0F;
        const float phase_step = cleanup
            ? visual_frame_count * 0.020F
            : visual_frame_count * 0.55F *
                (0.005F + (impl_->ocean_low_level + impl_->ocean_mid_level) * 0.04F);
        impl_->ocean_phase = std::fmod(impl_->ocean_phase + phase_step, 628.3185307F);
    }
    InvalidateRect(impl_->hwnd, nullptr, FALSE);
    UpdateWindow(impl_->hwnd);
}

} // namespace oceanscribe::win
