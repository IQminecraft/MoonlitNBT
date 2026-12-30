#include "liquid_sdf.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>


namespace liquid {

namespace {

// Pill shape: set radius = min(w, h) / 2. The shader clamps radius to that value.
const char* const kShaderSource = R"(
cbuffer Screen : register(b0) {
    float4 screen; // xy = target width, height in pixels
};

struct VSIn {
    float4 rect   : RECT;   // x, y, w, h in pixels
    float4 shape  : SHAPE;  // radius, border_width, shadow_alpha, shadow_offset_y
    float4 fill   : FILL;   // rgba straight alpha
    float4 border : BORDER; // rgba straight alpha
    float4 extra  : EXTRA;  // shadow_blur, pad, 0, 0
};

struct VSOut {
    float4 pos : SV_Position;
    float2 pix : TEXCOORD0;
    nointerpolation float4 rect   : RECT;
    nointerpolation float4 shape  : SHAPE;
    nointerpolation float4 fill   : FILL;
    nointerpolation float4 border : BORDER;
    nointerpolation float4 extra  : EXTRA;
};

VSOut vs_main(uint id : SV_VertexID, VSIn input) {
    VSOut o;
    // Triangle strip corners: 0=(0,0), 1=(1,0), 2=(0,1), 3=(1,1).
    float2 corner = float2((id & 1u) ? 1.0 : 0.0, (id & 2u) ? 1.0 : 0.0);

    // Expand the quad so shadow and anti-aliased edges are not clipped.
    float pad = input.extra.x + abs(input.shape.w) + 2.0;
    float2 top_left = input.rect.xy - pad;
    float2 bottom_right = input.rect.xy + input.rect.zw + pad;
    float2 pixel = lerp(top_left, bottom_right, corner);

    float2 ndc;
    ndc.x = pixel.x / screen.x * 2.0 - 1.0;
    ndc.y = 1.0 - pixel.y / screen.y * 2.0;

    o.pos = float4(ndc, 0.0, 1.0);
    o.pix = pixel;
    o.rect = input.rect;
    o.shape = input.shape;
    o.fill = input.fill;
    o.border = input.border;
    o.extra = input.extra;
    return o;
}

float sd_round_box(float2 p, float2 half_size, float radius) {
    float2 q = abs(p) - half_size + radius;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
}

float4 ps_main(VSOut i) : SV_Target {
    float2 size = i.rect.zw;
    float2 center = i.rect.xy + size * 0.5;
    float2 p = i.pix - center;
    float2 half_size = size * 0.5;
    float radius = clamp(i.shape.x, 0.0, min(half_size.x, half_size.y));

    float d = sd_round_box(p, half_size, radius);
    float aa = max(fwidth(d), 0.0001);

    // Outer coverage (whole shape).
    float shape_a = saturate(0.5 - d / aa);

    // Inner coverage (inside border).
    float bw = max(i.shape.y, 0.0);
    float inner = (bw > 0.0) ? saturate(0.5 - (d + bw) / aa) : shape_a;
    float border_cov = saturate(shape_a - inner);

    // Shadow: same rounded box offset down, with a soft edge.
    float2 ps = p - float2(0.0, i.shape.w);
    float ds = sd_round_box(ps, half_size, radius);
    float blur = max(i.extra.x, 0.0);
    float soft = max(blur * 2.0, aa);
    float shadow_cov = saturate(0.5 - ds / soft) * saturate(i.shape.z);

    // Straight-alpha layering: shadow (black) -> fill -> border.
    float3 color = float3(0.0, 0.0, 0.0);
    float alpha = shadow_cov;

    float fa = saturate(i.fill.a) * inner;
    float out_a = fa + alpha * (1.0 - fa);
    if (out_a > 0.0) {
        color = (i.fill.rgb * fa + color * alpha * (1.0 - fa)) / out_a;
    }
    alpha = out_a;

    float ba = saturate(i.border.a) * border_cov;
    out_a = ba + alpha * (1.0 - ba);
    if (out_a > 0.0) {
        color = (i.border.rgb * ba + color * alpha * (1.0 - ba)) / out_a;
    }
    alpha = out_a;

    return float4(color, alpha);
}
)";

struct InstanceData {
    float rect[4];
    float shape[4];
    float fill[4];
    float border[4];
    float extra[4];
};

template <typename T>
void safe_release(T*& p) noexcept {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

} // namespace

SdfRenderer::SdfRenderer() noexcept = default;

SdfRenderer::~SdfRenderer() {
    shutdown();
}

void SdfRenderer::log(const char* message) noexcept {
    if (!message) {
        return;
    }
    last_error_ = message;
    if (log_) {
        log_(message);
    }
}

bool SdfRenderer::compile_shaders() noexcept {
    const size_t source_len = std::strlen(kShaderSource);

    auto compile = [this, source_len](const char* entry, const char* target, ID3DBlob** out_blob) -> bool {
        ID3DBlob* blob = nullptr;
        ID3DBlob* errors = nullptr;
        HRESULT hr = D3DCompile(kShaderSource, source_len, "liquid_sdf.hlsl",
                                nullptr, nullptr, entry, target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &errors);
        if (FAILED(hr)) {
            if (errors && errors->GetBufferSize() > 0) {
                log(static_cast<const char*>(errors->GetBufferPointer()));
            } else {
                log("sdf: shader compile failed");
            }
            safe_release(errors);
            safe_release(blob);
            return false;
        }
        safe_release(errors);
        *out_blob = blob;
        return blob != nullptr;
    };

    ID3DBlob* vs_blob = nullptr;
    ID3DBlob* ps_blob = nullptr;

    bool ok = compile("vs_main", "vs_5_0", &vs_blob) &&
              compile("ps_main", "ps_5_0", &ps_blob);

    if (ok) {
        ok = SUCCEEDED(device_->CreateVertexShader(vs_blob->GetBufferPointer(),
                                vs_blob->GetBufferSize(), nullptr, &vs_)) &&
             SUCCEEDED(device_->CreatePixelShader(ps_blob->GetBufferPointer(),
                                ps_blob->GetBufferSize(), nullptr, &ps_));
        if (!ok) {
            log("sdf: failed to create shader objects");
        }
    }

    if (ok) {
        const D3D11_INPUT_ELEMENT_DESC elems[] = {
            {"RECT",   0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0,
             D3D11_INPUT_PER_INSTANCE_DATA, 1},
            {"SHAPE",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16,
             D3D11_INPUT_PER_INSTANCE_DATA, 1},
            {"FILL",   0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32,
             D3D11_INPUT_PER_INSTANCE_DATA, 1},
            {"BORDER", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48,
             D3D11_INPUT_PER_INSTANCE_DATA, 1},
            {"EXTRA",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 64,
             D3D11_INPUT_PER_INSTANCE_DATA, 1},
        };
        ok = SUCCEEDED(device_->CreateInputLayout(elems,
                                static_cast<UINT>(sizeof(elems) / sizeof(elems[0])),
                                vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
                                &layout_));
        if (!ok) {
            log("sdf: failed to create input layout");
        }
    }

    safe_release(vs_blob);
    safe_release(ps_blob);
    return ok;
}

bool SdfRenderer::create_static_objects() noexcept {
    D3D11_BUFFER_DESC cbd = {};
    cbd.ByteWidth = sizeof(float) * 4; // screen width, height, 0, 0
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&cbd, nullptr, &cb_))) {
        log("sdf: failed to create constant buffer");
        return false;
    }

    // Fixed capacity: at most kMaxRects instances.
    D3D11_BUFFER_DESC vbd = {};
    vbd.ByteWidth = static_cast<UINT>(sizeof(InstanceData) * kMaxRects);
    vbd.Usage = D3D11_USAGE_DYNAMIC;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    vbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&vbd, nullptr, &vb_))) {
        log("sdf: failed to create instance buffer");
        return false;
    }
    vb_capacity_ = static_cast<UINT>(kMaxRects);

    D3D11_BLEND_DESC bd = {};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device_->CreateBlendState(&bd, &blend_))) {
        log("sdf: failed to create blend state");
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC dsd = {};
    dsd.DepthEnable = FALSE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dsd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    dsd.StencilEnable = FALSE;
    if (FAILED(device_->CreateDepthStencilState(&dsd, &dss_))) {
        log("sdf: failed to create depth stencil state");
        return false;
    }

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = FALSE;
    if (FAILED(device_->CreateRasterizerState(&rd, &rs_))) {
        log("sdf: failed to create rasterizer state");
        return false;
    }

    return true;
}

bool SdfRenderer::initialize(ID3D11Device* device, LogCallback log_callback) noexcept {
    shutdown();
    log_ = std::move(log_callback);
    last_error_.clear();

    if (!device) {
        log("sdf: device is null");
        return false;
    }

    device_ = device;
    device_->AddRef();

    if (!compile_shaders() || !create_static_objects()) {
        log("sdf: initialize failed");
        shutdown();
        return false;
    }

    initialized_ = true;
    return true;
}

void SdfRenderer::release_all() noexcept {
    safe_release(rs_);
    safe_release(dss_);
    safe_release(blend_);
    safe_release(vb_);
    safe_release(cb_);
    safe_release(layout_);
    safe_release(ps_);
    safe_release(vs_);
    safe_release(device_);
    vb_capacity_ = 0;
    initialized_ = false;
}

void SdfRenderer::shutdown() noexcept {
    release_all();
    log_ = nullptr;
    last_error_.clear();
}

void SdfRenderer::save_state(ID3D11DeviceContext* ctx) noexcept {
    ctx->VSGetShader(&saved_vs_, nullptr, nullptr);
    ctx->PSGetShader(&saved_ps_, nullptr, nullptr);
    ctx->IAGetInputLayout(&saved_layout_);
    ctx->IAGetPrimitiveTopology(&saved_topology_);

    UINT stride = 0;
    UINT offset = 0;
    ctx->IAGetVertexBuffers(0, 1, &saved_vb0_, &stride, &offset);
    saved_vb0_stride_ = stride;
    saved_vb0_offset_ = offset;
    stride = 0;
    offset = 0;
    ctx->IAGetVertexBuffers(1, 1, &saved_vb1_, &stride, &offset);
    saved_vb1_stride_ = stride;
    saved_vb1_offset_ = offset;

    ctx->VSGetConstantBuffers(0, 14, saved_vs_cbs_);

    ctx->OMGetBlendState(&saved_blend_, saved_blend_factor_, &saved_sample_mask_);
    ctx->OMGetDepthStencilState(&saved_dss_, &saved_stencil_ref_);
    ctx->RSGetState(&saved_rs_);

    saved_viewport_count_ = 16;
    ctx->RSGetViewports(&saved_viewport_count_, saved_viewports_);
    saved_scissor_count_ = 16;
    ctx->RSGetScissorRects(&saved_scissor_count_, saved_scissors_);
}

void SdfRenderer::restore_state(ID3D11DeviceContext* ctx) noexcept {
    ctx->VSSetShader(saved_vs_, nullptr, 0);
    ctx->PSSetShader(saved_ps_, nullptr, 0);
    ctx->IASetInputLayout(saved_layout_);
    ctx->IASetPrimitiveTopology(saved_topology_);

    ctx->IASetVertexBuffers(0, 1, &saved_vb0_, &saved_vb0_stride_, &saved_vb0_offset_);
    ctx->IASetVertexBuffers(1, 1, &saved_vb1_, &saved_vb1_stride_, &saved_vb1_offset_);

    ctx->VSSetConstantBuffers(0, 14, saved_vs_cbs_);

    ctx->OMSetBlendState(saved_blend_, saved_blend_factor_, saved_sample_mask_);
    ctx->OMSetDepthStencilState(saved_dss_, saved_stencil_ref_);
    ctx->RSSetState(saved_rs_);

    if (saved_viewport_count_ > 0) {
        ctx->RSSetViewports(saved_viewport_count_, saved_viewports_);
    }
    if (saved_scissor_count_ > 0) {
        ctx->RSSetScissorRects(saved_scissor_count_, saved_scissors_);
    }

    safe_release(saved_vs_);
    safe_release(saved_ps_);
    safe_release(saved_layout_);
    safe_release(saved_vb0_);
    safe_release(saved_vb1_);
    for (auto*& p : saved_vs_cbs_) safe_release(p);
    safe_release(saved_blend_);
    safe_release(saved_dss_);
    safe_release(saved_rs_);
}

bool SdfRenderer::draw(ID3D11DeviceContext* ctx,
                       UINT width,
                       UINT height,
                       const SdfRect* rects,
                       size_t count) noexcept {
    if (!initialized_ || !device_) {
        log("sdf: draw called before initialize");
        return false;
    }
    if (!ctx || width == 0 || height == 0) {
        log("sdf: invalid draw arguments");
        return false;
    }
    if (!rects || count == 0) {
        return true;
    }
    if (count > kMaxRects) {
        log("sdf: more than 512 rectangles; extra rectangles are dropped");
        count = kMaxRects;
    }

    // Fill the dynamic instance buffer.
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(ctx->Map(vb_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        log("sdf: instance buffer map failed");
        return false;
    }
    auto* dst = static_cast<InstanceData*>(mapped.pData);
    for (size_t idx = 0; idx < count; ++idx) {
        const SdfRect& r = rects[idx];
        InstanceData& d = dst[idx];
        d.rect[0] = r.x;
        d.rect[1] = r.y;
        d.rect[2] = r.w;
        d.rect[3] = r.h;
        d.shape[0] = r.radius;
        d.shape[1] = r.border_width;
        d.shape[2] = r.shadow_alpha;
        d.shape[3] = r.shadow_offset_y;
        std::memcpy(d.fill, r.fill, sizeof(d.fill));
        std::memcpy(d.border, r.border, sizeof(d.border));
        d.extra[0] = r.shadow_blur;
        d.extra[1] = 0.0f;
        d.extra[2] = 0.0f;
        d.extra[3] = 0.0f;
    }
    ctx->Unmap(vb_, 0);

    // Update the screen-size constant buffer.
    D3D11_MAPPED_SUBRESOURCE cbm = {};
    if (FAILED(ctx->Map(cb_, 0, D3D11_MAP_WRITE_DISCARD, 0, &cbm))) {
        log("sdf: constant buffer map failed");
        return false;
    }
    float screen[4] = {static_cast<float>(width), static_cast<float>(height), 0.0f, 0.0f};
    std::memcpy(cbm.pData, screen, sizeof(screen));
    ctx->Unmap(cb_, 0);

    save_state(ctx);

    const UINT stride = static_cast<UINT>(sizeof(InstanceData));
    const UINT zero = 0;
    ctx->IASetInputLayout(layout_);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->IASetVertexBuffers(1, 1, &vb_, &stride, &zero);

    ctx->VSSetShader(vs_, nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cb_);
    ctx->PSSetShader(ps_, nullptr, 0);

    ctx->OMSetBlendState(blend_, nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(dss_, 0);
    ctx->RSSetState(rs_);

    D3D11_VIEWPORT vp = {};
    vp.Width = static_cast<float>(width);
    vp.Height = static_cast<float>(height);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);

    ctx->DrawInstanced(4, static_cast<UINT>(count), 0, 0);

    restore_state(ctx);
    return true;
}

/*
Open questions (未確定点):
- Shadow is composited in the pixel shader as black (RGB = 0). If colored shadows
  are needed, add a shadow color field (or a new float4) to SdfRect / InstanceData.
- Shadow blur is a simple linear falloff (saturate(0.5 - sd / (2 * blur))), not a
  true Gaussian. Tune shadow_blur values against the real UI.
- Straight-alpha layering inside the shader: the final output alpha is unpremultiplied
  so SrcAlpha/InvSrcAlpha blending works for RGB. The destination alpha channel is
  blended as alpha, which is fine for an opaque backbuffer but not for RTs that use
  destination alpha. Confirm whether MoonlitNBT renders to an alpha-aware target.
- The shader assumes the render target viewport is (0, 0, width, height). draw() sets
  that viewport and restores the old one. If Part 1 changes the viewport later, the
  pixel-to-NDC mapping stays correct because draw() sets it every call.
- Rounded corners are circular (sdRoundBox). Squircle/superellipse corners would need
  a different SDF.
- draw() does not change OM RTV/DSV; it draws to the currently bound RTV. The caller
  must bind the backbuffer RTV before calling (Part 1 already does).
- Instance buffer capacity is fixed at 512 (40 KB). Counts above 512 are dropped with
  a log every call; log throttling may be needed if a caller often exceeds 512.
- No batching across draw() calls. Each call does one Map DISCARD for instances and one
  for screen size.
- HLSL is compiled at runtime on initialize(). Precompiled bytecode can replace this
  if startup latency matters.
- Device-lost: buffer/shader creation fails and draw returns false. Recreate the
  device and call initialize() again.
- Thread safety: draw() assumes the Present thread, like Parts 1 and 2.
- State restore skips viewport/scissor set if the saved count was 0. Normal D3D11 usage
  always has at least one viewport.
- Input layout is created from the same VS blob, so bytecode and layout stay in sync.
  If shaders are replaced with precompiled bytecode, regenerate the layout from them.
*/
} // namespace liquid
