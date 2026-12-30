#pragma once

// Part 2: Liquid blur component.
// - Owns the 1/4 resolution intermediate textures, shaders, sampler, states, and constant buffer.
// - render() runs: downsample copy -> horizontal 9-tap Gaussian -> vertical 9-tap Gaussian ->
//   composite into the given pixel-space rectangles only.
// - Part 1 does not save shaders, input layout, topology, SRVs, samplers, or constant buffers,
//   so render() saves and restores all of those states that it touches.
// - Errors use bool + log callback. No exceptions.
// - Open questions are listed at the end of liquid_blur.cpp.

#include <d3d11.h>

#include <cstddef>
#include <functional>
#include <string>

namespace liquid {

// Pixel-space rectangle with rounded-corner blur clipping.
struct BlurRegion {
    RECT rect;
    float radius;
};

class Blur {
public:
    using LogCallback = std::function<void(const char* message)>;

    Blur() noexcept;
    ~Blur();

    Blur(const Blur&) = delete;
    Blur& operator=(const Blur&) = delete;

    // Compiles shaders and creates static pipeline objects. Safe to call again;
    // the old objects are released first. Never throws.
    bool initialize(ID3D11Device* device, LogCallback log_callback) noexcept;

    // Releases all COM objects. Safe to call more than once. Never throws.
    void shutdown() noexcept;

    // Blurs the backbuffer and composites the result into `regions` (pixel coordinates).
    // `regions` and `region_count` describe the target rectangles.
    // `radius_scale` scales the blur radius (clamped to a safe range).
    // Returns false on error. Never throws.
    bool render(ID3D11DeviceContext* ctx,
                ID3D11RenderTargetView* backbuffer,
                UINT width,
                UINT height,
                const RECT* regions,
                size_t region_count,
                float radius_scale) noexcept;

    // Same as above, but each region can have rounded corners (radius in pixels).
    // radius <= 0 means a plain rectangle.
    bool render(ID3D11DeviceContext* ctx,
                ID3D11RenderTargetView* backbuffer,
                UINT width,
                UINT height,
                const BlurRegion* regions,
                size_t count,
                float radius_scale) noexcept;

private:
    bool compile_shaders() noexcept;
    bool create_static_objects() noexcept;
    bool ensure_targets(UINT width, UINT height, DXGI_FORMAT format) noexcept;
    void release_targets() noexcept;
    void release_all() noexcept;
    void log(const char* message) noexcept;

    void save_state(ID3D11DeviceContext* ctx) noexcept;
    void restore_state(ID3D11DeviceContext* ctx) noexcept;
    void draw_fullscreen(ID3D11DeviceContext* ctx) noexcept;
    bool update_constants(ID3D11DeviceContext* ctx,
                          float texel_x,
                          float texel_y,
                          float dir_x,
                          float dir_y,
                          float radius,
                          float rect_cx,
                          float rect_cy,
                          float rect_hx,
                          float rect_hy,
                          float corner_radius) noexcept;

    LogCallback log_;
    std::string last_error_;

    ID3D11Device* device_ = nullptr;
    bool initialized_ = false;

    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader* ps_downsample_ = nullptr;
    ID3D11PixelShader* ps_blur_ = nullptr;
    ID3D11PixelShader* ps_composite_ = nullptr;

    ID3D11SamplerState* linear_clamp_ = nullptr;
    ID3D11Buffer* cb_ = nullptr;
    ID3D11BlendState* blend_ = nullptr;
    ID3D11DepthStencilState* dss_ = nullptr;
    ID3D11RasterizerState* rs_ = nullptr;

    ID3D11Texture2D* tex_a_ = nullptr;
    ID3D11RenderTargetView* rtv_a_ = nullptr;
    ID3D11ShaderResourceView* srv_a_ = nullptr;
    ID3D11Texture2D* tex_b_ = nullptr;
    ID3D11RenderTargetView* rtv_b_ = nullptr;
    ID3D11ShaderResourceView* srv_b_ = nullptr;

    // Full-resolution copy of the backbuffer (RTV + SRV, recreated on size/format change).
    ID3D11Texture2D* tex_copy_ = nullptr;
    ID3D11RenderTargetView* rtv_copy_ = nullptr;
    ID3D11ShaderResourceView* srv_copy_ = nullptr;

    UINT target_width_ = 0;
    UINT target_height_ = 0;
    UINT target_w_ = 0; // 1/4 intermediate width
    UINT target_h_ = 0; // 1/4 intermediate height
    DXGI_FORMAT target_format_ = DXGI_FORMAT_UNKNOWN;

    // Saved state.
    ID3D11RenderTargetView* saved_rtvs_[8] = {};
    ID3D11DepthStencilView* saved_dsv_ = nullptr;
    ID3D11VertexShader* saved_vs_ = nullptr;
    ID3D11PixelShader* saved_ps_ = nullptr;
    ID3D11InputLayout* saved_layout_ = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY saved_topology_ = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11ShaderResourceView* saved_vs_srvs_[16] = {};
    ID3D11ShaderResourceView* saved_ps_srvs_[16] = {};
    ID3D11SamplerState* saved_vs_samplers_[16] = {};
    ID3D11SamplerState* saved_ps_samplers_[16] = {};
    ID3D11Buffer* saved_vs_cbs_[14] = {};
    ID3D11Buffer* saved_ps_cbs_[14] = {};
    ID3D11BlendState* saved_blend_ = nullptr;
    FLOAT saved_blend_factor_[4] = {};
    UINT saved_sample_mask_ = 0;
    ID3D11DepthStencilState* saved_dss_ = nullptr;
    UINT saved_stencil_ref_ = 0;
    ID3D11RasterizerState* saved_rs_ = nullptr;
    D3D11_VIEWPORT saved_viewports_[16] = {};
    UINT saved_viewport_count_ = 0;
    D3D11_RECT saved_scissors_[16] = {};
    UINT saved_scissor_count_ = 0;
};

} // namespace liquid
