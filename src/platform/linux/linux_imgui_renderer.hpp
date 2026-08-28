#pragma once

#include <memory>
#include <string>

#include "imgui.h"

struct GLFWwindow;
struct ImDrawData;

namespace oceanscribe::ui {
struct AudioVisualizerParams;
}

namespace oceanscribe::linux_x11 {

class LinuxImGuiRenderer {
public:
    LinuxImGuiRenderer();
    ~LinuxImGuiRenderer();

    LinuxImGuiRenderer(const LinuxImGuiRenderer&) = delete;
    LinuxImGuiRenderer& operator=(const LinuxImGuiRenderer&) = delete;

    bool initialize(GLFWwindow* window, std::string& error, bool install_callbacks = false);
    void make_current();
    ImTextureID render_audio_visualizer(
        const ui::AudioVisualizerParams& params,
        std::string& error);
    void new_frame();
    bool present(ImDrawData* draw_data, std::string& error);
    void shutdown();

    [[nodiscard]] bool valid() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace oceanscribe::linux_x11
