#include "ui/imgui_settings_view.hpp"

#include "app/language_catalog.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

#include "imgui.h"

namespace oceanscribe::ui {

namespace {

struct SettingsPalette {
    ImVec4 background;
    ImVec4 surface;
    ImVec4 control;
    ImVec4 control_hover;
    ImVec4 selected;
    ImVec4 selected_hover;
    ImVec4 border;
    ImVec4 text;
    ImVec4 muted;
    ImVec4 disabled;
    ImVec4 warning;
};

constexpr SettingsPalette kDarkPalette{
    {14.0F / 255.0F, 17.0F / 255.0F, 23.0F / 255.0F, 1.0F},
    {22.0F / 255.0F, 26.0F / 255.0F, 35.0F / 255.0F, 1.0F},
    {31.0F / 255.0F, 36.0F / 255.0F, 47.0F / 255.0F, 1.0F},
    {38.0F / 255.0F, 44.0F / 255.0F, 57.0F / 255.0F, 1.0F},
    {24.0F / 255.0F, 74.0F / 255.0F, 116.0F / 255.0F, 1.0F},
    {31.0F / 255.0F, 88.0F / 255.0F, 137.0F / 255.0F, 1.0F},
    {61.0F / 255.0F, 69.0F / 255.0F, 84.0F / 255.0F, 1.0F},
    {244.0F / 255.0F, 246.0F / 255.0F, 250.0F / 255.0F, 1.0F},
    {158.0F / 255.0F, 167.0F / 255.0F, 184.0F / 255.0F, 1.0F},
    {89.0F / 255.0F, 96.0F / 255.0F, 110.0F / 255.0F, 1.0F},
    {255.0F / 255.0F, 186.0F / 255.0F, 85.0F / 255.0F, 1.0F},
};

constexpr SettingsPalette kLightPalette{
    {246.0F / 255.0F, 248.0F / 255.0F, 252.0F / 255.0F, 1.0F},
    {1.0F, 1.0F, 1.0F, 1.0F},
    {215.0F / 255.0F, 224.0F / 255.0F, 235.0F / 255.0F, 1.0F},
    {198.0F / 255.0F, 211.0F / 255.0F, 227.0F / 255.0F, 1.0F},
    {165.0F / 255.0F, 195.0F / 255.0F, 224.0F / 255.0F, 1.0F},
    {145.0F / 255.0F, 181.0F / 255.0F, 215.0F / 255.0F, 1.0F},
    {161.0F / 255.0F, 177.0F / 255.0F, 198.0F / 255.0F, 1.0F},
    {27.0F / 255.0F, 34.0F / 255.0F, 47.0F / 255.0F, 1.0F},
    {84.0F / 255.0F, 96.0F / 255.0F, 116.0F / 255.0F, 1.0F},
    {145.0F / 255.0F, 154.0F / 255.0F, 170.0F / 255.0F, 1.0F},
    {174.0F / 255.0F, 103.0F / 255.0F, 0.0F, 1.0F},
};

const SettingsPalette& PaletteFor(app::ColorTheme theme) {
    return theme == app::ColorTheme::Light ? kLightPalette : kDarkPalette;
}

std::string ShortModelName(const std::string& value) {
    constexpr std::size_t maximum = 62;
    if (value.size() <= maximum) return value;
    return value.substr(0, maximum - 3) + "...";
}

void SectionLabel(const char* text, const SettingsPalette& palette) {
    ImGui::PushStyleColor(ImGuiCol_Text, palette.muted);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

bool SegmentedButton(
    const char* id,
    std::string_view label,
    bool selected,
    bool enabled,
    ImVec2 size,
    const SettingsPalette& palette) {
    ImGui::PushStyleColor(ImGuiCol_Button, selected ? palette.selected : palette.control);
    ImGui::PushStyleColor(
        ImGuiCol_ButtonHovered, selected ? palette.selected_hover : palette.control_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette.selected_hover);
    ImGui::PushStyleColor(
        ImGuiCol_Text, enabled ? (selected ? palette.text : palette.muted) : palette.disabled);
    if (!enabled) ImGui::BeginDisabled();
    const bool clicked = ImGui::Button(id, size);
    if (!enabled) ImGui::EndDisabled();
    const ImVec2 minimum = ImGui::GetItemRectMin();
    const ImVec2 maximum = ImGui::GetItemRectMax();
    const ImVec2 text_size = ImGui::CalcTextSize(label.data(), label.data() + label.size());
    ImGui::GetWindowDrawList()->AddText(
        ImVec2(
            minimum.x + (maximum.x - minimum.x - text_size.x) * 0.5F,
            minimum.y + (maximum.y - minimum.y - text_size.y) * 0.5F),
        ImGui::ColorConvertFloat4ToU32(
            enabled ? (selected ? palette.text : palette.muted) : palette.disabled),
        label.data(), label.data() + label.size());
    ImGui::PopStyleColor(4);
    return clicked;
}

void ModelList(const SettingsViewModel& model, const SettingsPalette& palette) {
    ImGui::PushStyleColor(ImGuiCol_Text, palette.muted);
    ImGui::TextUnformatted("Speech recognition");
    ImGui::PopStyleColor();
    ImGui::TextWrapped("%s", ShortModelName(model.asr_model_name).c_str());
    ImGui::Dummy(ImVec2(0.0F, 6.0F));
    ImGui::PushStyleColor(ImGuiCol_Text, palette.muted);
    ImGui::TextUnformatted("AI cleanup");
    ImGui::PopStyleColor();
    ImGui::TextWrapped("%s", ShortModelName(model.rewrite_model_name).c_str());
}

std::optional<app::GlobalHotkey> PressedGlobalHotkey() {
    const ImGuiIO& io = ImGui::GetIO();
    app::GlobalHotkey hotkey;
    hotkey.control = io.KeyCtrl;
    hotkey.alt = io.KeyAlt;
    hotkey.shift = io.KeyShift;
    hotkey.super = io.KeySuper;

    for (int index = 0; index < 26; ++index) {
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_A + index), false)) {
            hotkey.key.assign(1, static_cast<char>('A' + index));
            return app::IsValidGlobalHotkey(hotkey)
                ? std::optional<app::GlobalHotkey>(std::move(hotkey)) : std::nullopt;
        }
    }
    for (int index = 0; index < 10; ++index) {
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_0 + index), false)) {
            hotkey.key.assign(1, static_cast<char>('0' + index));
            return app::IsValidGlobalHotkey(hotkey)
                ? std::optional<app::GlobalHotkey>(std::move(hotkey)) : std::nullopt;
        }
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
        hotkey.key = "SPACE";
        return app::IsValidGlobalHotkey(hotkey)
            ? std::optional<app::GlobalHotkey>(std::move(hotkey)) : std::nullopt;
    }
    for (int index = 0; index < 12; ++index) {
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_F1 + index), false)) {
            hotkey.key = "F" + std::to_string(index + 1);
            return app::IsValidGlobalHotkey(hotkey)
                ? std::optional<app::GlobalHotkey>(std::move(hotkey)) : std::nullopt;
        }
    }
    return std::nullopt;
}

} // namespace

ImGuiSettingsViewResult RenderImGuiSettingsView(const SettingsViewModel& model) {
    ImGuiSettingsViewResult result;
    result.hotkey_capture_active = model.hotkey_capture_active;
    const SettingsPalette& palette = PaletteFor(model.settings.color_theme);
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(28.0F, 24.0F);
    style.FramePadding = ImVec2(12.0F, 9.0F);
    style.ItemSpacing = ImVec2(8.0F, 8.0F);
    style.ItemInnerSpacing = ImVec2(8.0F, 6.0F);
    style.WindowBorderSize = 0.0F;
    style.ChildBorderSize = 1.0F;
    style.FrameBorderSize = 1.0F;
    style.WindowRounding = 0.0F;
    style.ChildRounding = 10.0F;
    style.FrameRounding = 8.0F;
    style.PopupRounding = 9.0F;
    style.ScrollbarRounding = 5.0F;
    style.Colors[ImGuiCol_WindowBg] = palette.background;
    style.Colors[ImGuiCol_ChildBg] = palette.surface;
    style.Colors[ImGuiCol_PopupBg] = palette.surface;
    style.Colors[ImGuiCol_Border] = palette.border;
    style.Colors[ImGuiCol_Text] = palette.text;
    style.Colors[ImGuiCol_TextDisabled] = palette.disabled;
    style.Colors[ImGuiCol_FrameBg] = palette.control;
    style.Colors[ImGuiCol_FrameBgHovered] = palette.control_hover;
    style.Colors[ImGuiCol_FrameBgActive] = palette.selected;
    style.Colors[ImGuiCol_Header] = palette.selected;
    style.Colors[ImGuiCol_HeaderHovered] = palette.selected_hover;
    style.Colors[ImGuiCol_HeaderActive] = palette.selected_hover;
    style.Colors[ImGuiCol_Button] = palette.control;
    style.Colors[ImGuiCol_ButtonHovered] = palette.control_hover;
    style.Colors[ImGuiCol_ButtonActive] = palette.selected_hover;
    style.Colors[ImGuiCol_CheckMark] = palette.selected_hover;
    style.Colors[ImGuiCol_ScrollbarBg] = palette.background;
    style.Colors[ImGuiCol_ScrollbarGrab] = palette.border;

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::Begin(
        "##oceanscribe-settings", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

    ImGui::SetWindowFontScale(1.42F);
    ImGui::TextUnformatted("Settings");
    ImGui::SetWindowFontScale(1.0F);
    ImGui::PushStyleColor(ImGuiCol_Text, palette.muted);
    ImGui::TextUnformatted("Local preferences for OceanScribe");
    ImGui::PopStyleColor();
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 44.0F);
    if (SegmentedButton("##done", "Done", false, true, ImVec2(76.0F, 36.0F), palette)) {
        result.action = SettingsAction::Close;
    }

    ImGui::Dummy(ImVec2(0.0F, 14.0F));
    const float half_width = (ImGui::GetContentRegionAvail().x - 24.0F) * 0.5F;
    ImGui::BeginGroup();
    SectionLabel("DICTATION LANGUAGE", palette);
    ImGui::SetNextItemWidth(half_width);
    const std::string preview(app::LanguageDisplayName(model.settings.language));
    if (ImGui::BeginCombo("##language", preview.c_str(), ImGuiComboFlags_HeightLarge)) {
        result.language_menu_open = true;
        const std::string canonical = app::CanonicalLanguageCode(model.settings.language);
        for (std::size_t index = 0; index < app::kLanguageOptions.size(); ++index) {
            const bool selected = app::kLanguageOptions[index].code == canonical;
            if (ImGui::Selectable(app::kLanguageOptions[index].label.data(), selected)) {
                result.action = LanguageSelectionAction(index);
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::EndGroup();
    ImGui::SameLine(28.0F + half_width + 24.0F);
    ImGui::BeginGroup();
    SectionLabel("RECORDING HOTKEY", palette);
    const std::string hotkey_name = model.hotkey_capture_active
        ? "Press shortcut..." : app::GlobalHotkeyName(model.settings.record_hotkey);
    if (ImGui::Button("##record-hotkey", ImVec2(half_width, 38.0F))) {
        result.hotkey_capture_active = !model.hotkey_capture_active;
    }
    const ImVec2 hotkey_min = ImGui::GetItemRectMin();
    const ImVec2 hotkey_size = ImGui::CalcTextSize(hotkey_name.c_str());
    ImGui::GetWindowDrawList()->AddText(
        ImVec2(hotkey_min.x + (half_width - hotkey_size.x) * 0.5F,
               hotkey_min.y + (38.0F - hotkey_size.y) * 0.5F),
        ImGui::ColorConvertFloat4ToU32(
            model.hotkey_capture_active ? palette.warning : palette.text),
        hotkey_name.c_str());
    ImGui::EndGroup();

    if (model.hotkey_capture_active) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            result.hotkey_capture_active = false;
        } else if (const auto hotkey = PressedGlobalHotkey()) {
            result.record_hotkey = *hotkey;
            result.hotkey_capture_active = false;
        }
    }

    ImGui::Dummy(ImVec2(0.0F, 14.0F));
    ImGui::BeginGroup();
    SectionLabel("TRANSCRIPT CLEANUP", palette);
    if (SegmentedButton(
            "##cleanup-off", "Off", model.settings.cleanup_mode == app::CleanupMode::Off,
            model.device_controls_enabled, ImVec2(82.0F, 38.0F), palette)) {
        result.action = SettingsAction::CleanupOff;
    }
    ImGui::SameLine();
    if (SegmentedButton(
            "##cleanup-ai", "AI cleanup", model.settings.cleanup_mode == app::CleanupMode::Ai,
            model.device_controls_enabled, ImVec2(126.0F, 38.0F), palette)) {
        result.action = SettingsAction::CleanupAi;
    }
    ImGui::EndGroup();
    ImGui::SameLine(28.0F + half_width + 24.0F);
    ImGui::BeginGroup();
    SectionLabel("OVERLAY DESIGN", palette);
    if (SegmentedButton(
            "##glass", "Glass",
            model.settings.overlay_appearance == app::OverlayAppearance::Glass,
            true, ImVec2(112.0F, 38.0F), palette)) {
        result.action = SettingsAction::OverlayGlass;
    }
    ImGui::SameLine();
    if (SegmentedButton(
            "##solid", "Solid",
            model.settings.overlay_appearance == app::OverlayAppearance::Solid,
            true, ImVec2(112.0F, 38.0F), palette)) {
        result.action = SettingsAction::OverlaySolid;
    }
    ImGui::EndGroup();

    ImGui::Dummy(ImVec2(0.0F, 14.0F));
    ImGui::BeginGroup();
    SectionLabel("COLOR THEME", palette);
    if (SegmentedButton(
            "##dark", "Dark", model.settings.color_theme == app::ColorTheme::Dark,
            true, ImVec2(112.0F, 38.0F), palette)) {
        result.action = SettingsAction::ThemeDark;
    }
    ImGui::SameLine();
    if (SegmentedButton(
            "##light", "Light", model.settings.color_theme == app::ColorTheme::Light,
            true, ImVec2(112.0F, 38.0F), palette)) {
        result.action = SettingsAction::ThemeLight;
    }
    ImGui::EndGroup();
    ImGui::SameLine(28.0F + half_width + 24.0F);
    ImGui::BeginGroup();
    SectionLabel("OVERLAY SCALE", palette);
    if (SegmentedButton(
            "##overlay-scale-100", "100%", model.settings.overlay_scale_percent == 100,
            true, ImVec2(70.0F, 38.0F), palette)) {
        result.action = SettingsAction::OverlayScale100;
    }
    ImGui::SameLine();
    if (SegmentedButton(
            "##overlay-scale-125", "125%", model.settings.overlay_scale_percent == 125,
            true, ImVec2(70.0F, 38.0F), palette)) {
        result.action = SettingsAction::OverlayScale125;
    }
    ImGui::SameLine();
    if (SegmentedButton(
            "##overlay-scale-150", "150%", model.settings.overlay_scale_percent == 150,
            true, ImVec2(70.0F, 38.0F), palette)) {
        result.action = SettingsAction::OverlayScale150;
    }
    ImGui::EndGroup();

    ImGui::Dummy(ImVec2(0.0F, 14.0F));
    SectionLabel("COMPUTE DEVICE", palette);
    ImGui::TextUnformatted("Speech recognition");
    ImGui::PushStyleColor(ImGuiCol_Text, palette.muted);
    ImGui::TextUnformatted("Nemotron ASR worker");
    ImGui::PopStyleColor();
    ImGui::SameLine(ImGui::GetWindowWidth() - 230.0F);
    if (SegmentedButton(
            "##asr-cpu", "CPU", model.settings.asr_device == app::ComputeDevice::Cpu,
            model.device_controls_enabled, ImVec2(82.0F, 38.0F), palette)) {
        result.action = SettingsAction::AsrCpu;
    }
    ImGui::SameLine();
    if (SegmentedButton(
            "##asr-gpu", "GPU", model.settings.asr_device == app::ComputeDevice::Gpu,
            model.device_controls_enabled, ImVec2(82.0F, 38.0F), palette)) {
        result.action = SettingsAction::AsrGpu;
    }

    ImGui::Dummy(ImVec2(0.0F, 6.0F));
    ImGui::TextUnformatted("AI cleanup");
    ImGui::PushStyleColor(ImGuiCol_Text, palette.muted);
    ImGui::TextUnformatted("llama.cpp rewrite worker");
    ImGui::PopStyleColor();
    ImGui::SameLine(ImGui::GetWindowWidth() - 230.0F);
    if (SegmentedButton(
            "##rewrite-cpu", "CPU", model.settings.rewrite_device == app::ComputeDevice::Cpu,
            model.device_controls_enabled, ImVec2(82.0F, 38.0F), palette)) {
        result.action = SettingsAction::RewriteCpu;
    }
    ImGui::SameLine();
    if (SegmentedButton(
            "##rewrite-gpu", "GPU", model.settings.rewrite_device == app::ComputeDevice::Gpu,
            model.device_controls_enabled, ImVec2(82.0F, 38.0F), palette)) {
        result.action = SettingsAction::RewriteGpu;
    }

    ImGui::PushStyleColor(
        ImGuiCol_Text, model.device_controls_enabled ? palette.muted : palette.warning);
    ImGui::TextWrapped("%s", model.device_controls_enabled
        ? "Changing a device immediately restarts only that local worker."
        : "Finish or cancel the current dictation before changing a device.");
    ImGui::PopStyleColor();

    ImGui::Dummy(ImVec2(0.0F, 12.0F));
    SectionLabel("LOCAL MODELS", palette);
    ModelList(model, palette);
    if (!model.notice.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, palette.warning);
        ImGui::TextWrapped("%s", model.notice.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::End();
    return result;
}

} // namespace oceanscribe::ui
