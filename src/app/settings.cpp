#include "app/settings.hpp"

#include "app/app_controller.hpp"
#include "app/language_catalog.hpp"

#include <cstdlib>
#include <cctype>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <nlohmann/json.hpp>

namespace oceanscribe::app {

namespace {

ComputeDevice ParseDevice(const nlohmann::json& document, const char* field) {
    const auto value = document.find(field);
    if (value != document.end() && value->is_string() && value->get<std::string>() == "gpu") {
        return ComputeDevice::Gpu;
    }
    return ComputeDevice::Cpu;
}

std::filesystem::path EnvironmentPath(const char* name) {
    if (const char* value = std::getenv(name); value && value[0] != '\0') return value;
    return {};
}

} // namespace

OverlayAppearance ParseOverlayAppearance(const nlohmann::json& document) {
    const auto value = document.find("overlayAppearance");
    if (value != document.end() && value->is_string() &&
        value->get<std::string>() == "glass") {
        return OverlayAppearance::Glass;
    }
    return OverlayAppearance::Solid;
}

ColorTheme ParseColorTheme(const nlohmann::json& document) {
    const auto value = document.find("colorTheme");
    if (value != document.end() && value->is_string() &&
        value->get<std::string>() == "light") {
        return ColorTheme::Light;
    }
    return ColorTheme::Dark;
}

int ParseOverlayScalePercent(const nlohmann::json& document) {
    const auto value = document.find("overlayScalePercent");
    if (value == document.end() || !value->is_number_integer()) {
        return kDefaultOverlayScalePercent;
    }
    try {
        const int percent = value->get<int>();
        return IsSupportedOverlayScalePercent(percent)
            ? percent
            : kDefaultOverlayScalePercent;
    } catch (const nlohmann::json::exception&) {
        return kDefaultOverlayScalePercent;
    }
}

GlobalHotkey ParseGlobalHotkey(const nlohmann::json& document) {
    GlobalHotkey hotkey;
    const auto value = document.find("recordHotkey");
    if (value == document.end() || !value->is_object()) return hotkey;
    const auto key = value->find("key");
    if (key == value->end() || !key->is_string()) return hotkey;
    GlobalHotkey candidate;
    candidate.key = key->get<std::string>();
    for (char& character : candidate.key) {
        character = static_cast<char>(std::toupper(static_cast<unsigned char>(character)));
    }
    const auto boolean = [&value](const char* field) {
        const auto entry = value->find(field);
        return entry != value->end() && entry->is_boolean() && entry->get<bool>();
    };
    candidate.control = boolean("control");
    candidate.alt = boolean("alt");
    candidate.shift = boolean("shift");
    candidate.super = boolean("super");
    return IsValidGlobalHotkey(candidate) ? candidate : hotkey;
}

CleanupMode ParseCleanupMode(const std::string& value) {
    return value == "ai" ? CleanupMode::Ai : CleanupMode::Off;
}

const char* ComputeDeviceName(ComputeDevice device) {
    return device == ComputeDevice::Gpu ? "gpu" : "cpu";
}

const char* OverlayAppearanceName(OverlayAppearance appearance) {
    return appearance == OverlayAppearance::Solid ? "solid" : "glass";
}

const char* ColorThemeName(ColorTheme theme) {
    return theme == ColorTheme::Light ? "light" : "dark";
}

bool IsSupportedOverlayScalePercent(int percent) {
    return percent == 100 || percent == 125 || percent == 150;
}

float OverlayScaleFactor(const AppSettings& settings) {
    const int percent = IsSupportedOverlayScalePercent(settings.overlay_scale_percent)
        ? settings.overlay_scale_percent
        : kDefaultOverlayScalePercent;
    return static_cast<float>(percent) / 100.0F;
}

bool IsSupportedHotkeyKey(std::string_view key) {
    if (key.size() == 1) {
        const char character = key.front();
        return (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9');
    }
    if (key == "SPACE") return true;
    if (key.size() < 2 || key.front() != 'F') return false;
    int number = 0;
    for (std::size_t index = 1; index < key.size(); ++index) {
        if (key[index] < '0' || key[index] > '9') return false;
        number = number * 10 + (key[index] - '0');
    }
    return number >= 1 && number <= 12;
}

bool IsValidGlobalHotkey(const GlobalHotkey& hotkey) {
    if (!IsSupportedHotkeyKey(hotkey.key)) return false;
    if (!hotkey.control && !hotkey.alt && !hotkey.super) return false;
    return !(hotkey.key == "Q" && hotkey.control && hotkey.alt &&
        !hotkey.shift && !hotkey.super);
}

std::string GlobalHotkeyName(const GlobalHotkey& hotkey) {
    std::string name;
    const auto append = [&name](std::string_view part) {
        if (!name.empty()) name += '+';
        name.append(part);
    };
    if (hotkey.control) append("Ctrl");
    if (hotkey.alt) append("Alt");
    if (hotkey.shift) append("Shift");
    if (hotkey.super) append("Super");
    append(hotkey.key == "SPACE" ? "Space" : hotkey.key);
    return name;
}

std::filesystem::path DefaultSettingsPath() {
#ifdef _WIN32
    const DWORD required = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (required == 0) return {};
    std::wstring value(required, L'\0');
    const DWORD length = GetEnvironmentVariableW(
        L"LOCALAPPDATA", value.data(), static_cast<DWORD>(value.size()));
    if (length == 0 || length >= value.size()) return {};
    value.resize(length);
    return std::filesystem::path(value) / "OceanScribe" / "settings.json";
#else
    if (const auto configured = EnvironmentPath("XDG_CONFIG_HOME"); !configured.empty()) {
        return configured / "oceanscribe/settings.json";
    }
    if (const auto home = EnvironmentPath("HOME"); !home.empty()) {
        return home / ".config/oceanscribe/settings.json";
    }
    return {};
#endif
}

AppSettings LoadSettings(const std::filesystem::path& path) {
    AppSettings settings;
    if (path.empty()) return settings;

    std::ifstream input(path, std::ios::binary);
    if (!input) return settings;
    const nlohmann::json document = nlohmann::json::parse(input, nullptr, false);
    if (!document.is_object()) return settings;

    const auto language = document.find("language");
    if (language != document.end() && language->is_string()) {
        const std::string value = CanonicalLanguageCode(language->get<std::string>());
        if (!value.empty()) settings.language = value;
    }
    const auto cleanup_mode = document.find("cleanupMode");
    if (cleanup_mode != document.end() && cleanup_mode->is_string()) {
        settings.cleanup_mode = ParseCleanupMode(cleanup_mode->get<std::string>());
    }
    settings.asr_device = ParseDevice(document, "asrDevice");
    settings.rewrite_device = ParseDevice(document, "rewriteDevice");
    settings.overlay_appearance = ParseOverlayAppearance(document);
    settings.color_theme = ParseColorTheme(document);
    settings.overlay_scale_percent = ParseOverlayScalePercent(document);
    settings.record_hotkey = ParseGlobalHotkey(document);

    const auto position = document.find("overlayPosition");
    if (position != document.end() && position->is_object()) {
        const auto x = position->find("x");
        const auto y = position->find("y");
        if (x != position->end() && x->is_number_integer() &&
            y != position->end() && y->is_number_integer()) {
            try {
                settings.overlay_position = ScreenPosition{x->get<int>(), y->get<int>()};
            } catch (const nlohmann::json::exception&) {
                settings.overlay_position.reset();
            }
        }
    }
    const auto size = document.find("overlaySize");
    if (size != document.end() && size->is_object()) {
        const auto width = size->find("width");
        const auto height = size->find("height");
        if (width != size->end() && width->is_number_integer() &&
            height != size->end() && height->is_number_integer()) {
            try {
                const ScreenSize value{width->get<int>(), height->get<int>()};
                if (value.width >= 480 && value.width <= 2000 &&
                    value.height >= 180 && value.height <= 1200) {
                    settings.overlay_size = value;
                }
            } catch (const nlohmann::json::exception&) {
            }
        }
    }
    return settings;
}

AppSettings LoadSettings() {
    return LoadSettings(DefaultSettingsPath());
}

bool SaveSettings(
    const std::filesystem::path& path,
    const AppSettings& settings,
    std::string& error) {
    if (path.empty()) {
        error = "The user configuration directory is unavailable.";
        return false;
    }

    std::error_code filesystem_error;
    std::filesystem::create_directories(path.parent_path(), filesystem_error);
    if (filesystem_error) {
        error = "Could not create the OceanScribe settings directory: " +
            filesystem_error.message();
        return false;
    }

    nlohmann::json document = {
        {"version", 8},
        {"language", [&settings] {
            const std::string language = CanonicalLanguageCode(settings.language);
            return language.empty() ? std::string("auto") : language;
        }()},
        {"cleanupMode", CleanupModeName(settings.cleanup_mode)},
        {"asrDevice", ComputeDeviceName(settings.asr_device)},
        {"rewriteDevice", ComputeDeviceName(settings.rewrite_device)},
        {"overlayAppearance", OverlayAppearanceName(settings.overlay_appearance)},
        {"colorTheme", ColorThemeName(settings.color_theme)},
        {"overlayScalePercent", IsSupportedOverlayScalePercent(settings.overlay_scale_percent)
            ? settings.overlay_scale_percent
            : kDefaultOverlayScalePercent},
        {"recordHotkey", {
            {"key", settings.record_hotkey.key},
            {"control", settings.record_hotkey.control},
            {"alt", settings.record_hotkey.alt},
            {"shift", settings.record_hotkey.shift},
            {"super", settings.record_hotkey.super},
        }},
    };
    if (settings.overlay_position) {
        document["overlayPosition"] = {
            {"x", settings.overlay_position->x},
            {"y", settings.overlay_position->y},
        };
    }
    if (settings.overlay_size) {
        document["overlaySize"] = {
            {"width", settings.overlay_size->width},
            {"height", settings.overlay_size->height},
        };
    }

    std::filesystem::path temporary = path;
    temporary += ".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            error = "Could not open the temporary OceanScribe settings file.";
            return false;
        }
        output << document.dump(2) << '\n';
        if (!output) {
            error = "Could not write the OceanScribe settings file.";
            return false;
        }
    }

#ifdef _WIN32
    if (!MoveFileExW(
            temporary.c_str(),
            path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD code = GetLastError();
        std::filesystem::remove(temporary, filesystem_error);
        error = "Could not replace the OceanScribe settings file: " +
            std::system_category().message(static_cast<int>(code));
        return false;
    }
#else
    std::filesystem::rename(temporary, path, filesystem_error);
    if (filesystem_error) {
        const std::string rename_error = filesystem_error.message();
        std::filesystem::remove(temporary, filesystem_error);
        error = "Could not replace the OceanScribe settings file: " +
            rename_error;
        return false;
    }
#endif
    error.clear();
    return true;
}

bool SaveSettings(const AppSettings& settings, std::string& error) {
    return SaveSettings(DefaultSettingsPath(), settings, error);
}

bool ReconcilePendingDeviceSettings(
    const AppSnapshot& snapshot,
    PendingDeviceSettings& pending,
    AppSettings& settings,
    std::string& notice) {
    bool changed = false;
    if (pending.asr_device && !snapshot.requested_asr_use_gpu &&
        snapshot.asr_worker_state != WorkerState::Starting) {
        const ComputeDevice active = snapshot.asr_use_gpu
            ? ComputeDevice::Gpu : ComputeDevice::Cpu;
        if (active == *pending.asr_device) {
            settings.asr_device = active;
            changed = true;
        } else {
            notice = snapshot.device_change_error.empty()
                ? "The speech recognition worker could not use the requested device."
                : snapshot.device_change_error;
        }
        pending.asr_device.reset();
    }
    if (pending.rewrite_device &&
        !snapshot.requested_rewrite_use_gpu &&
        snapshot.rewrite_worker_state != WorkerState::Starting) {
        const ComputeDevice active = snapshot.rewrite_use_gpu
            ? ComputeDevice::Gpu : ComputeDevice::Cpu;
        if (active == *pending.rewrite_device) {
            settings.rewrite_device = active;
            changed = true;
        } else {
            notice = snapshot.device_change_error.empty()
                ? "The AI cleanup worker could not use the requested device."
                : snapshot.device_change_error;
        }
        pending.rewrite_device.reset();
    }
    if (changed && snapshot.device_change_error.empty()) notice.clear();
    return changed;
}

} // namespace oceanscribe::app
