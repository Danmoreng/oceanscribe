#pragma once

#include "app/cleanup_mode.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace oceanscribe::app {

struct AppSnapshot;

enum class ComputeDevice {
    Cpu,
    Gpu,
};

enum class OverlayAppearance {
    Glass,
    Solid,
};

enum class ColorTheme {
    Dark,
    Light,
};

struct ScreenPosition {
    int x = 0;
    int y = 0;
};

struct ScreenSize {
    int width = 0;
    int height = 0;

    bool operator==(const ScreenSize&) const = default;
};

inline constexpr ScreenSize kDefaultOverlaySize{560, 180};
inline constexpr int kDefaultOverlayScalePercent = 100;

struct GlobalHotkey {
    std::string key = "R";
    bool control = false;
    bool alt = true;
    bool shift = false;
    bool super = false;

    bool operator==(const GlobalHotkey&) const = default;
};

struct AppSettings {
    std::string language = "auto";
    CleanupMode cleanup_mode = CleanupMode::Off;
    ComputeDevice asr_device = ComputeDevice::Cpu;
    ComputeDevice rewrite_device = ComputeDevice::Cpu;
    OverlayAppearance overlay_appearance = OverlayAppearance::Solid;
    ColorTheme color_theme = ColorTheme::Dark;
    int overlay_scale_percent = kDefaultOverlayScalePercent;
    GlobalHotkey record_hotkey;
    std::optional<ScreenPosition> overlay_position;
    std::optional<ScreenSize> overlay_size = kDefaultOverlaySize;
};

struct PendingDeviceSettings {
    std::optional<ComputeDevice> asr_device;
    std::optional<ComputeDevice> rewrite_device;
};

[[nodiscard]] CleanupMode ParseCleanupMode(const std::string& value);
[[nodiscard]] const char* ComputeDeviceName(ComputeDevice device);
[[nodiscard]] const char* OverlayAppearanceName(OverlayAppearance appearance);
[[nodiscard]] const char* ColorThemeName(ColorTheme theme);
[[nodiscard]] bool IsSupportedOverlayScalePercent(int percent);
[[nodiscard]] float OverlayScaleFactor(const AppSettings& settings);
[[nodiscard]] bool IsSupportedHotkeyKey(std::string_view key);
[[nodiscard]] bool IsValidGlobalHotkey(const GlobalHotkey& hotkey);
[[nodiscard]] std::string GlobalHotkeyName(const GlobalHotkey& hotkey);
[[nodiscard]] std::filesystem::path DefaultSettingsPath();
[[nodiscard]] AppSettings LoadSettings(const std::filesystem::path& path);
[[nodiscard]] AppSettings LoadSettings();
bool SaveSettings(
    const std::filesystem::path& path,
    const AppSettings& settings,
    std::string& error);
bool SaveSettings(const AppSettings& settings, std::string& error);
bool ReconcilePendingDeviceSettings(
    const AppSnapshot& snapshot,
    PendingDeviceSettings& pending,
    AppSettings& settings,
    std::string& notice);

} // namespace oceanscribe::app
