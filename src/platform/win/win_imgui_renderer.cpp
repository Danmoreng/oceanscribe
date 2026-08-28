#include "platform/win/win_imgui_renderer.hpp"

#include "ui/audio_visualizer.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <sstream>
#include <string>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"
#include "imgui.h"

namespace oceanscribe::win {

namespace {

constexpr char kOceanShader[] = R"hlsl(
cbuffer OceanConstants : register(b0) {
    float u_time;
    float u_low;
    float u_mid;
    float u_light_theme;
    float u_glass;
    float u_cleanup;
    float2 u_padding;
    float4 u_bands0;
    float4 u_bands1;
    float4 u_bands2;
};

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

VertexOutput vertex_main(uint vertex_id : SV_VertexID) {
    float2 position = float2(
        vertex_id == 1 ? 3.0 : -1.0,
        vertex_id == 2 ? 3.0 : -1.0);
    VertexOutput output;
    output.uv = position * 0.5 + 0.5;
    output.position = float4(position, 0.0, 1.0);
    return output;
}

float band_level(int index) {
    if (index < 4) return u_bands0[index];
    if (index < 8) return u_bands1[index - 4];
    return u_bands2[index - 8];
}

float band_at(float position) {
    float scaled = saturate(position) * 10.0;
    int first = int(floor(scaled));
    int second = min(first + 1, 10);
    float blend = smoothstep(0.0, 1.0, scaled - float(first));
    return lerp(band_level(first), band_level(second), blend);
}

float3 light_wave_color(float depth) {
    const float3 first = float3(219.0, 234.0, 254.0) / 255.0;
    const float3 second = float3(186.0, 230.0, 253.0) / 255.0;
    const float3 third = float3(125.0, 211.0, 252.0) / 255.0;
    const float3 fourth = float3(56.0, 189.0, 248.0) / 255.0;
    const float3 fifth = float3(14.0, 165.0, 233.0) / 255.0;
    if (depth < 0.25) return lerp(first, second, depth * 4.0);
    if (depth < 0.50) return lerp(second, third, (depth - 0.25) * 4.0);
    if (depth < 0.75) return lerp(third, fourth, (depth - 0.50) * 4.0);
    return lerp(fourth, fifth, (depth - 0.75) * 4.0);
}

float3 cleanup_wave_color(float depth) {
    const float3 first = float3(220.0, 252.0, 231.0) / 255.0;
    const float3 second = float3(187.0, 247.0, 208.0) / 255.0;
    const float3 third = float3(134.0, 239.0, 172.0) / 255.0;
    const float3 fourth = float3(74.0, 222.0, 128.0) / 255.0;
    const float3 fifth = float3(22.0, 163.0, 74.0) / 255.0;
    if (depth < 0.25) return lerp(first, second, depth * 4.0);
    if (depth < 0.50) return lerp(second, third, (depth - 0.25) * 4.0);
    if (depth < 0.75) return lerp(third, fourth, (depth - 0.50) * 4.0);
    return lerp(fourth, fifth, (depth - 0.75) * 4.0);
}

float3 visual_color(float position, float depth) {
    float3 audio_dark = lerp(
        float3(0.06, 0.58, 0.78), float3(0.42, 0.30, 0.82), position);
    float3 cleanup_dark = lerp(
        float3(0.02, 0.42, 0.24), float3(0.12, 0.76, 0.40), position);
    float3 dark = lerp(audio_dark, cleanup_dark, u_cleanup);
    dark *= lerp(1.08, 0.62, depth);
    float3 light = lerp(light_wave_color(depth), cleanup_wave_color(depth), u_cleanup);
    return lerp(dark, light, u_light_theme);
}

float4 wave_surface(float2 uv, float activity) {
    float3 color = 0.0;
    float alpha = 0.0;
    [unroll]
    for (int layer = 0; layer < 7; ++layer) {
        float depth = float(layer) / 6.0;
        float energy = band_at(uv.x + (depth - 0.5) * 0.014);
        float drift = sin(uv.x * 8.0 + u_time * 0.38 + depth * 1.6) *
            0.0028 * activity;
        float crest = 0.965 + depth * 0.025 -
            energy * lerp(0.2185, 0.1035, depth) + drift;
        float distance_to_crest = abs(uv.y - crest);
        float ridge = exp(-distance_to_crest * distance_to_crest * 15500.0);
        float below = smoothstep(crest - 0.004, crest + 0.035, uv.y) *
            exp(-max(uv.y - crest, 0.0) * 8.5);
        float layer_alpha = (ridge * lerp(0.28, 0.10, depth) +
            below * lerp(0.075, 0.022, depth)) * lerp(1.0, 0.76, u_glass);
        float3 layer_color = visual_color(uv.x, depth);
        const float3 audio_crest = float3(14.0, 116.0, 194.0) / 255.0;
        const float3 cleanup_crest = float3(22.0, 163.0, 74.0) / 255.0;
        float3 light_crest = lerp(audio_crest, cleanup_crest, u_cleanup);
        layer_color = lerp(layer_color, light_crest, ridge * 0.30 * u_light_theme);
        color = lerp(color, layer_color, layer_alpha);
        alpha = layer_alpha + alpha * (1.0 - layer_alpha);
    }
    // The layer loop accumulates premultiplied color. Dear ImGui's D3D11
    // backend applies straight-alpha blending when it samples this texture,
    // so always undo the premultiplication here. Leaving the dark theme
    // premultiplied applies its already-low alpha a second time and makes the
    // visualization effectively invisible on the solid Windows panel.
    color /= max(alpha, 0.0001);
    return float4(color, alpha);
}

float4 pixel_main(VertexOutput input) : SV_Target {
    float2 uv = float2(input.uv.x, 1.0 - input.uv.y);
    float mixed_audio = saturate(u_low * 0.70 + u_mid * 0.30);
    float strength = saturate(pow(mixed_audio, 0.72) * 1.12);
    float activity = saturate(strength * 1.35);
    float4 result = wave_surface(uv, activity);
    result.a *= 1.0 - smoothstep(0.42, 0.72, abs(uv.x - 0.5));
    return result;
}
)hlsl";

struct OceanConstants {
    float time;
    float low;
    float mid;
    float light_theme;
    float glass;
    float cleanup;
    float padding[2]{};
    float bands[12]{};
};

static_assert(sizeof(OceanConstants) % 16 == 0);

std::string HResultMessage(const char* operation, HRESULT result) {
    std::ostringstream message;
    message << operation << " failed with HRESULT 0x" << std::hex
            << static_cast<unsigned long>(result);
    return message.str();
}

} // namespace

struct WinImGuiRenderer::Impl {
    HWND window = nullptr;
    int width = 0;
    int height = 0;
    ImGuiContext* imgui_context = nullptr;
    bool context_created = false;
    bool win32_initialized = false;
    bool dx11_initialized = false;

    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> render_target;
    Microsoft::WRL::ComPtr<IDCompositionDevice> composition_device;
    Microsoft::WRL::ComPtr<IDCompositionTarget> composition_target;
    Microsoft::WRL::ComPtr<IDCompositionVisual> composition_visual;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> ocean_vertex_shader;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ocean_pixel_shader;
    Microsoft::WRL::ComPtr<ID3D11Buffer> ocean_constants;
    Microsoft::WRL::ComPtr<ID3D11BlendState> ocean_blend_state;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> ocean_depth_state;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> ocean_rasterizer_state;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> ocean_texture;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> ocean_render_target;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ocean_shader_resource;
    int ocean_width = 0;
    int ocean_height = 0;

    bool create_render_target(std::string& error) {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> back_buffer;
        HRESULT result = swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
        if (FAILED(result)) {
            error = HResultMessage("IDXGISwapChain1::GetBuffer", result);
            return false;
        }
        result = device->CreateRenderTargetView(back_buffer.Get(), nullptr, &render_target);
        if (FAILED(result)) {
            error = HResultMessage("ID3D11Device::CreateRenderTargetView", result);
            return false;
        }
        return true;
    }

    void reset() {
        if (imgui_context) ImGui::SetCurrentContext(imgui_context);
        if (dx11_initialized) {
            ImGui_ImplDX11_Shutdown();
            dx11_initialized = false;
        }
        if (win32_initialized) {
            ImGui_ImplWin32_Shutdown();
            win32_initialized = false;
        }
        if (context_created) {
            ImGui::DestroyContext(imgui_context);
            context_created = false;
        }
        imgui_context = nullptr;
        if (context) context->ClearState();
        ocean_shader_resource.Reset();
        ocean_render_target.Reset();
        ocean_texture.Reset();
        ocean_rasterizer_state.Reset();
        ocean_depth_state.Reset();
        ocean_blend_state.Reset();
        ocean_constants.Reset();
        ocean_pixel_shader.Reset();
        ocean_vertex_shader.Reset();
        ocean_width = 0;
        ocean_height = 0;
        render_target.Reset();
        composition_visual.Reset();
        composition_target.Reset();
        composition_device.Reset();
        swap_chain.Reset();
        context.Reset();
        device.Reset();
        window = nullptr;
        width = 0;
        height = 0;
    }
};

WinImGuiRenderer::WinImGuiRenderer() : impl_(std::make_unique<Impl>()) {}

WinImGuiRenderer::~WinImGuiRenderer() { shutdown(); }

bool WinImGuiRenderer::initialize(HWND window, int width, int height, std::string& error) {
    shutdown();
    if (!window || width <= 0 || height <= 0) {
        error = "Invalid ImGui overlay window or size.";
        return false;
    }

    impl_->window = window;
    impl_->width = width;
    impl_->height = height;

    constexpr std::array feature_levels{
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    D3D_FEATURE_LEVEL selected_level{};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#if defined(_DEBUG)
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
    HRESULT result = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        flags,
        feature_levels.data(),
        static_cast<UINT>(feature_levels.size()),
        D3D11_SDK_VERSION,
        &impl_->device,
        &selected_level,
        &impl_->context);
#if defined(_DEBUG)
    if (result == DXGI_ERROR_SDK_COMPONENT_MISSING) {
        flags &= ~D3D11_CREATE_DEVICE_DEBUG;
        result = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            feature_levels.data(), static_cast<UINT>(feature_levels.size()),
            D3D11_SDK_VERSION, &impl_->device, &selected_level, &impl_->context);
    }
#endif
    if (FAILED(result)) {
        result = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            feature_levels.data(), static_cast<UINT>(feature_levels.size()),
            D3D11_SDK_VERSION, &impl_->device, &selected_level, &impl_->context);
    }
    if (FAILED(result)) {
        error = HResultMessage("D3D11CreateDevice", result);
        shutdown();
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    if (FAILED(result = impl_->device.As(&dxgi_device)) ||
        FAILED(result = dxgi_device->GetAdapter(&adapter)) ||
        FAILED(result = adapter->GetParent(IID_PPV_ARGS(&factory)))) {
        error = HResultMessage("Resolve DirectComposition DXGI factory", result);
        shutdown();
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 description{};
    description.Width = static_cast<UINT>(width);
    description.Height = static_cast<UINT>(height);
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.Stereo = FALSE;
    description.SampleDesc.Count = 1;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.BufferCount = 2;
    description.Scaling = DXGI_SCALING_STRETCH;
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    description.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    result = factory->CreateSwapChainForComposition(
        impl_->device.Get(), &description, nullptr, &impl_->swap_chain);
    if (FAILED(result)) {
        error = HResultMessage("IDXGIFactory2::CreateSwapChainForComposition", result);
        shutdown();
        return false;
    }
    if (!impl_->create_render_target(error)) {
        shutdown();
        return false;
    }

    result = DCompositionCreateDevice(
        dxgi_device.Get(), IID_PPV_ARGS(&impl_->composition_device));
    if (SUCCEEDED(result)) {
        result = impl_->composition_device->CreateTargetForHwnd(
            window, TRUE, &impl_->composition_target);
    }
    if (SUCCEEDED(result)) {
        result = impl_->composition_device->CreateVisual(&impl_->composition_visual);
    }
    if (SUCCEEDED(result)) {
        result = impl_->composition_visual->SetContent(impl_->swap_chain.Get());
    }
    if (SUCCEEDED(result)) {
        result = impl_->composition_target->SetRoot(impl_->composition_visual.Get());
    }
    if (SUCCEEDED(result)) result = impl_->composition_device->Commit();
    if (FAILED(result)) {
        error = HResultMessage("DirectComposition overlay setup", result);
        shutdown();
        return false;
    }

    IMGUI_CHECKVERSION();
    impl_->imgui_context = ImGui::CreateContext();
    impl_->context_created = true;
    ImGui::SetCurrentContext(impl_->imgui_context);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    char windows_directory[MAX_PATH]{};
    if (GetWindowsDirectoryA(windows_directory, MAX_PATH) > 0) {
        const std::string font_path =
            std::string(windows_directory) + "\\Fonts\\segoeui.ttf";
        io.Fonts->AddFontFromFileTTF(font_path.c_str(), 16.5F);
        const std::string monospace_font_path =
            std::string(windows_directory) + "\\Fonts\\consola.ttf";
        io.Fonts->AddFontFromFileTTF(monospace_font_path.c_str(), 13.5F);
    }
    if (io.Fonts->Fonts.empty()) io.Fonts->AddFontDefault();
    if (io.Fonts->Fonts.size() == 1) io.Fonts->AddFontDefault();
    ImGui::StyleColorsDark();

    impl_->win32_initialized = ImGui_ImplWin32_Init(window);
    impl_->dx11_initialized = impl_->win32_initialized &&
        ImGui_ImplDX11_Init(impl_->device.Get(), impl_->context.Get());
    if (!impl_->dx11_initialized) {
        error = "Dear ImGui could not initialize its Win32/Direct3D 11 backends.";
        shutdown();
        return false;
    }
    return true;
}

void WinImGuiRenderer::make_current() {
    if (impl_ && impl_->imgui_context) ImGui::SetCurrentContext(impl_->imgui_context);
}

ImTextureID WinImGuiRenderer::render_audio_visualizer(
    const ui::AudioVisualizerParams& params,
    std::string& error) {
    make_current();
    if (!valid() || params.width <= 0 || params.height <= 0) return ImTextureID_Invalid;

    if (!impl_->ocean_vertex_shader || !impl_->ocean_pixel_shader) {
        Microsoft::WRL::ComPtr<ID3DBlob> vertex_blob;
        Microsoft::WRL::ComPtr<ID3DBlob> pixel_blob;
        Microsoft::WRL::ComPtr<ID3DBlob> messages;
        UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
#if defined(_DEBUG)
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        HRESULT result = D3DCompile(
            kOceanShader, sizeof(kOceanShader) - 1, "OceanScribe 3D equalizer", nullptr, nullptr,
            "vertex_main", "vs_4_0", flags, 0, &vertex_blob, &messages);
        if (FAILED(result)) {
            error = messages
                ? std::string(static_cast<const char*>(messages->GetBufferPointer()),
                      messages->GetBufferSize())
                : HResultMessage("D3DCompile equalizer vertex shader", result);
            return ImTextureID_Invalid;
        }
        messages.Reset();
        result = D3DCompile(
            kOceanShader, sizeof(kOceanShader) - 1, "OceanScribe 3D equalizer", nullptr, nullptr,
            "pixel_main", "ps_4_0", flags, 0, &pixel_blob, &messages);
        if (FAILED(result)) {
            error = messages
                ? std::string(static_cast<const char*>(messages->GetBufferPointer()),
                      messages->GetBufferSize())
                : HResultMessage("D3DCompile equalizer pixel shader", result);
            return ImTextureID_Invalid;
        }
        result = impl_->device->CreateVertexShader(
            vertex_blob->GetBufferPointer(), vertex_blob->GetBufferSize(), nullptr,
            &impl_->ocean_vertex_shader);
        if (SUCCEEDED(result)) {
            result = impl_->device->CreatePixelShader(
                pixel_blob->GetBufferPointer(), pixel_blob->GetBufferSize(), nullptr,
                &impl_->ocean_pixel_shader);
        }
        if (FAILED(result)) {
            error = HResultMessage("Create ocean shader", result);
            return ImTextureID_Invalid;
        }
        D3D11_BUFFER_DESC constants_description{};
        constants_description.ByteWidth = sizeof(OceanConstants);
        constants_description.Usage = D3D11_USAGE_DYNAMIC;
        constants_description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        constants_description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        result = impl_->device->CreateBuffer(
            &constants_description, nullptr, &impl_->ocean_constants);
        if (FAILED(result)) {
            error = HResultMessage("Create ocean constant buffer", result);
            return ImTextureID_Invalid;
        }

        D3D11_BLEND_DESC blend_description{};
        blend_description.RenderTarget[0].BlendEnable = FALSE;
        blend_description.RenderTarget[0].RenderTargetWriteMask =
            D3D11_COLOR_WRITE_ENABLE_ALL;
        result = impl_->device->CreateBlendState(
            &blend_description, &impl_->ocean_blend_state);
        if (FAILED(result)) {
            error = HResultMessage("Create ocean blend state", result);
            return ImTextureID_Invalid;
        }

        D3D11_DEPTH_STENCIL_DESC depth_description{};
        depth_description.DepthEnable = FALSE;
        depth_description.StencilEnable = FALSE;
        result = impl_->device->CreateDepthStencilState(
            &depth_description, &impl_->ocean_depth_state);
        if (FAILED(result)) {
            error = HResultMessage("Create ocean depth state", result);
            return ImTextureID_Invalid;
        }

        D3D11_RASTERIZER_DESC rasterizer_description{};
        rasterizer_description.FillMode = D3D11_FILL_SOLID;
        rasterizer_description.CullMode = D3D11_CULL_NONE;
        rasterizer_description.DepthClipEnable = TRUE;
        rasterizer_description.ScissorEnable = FALSE;
        result = impl_->device->CreateRasterizerState(
            &rasterizer_description, &impl_->ocean_rasterizer_state);
        if (FAILED(result)) {
            error = HResultMessage("Create ocean rasterizer state", result);
            return ImTextureID_Invalid;
        }
    }

    if (!impl_->ocean_texture || impl_->ocean_width != params.width ||
        impl_->ocean_height != params.height) {
        impl_->ocean_shader_resource.Reset();
        impl_->ocean_render_target.Reset();
        impl_->ocean_texture.Reset();
        D3D11_TEXTURE2D_DESC texture_description{};
        texture_description.Width = static_cast<UINT>(params.width);
        texture_description.Height = static_cast<UINT>(params.height);
        texture_description.MipLevels = 1;
        texture_description.ArraySize = 1;
        texture_description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        texture_description.SampleDesc.Count = 1;
        texture_description.Usage = D3D11_USAGE_DEFAULT;
        texture_description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        HRESULT result = impl_->device->CreateTexture2D(
            &texture_description, nullptr, &impl_->ocean_texture);
        if (SUCCEEDED(result)) {
            result = impl_->device->CreateRenderTargetView(
                impl_->ocean_texture.Get(), nullptr, &impl_->ocean_render_target);
        }
        if (SUCCEEDED(result)) {
            result = impl_->device->CreateShaderResourceView(
                impl_->ocean_texture.Get(), nullptr, &impl_->ocean_shader_resource);
        }
        if (FAILED(result)) {
            error = HResultMessage("Create ocean render texture", result);
            return ImTextureID_Invalid;
        }
        impl_->ocean_width = params.width;
        impl_->ocean_height = params.height;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    HRESULT result = impl_->context->Map(
        impl_->ocean_constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(result)) {
        error = HResultMessage("Update ocean shader parameters", result);
        return ImTextureID_Invalid;
    }
    OceanConstants constants{
        params.time,
        params.low_level,
        params.mid_level,
        params.theme == app::ColorTheme::Light ? 1.0F : 0.0F,
        params.appearance == app::OverlayAppearance::Glass ? 1.0F : 0.0F,
        params.cleanup ? 1.0F : 0.0F,
    };
    std::copy(params.bands.begin(), params.bands.end(), constants.bands);
    *static_cast<OceanConstants*>(mapped.pData) = constants;
    impl_->context->Unmap(impl_->ocean_constants.Get(), 0);

    // The texture was sampled by ImGui during the preceding frame. Explicitly
    // release that binding before using the same resource as a render target;
    // this is the D3D11 equivalent of Linux binding its ocean framebuffer.
    ID3D11ShaderResourceView* no_resource = nullptr;
    impl_->context->PSSetShaderResources(0, 1, &no_resource);

    ID3D11RenderTargetView* target = impl_->ocean_render_target.Get();
    impl_->context->OMSetRenderTargets(1, &target, nullptr);
    constexpr float blend_factor[4]{};
    impl_->context->OMSetBlendState(
        impl_->ocean_blend_state.Get(), blend_factor, 0xffffffffU);
    impl_->context->OMSetDepthStencilState(impl_->ocean_depth_state.Get(), 0);
    constexpr float transparent[4]{};
    impl_->context->ClearRenderTargetView(target, transparent);
    const D3D11_VIEWPORT viewport{
        0.0F, 0.0F,
        static_cast<float>(params.width), static_cast<float>(params.height),
        0.0F, 1.0F,
    };
    impl_->context->RSSetViewports(1, &viewport);
    impl_->context->RSSetState(impl_->ocean_rasterizer_state.Get());
    impl_->context->IASetInputLayout(nullptr);
    impl_->context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    impl_->context->VSSetShader(impl_->ocean_vertex_shader.Get(), nullptr, 0);
    impl_->context->PSSetShader(impl_->ocean_pixel_shader.Get(), nullptr, 0);
    ID3D11Buffer* constant_buffer = impl_->ocean_constants.Get();
    impl_->context->PSSetConstantBuffers(0, 1, &constant_buffer);
    impl_->context->Draw(3, 0);

    // Make the render-to-sample transition explicit before ImGui consumes the
    // texture in the same frame.
    impl_->context->OMSetRenderTargets(0, nullptr, nullptr);

    return static_cast<ImTextureID>(
        reinterpret_cast<std::uintptr_t>(impl_->ocean_shader_resource.Get()));
}

bool WinImGuiRenderer::resize(int width, int height, std::string& error) {
    make_current();
    if (!valid() || width <= 0 || height <= 0) return false;
    if (impl_->width == width && impl_->height == height) return true;
    impl_->context->OMSetRenderTargets(0, nullptr, nullptr);
    impl_->render_target.Reset();
    const HRESULT result = impl_->swap_chain->ResizeBuffers(
        0, static_cast<UINT>(width), static_cast<UINT>(height), DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(result)) {
        error = HResultMessage("IDXGISwapChain1::ResizeBuffers", result);
        return false;
    }
    impl_->width = width;
    impl_->height = height;
    return impl_->create_render_target(error);
}

void WinImGuiRenderer::new_frame() {
    make_current();
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
}

bool WinImGuiRenderer::present(ImDrawData* draw_data, std::string& error) {
    make_current();
    if (!valid() || !draw_data) return false;
    ID3D11RenderTargetView* target = impl_->render_target.Get();
    impl_->context->OMSetRenderTargets(1, &target, nullptr);
    constexpr float clear_color[4] = {0.0F, 0.0F, 0.0F, 0.0F};
    impl_->context->ClearRenderTargetView(target, clear_color);
    ImGui_ImplDX11_RenderDrawData(draw_data);
    const HRESULT result = impl_->swap_chain->Present(1, 0);
    if (FAILED(result)) {
        error = HResultMessage("IDXGISwapChain1::Present", result);
        return false;
    }
    return true;
}

void WinImGuiRenderer::shutdown() {
    if (impl_) impl_->reset();
}

bool WinImGuiRenderer::valid() const {
    return impl_ && impl_->device && impl_->context && impl_->swap_chain &&
        impl_->render_target && impl_->context_created && impl_->dx11_initialized;
}

} // namespace oceanscribe::win
