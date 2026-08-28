#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <memory>
#include <string>

#include "imgui.h"

struct ImDrawData;

namespace oceanscribe::ui {
struct AudioVisualizerParams;
}

namespace oceanscribe::win {

class WinImGuiRenderer {
public:
    WinImGuiRenderer();
    ~WinImGuiRenderer();

    WinImGuiRenderer(const WinImGuiRenderer&) = delete;
    WinImGuiRenderer& operator=(const WinImGuiRenderer&) = delete;

    bool initialize(HWND window, int width, int height, std::string& error);
    void make_current();
    ImTextureID render_audio_visualizer(
        const ui::AudioVisualizerParams& params,
        std::string& error);
    bool resize(int width, int height, std::string& error);
    void new_frame();
    bool present(ImDrawData* draw_data, std::string& error);
    void shutdown();

    [[nodiscard]] bool valid() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace oceanscribe::win
