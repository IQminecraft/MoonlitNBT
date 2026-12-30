#pragma once

// Part 3: Rounded-rectangle SDF renderer.
// - Draws filled / bordered rounded rectangles with soft shadows using instanced quads.
// - A quad is generated in the vertex shader from SV_VertexID (no vertex buffer).
// - Pixel coordinates, RGBA float 0..1 (straight alpha).
// - Pill shape: set radius = min(w, h) / 2.
// - Saves and restores every context state it touches. Does not change OM RTV/DSV.
// - Errors use bool + log callback. No exceptions.
// - Open questions are listed at the end of liquid_sdf.cpp.

#include <d3d11.h>

#include <cstddef>
#include <functional>
#include <string>

namespace liquid {

struct SdfRect {
    float x, y, w, h;       // pixel rectangle (top-left origin)
    float radius;           // corner radius in pixels; use min(w,h)/2 for a pill
    float fill[4];          // RGBA 0..1, straight alpha
    float border[4];        // RGBA 0..1, straight alpha
    float border_width;     // pixels, drawn inside the shape
    float shadow_alpha;     // 0..1, shadow color is black
    float shadow_offset_y;  // pixels, positive = downward
    float shadow_blur;      // pixels, soft edge width
};

class SdfRenderer {
public:
    using LogCallback = std::function<void(const char* message)>;

    SdfRenderer() noexcept;
    ~SdfRenderer();

    SdfRenderer(const SdfRenderer&) = delete;
    SdfRenderer& operator=(const SdfRenderer&) = delete;

    // Compiles shaders and creates static objects. Safe to call again.
    // Never throws.
    bool initialize(ID3D11Device* device, LogCallback log_callback) noexcept;

    // Releases all COM objects. Safe to call more than once. Never throws.
    void shutdown() noexcept;

    // Draws `rects` onto the currently bound render target.
    // `rects` are in pixel coordinates for a target of size width x height.
    // At most 512 rectangles are drawn; the rest are dropped with a log.
    // Never throws.
    bool draw(ID3D11DeviceContext* ctx,
              UINT width,
              UINT height,
              const SdfRect* rects,
              size_t count) noexcept;

private:
    static constexpr size_t kMaxRects = 512;

    bool compile_shaders() noexcept;
    bool create_static_objects() noexcept;
    void release_all() noexcept;
    void log(const char* message) noexcept;

    void save_state(ID3D11DeviceContext* ctx) noexcept;
    void restore_state(ID3D11DeviceContext* ctx) noexcept;

    LogCallback log_;
    std::string last_error_;

    ID3D11Device* device_ = nullptr;
    bool initialized_ = false;

    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader* ps_ = nullptr;
    ID3D11InputLayout* layout_ = nullptr;
    ID3D11Buffer* vb_ = nullptr;
    ID3D11Buffer* cb_ = nullptr;
    ID3D11BlendState* blend_ = nullptr;
    ID3D11DepthStencilState* dss_ = nullptr;
    ID3D11RasterizerState* rs_ = nullptr;

    UINT vb_capacity_ = 0;

    // Saved state.
    ID3D11VertexShader* saved_vs_ = nullptr;
    ID3D11PixelShader* saved_ps_ = nullptr;
    ID3D11InputLayout* saved_layout_ = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY saved_topology_ = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11Buffer* saved_vb0_ = nullptr;
    UINT saved_vb0_stride_ = 0;
    UINT saved_vb0_offset_ = 0;
    ID3D11Buffer* saved_vb1_ = nullptr;
    UINT saved_vb1_stride_ = 0;
    UINT saved_vb1_offset_ = 0;
    ID3D11Buffer* saved_vs_cbs_[14] = {};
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
