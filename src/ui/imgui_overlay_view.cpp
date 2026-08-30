#include "ui/imgui_overlay_view.hpp"

#include "app/language_catalog.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace oceanscribe::ui {

namespace {

constexpr float kPanelRadius = 18.0F;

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

std::string PlaceholderText(
    const app::AppSnapshot& snapshot,
    std::string_view hotkey_label) {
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

int VisibleLanguageRows(int pixel_height, float scale) {
    const float logical_height = static_cast<float>(pixel_height) / std::max(scale, 0.01F);
    return std::clamp(static_cast<int>((logical_height - 74.0F) / 34.0F), 3, 7);
}

int MaximumLanguageScroll(int pixel_height, float scale) {
    return std::max(
        0,
        static_cast<int>(app::kLanguageOptions.size()) -
            VisibleLanguageRows(pixel_height, scale));
}

void EnsureLanguageVisible(
    OverlayViewState& state,
    int pixel_height,
    float scale) {
    const int rows = VisibleLanguageRows(pixel_height, scale);
    if (state.language_highlight < state.language_menu_scroll) {
        state.language_menu_scroll = state.language_highlight;
    }
    if (state.language_highlight >= state.language_menu_scroll + rows) {
        state.language_menu_scroll = state.language_highlight - rows + 1;
    }
    state.language_menu_scroll = std::clamp(
        state.language_menu_scroll,
        0,
        MaximumLanguageScroll(pixel_height, scale));
}

void DrawKeycap(
    ImDrawList* draw_list,
    const Palette& palette,
    ImVec2 position,
    float width,
    std::string_view key,
    float scale) {
    const ImVec2 maximum(position.x + width, position.y + 26.0F * scale);
    draw_list->AddRectFilled(position, maximum, palette.elevated, 8.0F * scale);
    const ImVec2 text_size = ImGui::CalcTextSize(key.data(), key.data() + key.size());
    draw_list->AddText(
        ImVec2(
            position.x + (width - text_size.x) * 0.5F,
            position.y + (26.0F * scale - text_size.y) * 0.5F),
        palette.text,
        key.data(),
        key.data() + key.size());
}

bool FooterActionButton(
    const char* id,
    std::string_view key,
    const char* label,
    ImVec2 position,
    ImVec2 size,
    float key_width,
    const Palette& palette,
    float scale) {
    ImGui::SetCursorScreenPos(position);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.0F * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0F);
    ImGui::PushStyleColor(ImGuiCol_Button, ToVec4(palette.elevated));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ToVec4(palette.elevated_hover));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ToVec4(palette.selected));
    const bool clicked = ImGui::Button(id, size);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 minimum = ImGui::GetItemRectMin();
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(2);

    const float key_height = 20.0F * scale;
    const ImVec2 key_minimum(
        minimum.x + 8.0F * scale,
        minimum.y + (size.y - key_height) * 0.5F);
    const ImVec2 key_maximum(key_minimum.x + key_width, key_minimum.y + key_height);
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    draw_list->AddRectFilled(key_minimum, key_maximum, palette.footer, 5.0F * scale);

    ImFont* key_font = ImGui::GetIO().Fonts->Fonts.back();
    ImFont* label_font = ImGui::GetFont();
    const float key_font_size = 11.5F * scale;
    const float label_font_size = ImGui::GetFontSize();
    ImFontBaked* key_font_baked = key_font->GetFontBaked(key_font_size);
    ImFontBaked* label_font_baked = ImGui::GetFontBaked();
    const float label_top = minimum.y + (size.y - label_font_size) * 0.5F;
    const float shared_baseline = label_top + label_font_baked->Ascent;
    const ImVec2 key_text_size = key_font->CalcTextSizeA(
        key_font_size,
        1000.0F * scale,
        0.0F,
        key.data(),
        key.data() + key.size());
    draw_list->AddText(
        key_font,
        key_font_size,
        ImVec2(
            key_minimum.x + (key_width - key_text_size.x) * 0.5F,
            shared_baseline - key_font_baked->Ascent),
        palette.text,
        key.data(),
        key.data() + key.size());
    draw_list->AddText(
        label_font,
        label_font_size,
        ImVec2(key_maximum.x + 8.0F * scale, label_top),
        palette.text,
        label);
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return clicked;
}

float FooterActionButtonWidth(
    const char* label,
    float logical_key_width,
    float scale) {
    return (24.0F + logical_key_width) * scale + ImGui::CalcTextSize(label).x;
}

bool HeaderButton(
    const char* id,
    const char* label,
    ImVec2 position,
    ImVec2 size,
    const Palette& palette,
    OverlayRect& rectangle,
    float scale) {
    ImGui::SetCursorScreenPos(position);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0F * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0F * scale, 0.0F));
    ImGui::PushStyleColor(ImGuiCol_Button, ToVec4(palette.elevated));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ToVec4(palette.elevated_hover));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ToVec4(palette.selected));
    ImGui::PushStyleColor(ImGuiCol_Text, ToVec4(palette.muted));
    const bool clicked = ImGui::Button(id, size);
    const ImVec2 minimum = ImGui::GetItemRectMin();
    const ImVec2 maximum = ImGui::GetItemRectMax();
    rectangle = OverlayRect{minimum.x, minimum.y, maximum.x, maximum.y};
    const ImVec2 text = ImGui::CalcTextSize(label);
    ImGui::GetWindowDrawList()->AddText(
        ImVec2(
            minimum.x + (size.x - text.x) * 0.5F,
            minimum.y + (size.y - text.y) * 0.5F),
        palette.muted,
        label);
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(2);
    return clicked;
}

std::optional<std::string> RenderLanguageMenu(
    OverlayViewState& state,
    const Palette& palette,
    ImVec2 origin,
    float width,
    int height,
    float scale) {
    if (!state.language_menu_open) return std::nullopt;
    const int rows = VisibleLanguageRows(height, scale);
    const float menu_width = 292.0F * scale;
    const float menu_height = (28.0F + 34.0F * static_cast<float>(rows)) * scale;
    const ImVec2 position(
        origin.x + width - menu_width - 22.0F * scale,
        origin.y + 39.0F * scale);
    state.language_menu = OverlayRect{
        position.x,
        position.y,
        position.x + menu_width,
        position.y + menu_height};
    ImGui::SetCursorScreenPos(position);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 14.0F * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0F, 14.0F * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0F, 0.0F));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0F);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ToVec4(palette.menu));
    ImGui::PushStyleColor(ImGuiCol_Header, ToVec4(palette.selected));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ToVec4(palette.elevated_hover));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ToVec4(palette.selected));
    ImGui::PushStyleColor(ImGuiCol_Text, ToVec4(palette.text));
    std::optional<std::string> selected_language;
    if (ImGui::BeginChild(
            "##language-menu",
            ImVec2(menu_width, menu_height),
            ImGuiChildFlags_AlwaysUseWindowPadding,
            ImGuiWindowFlags_NoScrollbar)) {
        for (int row = 0; row < rows; ++row) {
            const int option = state.language_menu_scroll + row;
            if (option >= static_cast<int>(app::kLanguageOptions.size())) break;
            const auto label = app::kLanguageOptions[static_cast<std::size_t>(option)].label;
            ImGui::PushID(option);
            if (ImGui::Selectable(
                    "##language-option",
                    option == state.language_highlight,
                    ImGuiSelectableFlags_None,
                    ImVec2(0.0F, 34.0F * scale))) {
                selected_language = std::string(
                    app::kLanguageOptions[static_cast<std::size_t>(option)].code);
                state.language_menu_open = false;
                state.language_highlight = -1;
            }
            const ImVec2 item_min = ImGui::GetItemRectMin();
            const ImVec2 text_size = ImGui::CalcTextSize(label.data(), label.data() + label.size());
            ImGui::GetWindowDrawList()->AddText(
                ImVec2(
                    item_min.x + 14.0F * scale,
                    item_min.y + (34.0F * scale - text_size.y) * 0.5F),
                palette.text,
                label.data(),
                label.data() + label.size());
            if (ImGui::IsItemHovered()) state.language_highlight = option;
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(4);
    return selected_language;
}

} // namespace

void UpdateOverlayAnimation(
    OverlayAnimationState& animation,
    const app::AppSnapshot& snapshot) {
    if (snapshot.mode != app::DictationMode::Recording && !snapshot.rewrite_in_progress) {
        animation = {};
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    float frame_seconds = 1.0F / 60.0F;
    if (animation.last_frame.time_since_epoch().count() != 0) {
        frame_seconds = std::chrono::duration<float>(now - animation.last_frame).count();
    }
    animation.last_frame = now;
    frame_seconds = std::clamp(frame_seconds, 1.0F / 500.0F, 0.05F);
    const auto normalize_audio = [](float source) {
        const float decibels = 20.0F * std::log10(std::max(source, 0.00001F));
        const float normalized = std::clamp((decibels + 55.0F) / 43.0F, 0.0F, 1.0F);
        return normalized < 0.14F ? 0.0F : std::pow(normalized, 1.05F);
    };
    const bool cleanup = snapshot.rewrite_in_progress;
    const float low_target = cleanup
        ? 0.30F + 0.065F * std::sin(animation.phase * 1.35F)
        : normalize_audio(snapshot.audio_rms);
    const float mid_target = cleanup
        ? 0.22F + 0.055F * std::sin(animation.phase * 1.85F + 1.2F)
        : normalize_audio(snapshot.audio_peak * 0.35F);
    const float frame_count = frame_seconds * 240.0F;
    const auto smoothing = [frame_count](float current, float target) {
        const float per_frame = target >= current ? 0.065F : 0.012F;
        return 1.0F - std::pow(1.0F - per_frame, frame_count);
    };
    animation.low_level +=
        (low_target - animation.low_level) * smoothing(animation.low_level, low_target);
    animation.mid_level +=
        (mid_target - animation.mid_level) * smoothing(animation.mid_level, mid_target);
    const bool has_frequency_data = !cleanup && std::any_of(
        snapshot.audio_bands.begin(),
        snapshot.audio_bands.end(),
        [](float band) { return band > 0.01F; });
    for (std::size_t index = 0; index < animation.spectrum_bands.size(); ++index) {
        const float position = static_cast<float>(index) /
            static_cast<float>(animation.spectrum_bands.size() - 1);
        float target = snapshot.audio_bands[index];
        if (cleanup) {
            const float envelope = 0.58F + 0.42F * std::sin(position * 3.14159265F);
            const float traveling = 0.5F + 0.5F *
                std::sin(position * 9.0F - animation.phase * 2.4F);
            target = (0.18F + 0.20F * traveling) * envelope;
        } else if (!has_frequency_data) {
            const float envelope = 0.52F + 0.48F *
                std::sin(position * 3.14159265F);
            target = std::clamp(
                (low_target * 0.78F + mid_target * 0.38F) * envelope,
                0.0F,
                1.0F);
        }
        animation.spectrum_bands[index] +=
            (target - animation.spectrum_bands[index]) *
            smoothing(animation.spectrum_bands[index], target);
    }
    const float frame_count_60hz = frame_seconds * 60.0F;
    const float phase_step = cleanup
        ? frame_count_60hz * 0.020F
        : frame_count_60hz * 0.55F *
            (0.005F + (animation.low_level + animation.mid_level) * 0.04F);
    animation.phase = std::fmod(animation.phase + phase_step, 628.3185307F);
}

AudioVisualizerParams MakeAudioVisualizerParams(
    const OverlayAnimationState& animation,
    const OverlayViewModel& model) {
    return AudioVisualizerParams{
        model.width,
        std::max(
            1,
            model.height - static_cast<int>(
                (kOverlayHeaderHeight + kOverlayFooterHeight) * model.scale)),
        animation.phase,
        animation.low_level,
        animation.mid_level,
        animation.spectrum_bands,
        model.appearance,
        model.theme,
        model.snapshot.rewrite_in_progress,
    };
}

void SetOverlayLanguageMenuOpen(
    OverlayViewState& state,
    bool open,
    const app::AppSnapshot& snapshot,
    int pixel_height,
    float scale) {
    state.language_menu_open = open;
    if (!open) {
        state.language_highlight = -1;
        return;
    }
    state.language_highlight = static_cast<int>(app::LanguageOptionIndex(snapshot.language));
    state.language_menu_scroll = std::clamp(
        state.language_highlight - 3,
        0,
        MaximumLanguageScroll(pixel_height, scale));
}

void ScrollOverlayLanguageMenu(
    OverlayViewState& state,
    int delta,
    int pixel_height,
    float scale) {
    if (!state.language_menu_open || delta == 0) return;
    state.language_menu_scroll = std::clamp(
        state.language_menu_scroll + delta,
        0,
        MaximumLanguageScroll(pixel_height, scale));
}

void MoveOverlayLanguageHighlight(
    OverlayViewState& state,
    int delta,
    const app::AppSnapshot& snapshot,
    int pixel_height,
    float scale) {
    if (!state.language_menu_open || delta == 0) return;
    if (state.language_highlight < 0) {
        state.language_highlight = static_cast<int>(
            app::LanguageOptionIndex(snapshot.language));
    }
    state.language_highlight = std::clamp(
        state.language_highlight + delta,
        0,
        static_cast<int>(app::kLanguageOptions.size()) - 1);
    EnsureLanguageVisible(state, pixel_height, scale);
}

std::optional<std::string> SelectOverlayHighlightedLanguage(OverlayViewState& state) {
    if (!state.language_menu_open || state.language_highlight < 0 ||
        state.language_highlight >= static_cast<int>(app::kLanguageOptions.size())) {
        return std::nullopt;
    }
    const std::string selected(
        app::kLanguageOptions[static_cast<std::size_t>(state.language_highlight)].code);
    state.language_menu_open = false;
    state.language_highlight = -1;
    return selected;
}

OverlayViewResult RenderImGuiOverlayView(
    const OverlayViewModel& model,
    OverlayViewState& state) {
    OverlayViewResult result;
    const float scale = std::max(model.scale, 0.01F);
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(0.0F, 0.0F);
    style.WindowBorderSize = 0.0F;
    style.ChildBorderSize = 0.0F;
    style.PopupBorderSize = 0.0F;
    style.ScrollbarSize = 6.0F * scale;
    style.ScrollbarRounding = 3.0F * scale;
    const Palette& palette = PaletteFor(model.theme);
    style.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_ScrollbarGrab] = ToVec4(palette.subtle);
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = ToVec4(palette.muted);
    style.Colors[ImGuiCol_ScrollbarGrabActive] = ToVec4(palette.text);

    ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
    ImGui::SetNextWindowSize(
        ImVec2(static_cast<float>(model.width), static_cast<float>(model.height)));
    ImGui::Begin(
        "##oceanscribe-overlay",
        nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
            ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus);

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetWindowPos();
    const ImVec2 extent(
        origin.x + static_cast<float>(model.width),
        origin.y + static_cast<float>(model.height));
    const ImU32 panel = model.appearance == app::OverlayAppearance::Solid
        ? (model.theme == app::ColorTheme::Light
            ? IM_COL32(248, 250, 253, 255)
            : IM_COL32(14, 17, 23, 255))
        : palette.panel;
    draw_list->AddRectFilled(origin, extent, panel, kPanelRadius * scale);
    if (model.visualizer_texture != ImTextureID_Invalid) {
        const ImVec2 body_min(origin.x, origin.y + kOverlayHeaderHeight * scale);
        const ImVec2 body_max(extent.x, extent.y - kOverlayFooterHeight * scale);
        draw_list->AddImage(
            model.visualizer_texture,
            body_min,
            body_max,
            model.flip_visualizer_vertically ? ImVec2(0.0F, 1.0F) : ImVec2(0.0F, 0.0F),
            model.flip_visualizer_vertically ? ImVec2(1.0F, 0.0F) : ImVec2(1.0F, 1.0F));
    }

    draw_list->AddCircleFilled(
        ImVec2(origin.x + 24.0F * scale, origin.y + 21.0F * scale),
        4.0F * scale,
        StatusColor(model.snapshot));
    draw_list->AddText(
        ImVec2(origin.x + 37.0F * scale, origin.y + 12.0F * scale),
        palette.text,
        StatusLabel(model.snapshot));

    const std::string language = app::LanguageBadge(model.snapshot.language);
    const float language_width = (language == "AUTO" ? 72.0F : 82.0F) * scale;
    const float settings_width = 92.0F * scale;
    const float right = extent.x - 16.0F * scale;
    const ImVec2 language_position(right - language_width, origin.y + 7.0F * scale);
    const ImVec2 settings_position(
        language_position.x - settings_width - 8.0F * scale,
        origin.y + 7.0F * scale);
    if (HeaderButton(
            "##language",
            language.c_str(),
            language_position,
            ImVec2(language_width, 28.0F * scale),
            palette,
            state.language_button,
            scale)) {
        SetOverlayLanguageMenuOpen(
            state,
            !state.language_menu_open,
            model.snapshot,
            model.height,
            scale);
    }
    if (HeaderButton(
            "##settings",
            "Settings",
            settings_position,
            ImVec2(settings_width, 28.0F * scale),
            palette,
            state.settings_button,
            scale)) {
        SetOverlayLanguageMenuOpen(state, false, model.snapshot, model.height, scale);
        result.open_settings = true;
    }

    const std::string& display = model.snapshot.live_text;
    const std::string body = display.empty()
        ? PlaceholderText(model.snapshot, model.hotkey_label)
        : display;
    ImGui::SetCursorScreenPos(ImVec2(
        origin.x + 20.0F * scale,
        origin.y + (kOverlayHeaderHeight + 10.0F) * scale));
    ImGui::PushStyleVar(
        ImGuiStyleVar_WindowPadding,
        ImVec2(2.0F * scale, 2.0F * scale));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ToVec4(model.snapshot.mode == app::DictationMode::Error
            ? IM_COL32(255, 186, 85, 255)
            : (display.empty() ? palette.muted : palette.text)));
    if (ImGui::BeginChild(
            "##transcript",
            ImVec2(
                static_cast<float>(model.width) - 40.0F * scale,
                static_cast<float>(model.height) -
                    (kOverlayHeaderHeight + kOverlayFooterHeight + 18.0F) * scale),
            ImGuiChildFlags_None,
            ImGuiWindowFlags_NoBackground)) {
        ImGui::PushTextWrapPos(
            ImGui::GetCursorPosX() + static_cast<float>(model.width) - 56.0F * scale);
        ImGui::TextUnformatted(body.c_str());
        ImGui::PopTextWrapPos();
        if (model.snapshot.mode == app::DictationMode::Recording) {
            ImGui::SetScrollHereY(1.0F);
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();

    const float footer_top = extent.y - kOverlayFooterHeight * scale;
    draw_list->AddRectFilled(
        ImVec2(origin.x, footer_top),
        extent,
        palette.footer,
        kPanelRadius * scale,
        ImDrawFlags_RoundCornersBottom);
    const float key_y = footer_top + 9.0F * scale;
    if (model.snapshot.mode == app::DictationMode::Recording) {
        const char* accept_label = model.snapshot.cleanup_mode == app::CleanupMode::Ai
            ? "Finish & clean up"
            : "Finish & insert";
        const float accept_width = FooterActionButtonWidth(accept_label, 44.0F, scale);
        const float cancel_width = FooterActionButtonWidth("Cancel", 30.0F, scale);
        result.accept = FooterActionButton(
            "##accept-dictation",
            "Enter",
            accept_label,
            ImVec2(origin.x + 14.0F * scale, footer_top + 6.0F * scale),
            ImVec2(accept_width, 32.0F * scale),
            44.0F * scale,
            palette,
            scale);
        result.cancel = FooterActionButton(
            "##cancel-dictation",
            "Esc",
            "Cancel",
            ImVec2(extent.x - 14.0F * scale - cancel_width, footer_top + 6.0F * scale),
            ImVec2(cancel_width, 32.0F * scale),
            30.0F * scale,
            palette,
            scale);
    } else if (model.snapshot.mode == app::DictationMode::Finalizing) {
        draw_list->AddText(
            ImVec2(origin.x + 20.0F * scale, key_y + 4.0F * scale),
            palette.muted,
            model.snapshot.rewrite_in_progress
                ? "Cleaning up the complete dictation..."
                : "Finalizing speech recognition...");
    } else if (model.snapshot.mode == app::DictationMode::Complete &&
               model.snapshot.insertion_confirmation_required) {
        const float accept_width = FooterActionButtonWidth("Insert text", 44.0F, scale);
        const float cancel_width = FooterActionButtonWidth("Discard", 30.0F, scale);
        result.accept = FooterActionButton(
            "##accept-dictation",
            "Enter",
            "Insert text",
            ImVec2(origin.x + 14.0F * scale, footer_top + 6.0F * scale),
            ImVec2(accept_width, 32.0F * scale),
            44.0F * scale,
            palette,
            scale);
        result.cancel = FooterActionButton(
            "##cancel-dictation",
            "Esc",
            "Discard",
            ImVec2(extent.x - 14.0F * scale - cancel_width, footer_top + 6.0F * scale),
            ImVec2(cancel_width, 32.0F * scale),
            30.0F * scale,
            palette,
            scale);
    } else {
        DrawKeycap(
            draw_list,
            palette,
            ImVec2(origin.x + 18.0F * scale, key_y),
            112.0F * scale,
            model.hotkey_label,
            scale);
        const char* hint = model.notice.empty() ? "Start dictation" : model.notice.c_str();
        draw_list->AddText(
            ImVec2(origin.x + 142.0F * scale, key_y + 4.0F * scale),
            palette.muted,
            hint);
    }

    result.selected_language = RenderLanguageMenu(
        state,
        palette,
        origin,
        static_cast<float>(model.width),
        model.height,
        scale);
    ImGui::End();
    return result;
}

} // namespace oceanscribe::ui
