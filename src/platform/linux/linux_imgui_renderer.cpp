#include "platform/linux/linux_imgui_renderer.hpp"

#include "ui/audio_visualizer.hpp"

#include <algorithm>
#include <array>
#include <filesystem>

#define GL_GLEXT_PROTOTYPES
#include "GLFW/glfw3.h"
#include "backends/imgui_impl_glfw.h"
#include "backends/imgui_impl_opengl3.h"
#include "imgui.h"

namespace oceanscribe::linux_x11 {

namespace {

constexpr char kOceanVertexShader[] = R"glsl(
#version 150
out vec2 v_uv;
void main() {
    vec2 position = vec2(
        (gl_VertexID == 1) ? 3.0 : -1.0,
        (gl_VertexID == 2) ? 3.0 : -1.0);
    v_uv = position * 0.5 + 0.5;
    gl_Position = vec4(position, 0.0, 1.0);
}
)glsl";

constexpr char kOceanFragmentShader[] = R"glsl(
#version 150
in vec2 v_uv;
out vec4 out_color;
uniform float u_time;
uniform float u_low;
uniform float u_mid;
uniform float u_bands[11];
uniform float u_light_theme;
uniform float u_glass;
uniform float u_cleanup;

float band_at(float position) {
    float scaled = clamp(position, 0.0, 1.0) * 10.0;
    int first = int(floor(scaled));
    int second = min(first + 1, 10);
    float blend = smoothstep(0.0, 1.0, scaled - float(first));
    return mix(u_bands[first], u_bands[second], blend);
}

vec3 light_wave_color(float depth) {
    const vec3 first = vec3(219.0, 234.0, 254.0) / 255.0;
    const vec3 second = vec3(186.0, 230.0, 253.0) / 255.0;
    const vec3 third = vec3(125.0, 211.0, 252.0) / 255.0;
    const vec3 fourth = vec3(56.0, 189.0, 248.0) / 255.0;
    const vec3 fifth = vec3(14.0, 165.0, 233.0) / 255.0;
    if (depth < 0.25) return mix(first, second, depth * 4.0);
    if (depth < 0.50) return mix(second, third, (depth - 0.25) * 4.0);
    if (depth < 0.75) return mix(third, fourth, (depth - 0.50) * 4.0);
    return mix(fourth, fifth, (depth - 0.75) * 4.0);
}

vec3 cleanup_wave_color(float depth) {
    const vec3 first = vec3(220.0, 252.0, 231.0) / 255.0;
    const vec3 second = vec3(187.0, 247.0, 208.0) / 255.0;
    const vec3 third = vec3(134.0, 239.0, 172.0) / 255.0;
    const vec3 fourth = vec3(74.0, 222.0, 128.0) / 255.0;
    const vec3 fifth = vec3(22.0, 163.0, 74.0) / 255.0;
    if (depth < 0.25) return mix(first, second, depth * 4.0);
    if (depth < 0.50) return mix(second, third, (depth - 0.25) * 4.0);
    if (depth < 0.75) return mix(third, fourth, (depth - 0.50) * 4.0);
    return mix(fourth, fifth, (depth - 0.75) * 4.0);
}

vec3 visual_color(float position, float depth) {
    vec3 audio_dark = mix(vec3(0.06, 0.58, 0.78), vec3(0.42, 0.30, 0.82), position);
    vec3 cleanup_dark = mix(vec3(0.02, 0.42, 0.24), vec3(0.12, 0.76, 0.40), position);
    vec3 dark = mix(audio_dark, cleanup_dark, u_cleanup);
    dark *= mix(1.08, 0.62, depth);
    vec3 light = mix(light_wave_color(depth), cleanup_wave_color(depth), u_cleanup);
    return mix(dark, light, u_light_theme);
}

vec4 wave_surface(vec2 uv, float activity) {
    vec3 color = vec3(0.0);
    float alpha = 0.0;
    for (int layer = 0; layer < 7; ++layer) {
        float depth = float(layer) / 6.0;
        float energy = band_at(uv.x + (depth - 0.5) * 0.014);
        float drift = sin(uv.x * 8.0 + u_time * 0.38 + depth * 1.6) *
            0.0028 * activity;
        float crest = 0.965 + depth * 0.025 -
            energy * mix(0.2185, 0.1035, depth) + drift;
        float distance_to_crest = abs(uv.y - crest);
        float ridge = exp(-distance_to_crest * distance_to_crest * 15500.0);
        float below = smoothstep(crest - 0.004, crest + 0.035, uv.y) *
            exp(-max(uv.y - crest, 0.0) * 8.5);
        float layer_alpha = (ridge * mix(0.28, 0.10, depth) +
            below * mix(0.075, 0.022, depth)) * mix(1.0, 0.76, u_glass);
        vec3 layer_color = visual_color(uv.x, depth);
        const vec3 audio_crest = vec3(14.0, 116.0, 194.0) / 255.0;
        const vec3 cleanup_crest = vec3(22.0, 163.0, 74.0) / 255.0;
        vec3 light_crest = mix(audio_crest, cleanup_crest, u_cleanup);
        layer_color = mix(layer_color, light_crest, ridge * 0.30 * u_light_theme);
        color = mix(color, layer_color, layer_alpha);
        alpha = layer_alpha + alpha * (1.0 - layer_alpha);
    }
    // The layer loop accumulates premultiplied color. OpenGL's ImGui backend
    // expects straight alpha; undo the premultiplication for the light theme
    // so the pale blue settings palette does not collapse into gray on white.
    color = mix(color, color / max(alpha, 0.0001), u_light_theme);
    return vec4(color, alpha);
}

void main() {
    vec2 uv = vec2(v_uv.x, 1.0 - v_uv.y);
    float mixed_audio = clamp(u_low * 0.70 + u_mid * 0.30, 0.0, 1.0);
    float strength = clamp(pow(mixed_audio, 0.72) * 1.12, 0.0, 1.0);
    float activity = clamp(strength * 1.35, 0.0, 1.0);
    vec4 result = wave_surface(uv, activity);
    float vignette = smoothstep(0.72, 0.42, abs(uv.x - 0.5));
    result.a *= vignette;
    out_color = result;
}
)glsl";

GLuint CompileShader(GLenum type, const char* source, std::string& error) {
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint status = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (status == GL_TRUE) return shader;
    GLint length = 0;
    glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
    std::string log(static_cast<std::size_t>(std::max(length, 1)), '\0');
    glGetShaderInfoLog(shader, length, nullptr, log.data());
    error = "3D equalizer shader compilation failed: " + log;
    glDeleteShader(shader);
    return 0;
}

void AddSystemFont(ImGuiIO& io) {
    constexpr std::array candidates{
        "/usr/share/fonts/truetype/inter/Inter-Regular.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/NotoSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
    };
    for (const char* candidate : candidates) {
        if (std::filesystem::exists(candidate)) {
            io.Fonts->AddFontFromFileTTF(candidate, 16.5F);
            return;
        }
    }
    io.Fonts->AddFontDefault();
}

void AddMonospaceFont(ImGuiIO& io) {
    constexpr std::array candidates{
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
        "/usr/share/fonts/TTF/NotoSansMono-Regular.ttf",
    };
    for (const char* candidate : candidates) {
        if (std::filesystem::exists(candidate)) {
            io.Fonts->AddFontFromFileTTF(candidate, 13.5F);
            return;
        }
    }
    io.Fonts->AddFontDefault();
}

} // namespace

struct LinuxImGuiRenderer::Impl {
    GLFWwindow* window = nullptr;
    ImGuiContext* imgui_context = nullptr;
    bool context_created = false;
    bool glfw_initialized = false;
    bool opengl_initialized = false;
    GLuint ocean_program = 0;
    GLuint ocean_vertex_array = 0;
    GLuint ocean_framebuffer = 0;
    GLuint ocean_texture = 0;
    int ocean_width = 0;
    int ocean_height = 0;

    void destroy_ocean() {
        if (ocean_texture) glDeleteTextures(1, &ocean_texture);
        if (ocean_framebuffer) glDeleteFramebuffers(1, &ocean_framebuffer);
        if (ocean_vertex_array) glDeleteVertexArrays(1, &ocean_vertex_array);
        if (ocean_program) glDeleteProgram(ocean_program);
        ocean_texture = 0;
        ocean_framebuffer = 0;
        ocean_vertex_array = 0;
        ocean_program = 0;
        ocean_width = 0;
        ocean_height = 0;
    }

    void reset() {
        if (window) glfwMakeContextCurrent(window);
        if (imgui_context) ImGui::SetCurrentContext(imgui_context);
        destroy_ocean();
        if (opengl_initialized) {
            ImGui_ImplOpenGL3_Shutdown();
            opengl_initialized = false;
        }
        if (glfw_initialized) {
            ImGui_ImplGlfw_Shutdown();
            glfw_initialized = false;
        }
        if (context_created) {
            ImGui::DestroyContext(imgui_context);
            context_created = false;
        }
        imgui_context = nullptr;
        window = nullptr;
    }
};

LinuxImGuiRenderer::LinuxImGuiRenderer() : impl_(std::make_unique<Impl>()) {}

LinuxImGuiRenderer::~LinuxImGuiRenderer() { shutdown(); }

bool LinuxImGuiRenderer::initialize(
    GLFWwindow* window,
    std::string& error,
    bool install_callbacks) {
    shutdown();
    if (!window) {
        error = "Invalid GLFW overlay window.";
        return false;
    }

    impl_->window = window;
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    impl_->imgui_context = ImGui::CreateContext();
    impl_->context_created = true;
    ImGui::SetCurrentContext(impl_->imgui_context);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    AddSystemFont(io);
    AddMonospaceFont(io);
    ImGui::StyleColorsDark();

    // The overlay owns its GLFW callbacks because the same process also manages
    // global X11 hotkeys, dragging, and resizing. The settings window lets the
    // ImGui backend install its callbacks on that separate native window.
    impl_->glfw_initialized = ImGui_ImplGlfw_InitForOpenGL(window, install_callbacks);
    impl_->opengl_initialized = impl_->glfw_initialized &&
        ImGui_ImplOpenGL3_Init("#version 150");
    if (!impl_->opengl_initialized) {
        error = "Dear ImGui could not initialize its GLFW/OpenGL3 backends.";
        shutdown();
        return false;
    }
    return true;
}

void LinuxImGuiRenderer::make_current() {
    if (impl_ && impl_->imgui_context) ImGui::SetCurrentContext(impl_->imgui_context);
}

ImTextureID LinuxImGuiRenderer::render_audio_visualizer(
    const ui::AudioVisualizerParams& params,
    std::string& error) {
    if (!valid() || params.width <= 0 || params.height <= 0) return ImTextureID_Invalid;
    make_current();
    glfwMakeContextCurrent(impl_->window);

    if (!impl_->ocean_program) {
        const GLuint vertex = CompileShader(GL_VERTEX_SHADER, kOceanVertexShader, error);
        if (!vertex) return ImTextureID_Invalid;
        const GLuint fragment = CompileShader(GL_FRAGMENT_SHADER, kOceanFragmentShader, error);
        if (!fragment) {
            glDeleteShader(vertex);
            return ImTextureID_Invalid;
        }
        impl_->ocean_program = glCreateProgram();
        glAttachShader(impl_->ocean_program, vertex);
        glAttachShader(impl_->ocean_program, fragment);
        glLinkProgram(impl_->ocean_program);
        glDeleteShader(vertex);
        glDeleteShader(fragment);
        GLint status = GL_FALSE;
        glGetProgramiv(impl_->ocean_program, GL_LINK_STATUS, &status);
        if (status != GL_TRUE) {
            GLint length = 0;
            glGetProgramiv(impl_->ocean_program, GL_INFO_LOG_LENGTH, &length);
            std::string log(static_cast<std::size_t>(std::max(length, 1)), '\0');
            glGetProgramInfoLog(impl_->ocean_program, length, nullptr, log.data());
            error = "3D equalizer shader link failed: " + log;
            impl_->destroy_ocean();
            return ImTextureID_Invalid;
        }
        glGenVertexArrays(1, &impl_->ocean_vertex_array);
        glGenFramebuffers(1, &impl_->ocean_framebuffer);
    }

    if (!impl_->ocean_texture || impl_->ocean_width != params.width ||
        impl_->ocean_height != params.height) {
        if (impl_->ocean_texture) glDeleteTextures(1, &impl_->ocean_texture);
        glGenTextures(1, &impl_->ocean_texture);
        glBindTexture(GL_TEXTURE_2D, impl_->ocean_texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, params.width, params.height,
            0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        impl_->ocean_width = params.width;
        impl_->ocean_height = params.height;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, impl_->ocean_framebuffer);
    glFramebufferTexture2D(
        GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, impl_->ocean_texture, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        error = "The 3D equalizer framebuffer is incomplete.";
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return ImTextureID_Invalid;
    }
    glViewport(0, 0, params.width, params.height);
    glDisable(GL_BLEND);
    glClearColor(0.0F, 0.0F, 0.0F, 0.0F);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(impl_->ocean_program);
    glUniform1f(glGetUniformLocation(impl_->ocean_program, "u_time"), params.time);
    glUniform1f(glGetUniformLocation(impl_->ocean_program, "u_low"), params.low_level);
    glUniform1f(glGetUniformLocation(impl_->ocean_program, "u_mid"), params.mid_level);
    glUniform1fv(
        glGetUniformLocation(impl_->ocean_program, "u_bands"),
        static_cast<GLsizei>(params.bands.size()), params.bands.data());
    glUniform1f(
        glGetUniformLocation(impl_->ocean_program, "u_light_theme"),
        params.theme == app::ColorTheme::Light ? 1.0F : 0.0F);
    glUniform1f(
        glGetUniformLocation(impl_->ocean_program, "u_glass"),
        params.appearance == app::OverlayAppearance::Glass ? 1.0F : 0.0F);
    glUniform1f(
        glGetUniformLocation(impl_->ocean_program, "u_cleanup"),
        params.cleanup ? 1.0F : 0.0F);
    glBindVertexArray(impl_->ocean_vertex_array);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glUseProgram(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return static_cast<ImTextureID>(impl_->ocean_texture);
}

void LinuxImGuiRenderer::new_frame() {
    make_current();
    glfwMakeContextCurrent(impl_->window);
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
}

bool LinuxImGuiRenderer::present(ImDrawData* draw_data, std::string& error) {
    if (!valid() || !draw_data) {
        error = "The Linux ImGui renderer is not initialized.";
        return false;
    }
    make_current();
    glfwMakeContextCurrent(impl_->window);
    int width = 0;
    int height = 0;
    glfwGetFramebufferSize(impl_->window, &width, &height);
    if (width <= 0 || height <= 0) return true;
    glViewport(0, 0, width, height);
    glClearColor(0.0F, 0.0F, 0.0F, 0.0F);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(draw_data);
    glfwSwapBuffers(impl_->window);
    return true;
}

void LinuxImGuiRenderer::shutdown() {
    if (impl_) impl_->reset();
}

bool LinuxImGuiRenderer::valid() const {
    return impl_ && impl_->window && impl_->context_created &&
        impl_->glfw_initialized && impl_->opengl_initialized;
}

} // namespace oceanscribe::linux_x11
