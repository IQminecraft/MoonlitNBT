#include "liquid_blur.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>


namespace liquid {

namespace {

const char* const kShaderSource = R"(
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut vs_main(uint id : SV_VertexID) {
    VSOut o;
    float2 p = float2((id == 1) ? 3.0 : -1.0, (id == 2) ? -1.0 : -3.0);
    o.pos = float4(p, 0.0, 1.0);
    o.uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}

Texture2D tex : register(t0);
SamplerState samp : register(s0);

cbuffer BlurParams : register(b0) {
    float4 texel;      // xy = 1 / intermediate size
    float4 dir_radius; // xy = direction, z = radius
    float4 rect_center; // xy = region center in pixels
    float4 rect_half;   // xy = half size in pixels, z = corner radius
};

float4 ps_downsample(VSOut i) : SV_Target {
    return tex.Sample(samp, i.uv);
}

float4 ps_blur(VSOut i) : SV_Target {
    static const float w[9] = {
        0.0162, 0.0540, 0.1216, 0.1946, 0.2270,
        0.1946, 0.1216, 0.0540, 0.0162
    };
    float2 step = dir_radius.xy * texel.xy * dir_radius.z;
    float4 sum = 0.0;
    for (int k = -4; k <= 4; ++k) {
        sum += tex.Sample(samp, i.uv + step * (float)k) * w[k + 4];
    }
    return sum;
}

float4 ps_composite(VSOut i) : SV_Target {
    float2 p = i.pos.xy;
    float2 q = abs(p - rect_center.xy) - rect_half.xy + rect_half.z;
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - rect_half.z;
    float aa = max(fwidth(d), 0.0001);
    float alpha = saturate(0.5 - d / aa);
    if (alpha <= 0.0) {
        discard;
    }
    float4 c = tex.Sample(samp, i.uv);
    c.a *= alpha;
    return c;
}
)";

// Use a concrete format for intermediate textures; typeless back buffers
// cannot have views created with a null desc.
DXGI_FORMAT blur_target_format(DXGI_FORMAT format) noexcept {
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: return DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    default: return format;
    }
}

template <typename T>
void safe_release(T*& p) noexcept {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

} // namespace

Blur::Blur() noexcept = default;

Blur::~Blur() {
    shutdown();
}

void Blur::log(const char* message) noexcept {
    if (!message) {
        return;
    }
    last_error_ = message;
    if (log_) {
        log_(message);
    }
}

bool Blur::compile_shaders() noexcept {
    const size_t source_len = std::strlen(kShaderSource);

    auto compile = [this, source_len](const char* entry, const char* target, ID3DBlob** out_blob) -> bool {
        ID3DBlob* blob = nullptr;
        ID3DBlob* errors = nullptr;
        HRESULT hr = D3DCompile(kShaderSource, source_len, "liquid_blur.hlsl",
                                nullptr, nullptr, entry, target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &errors);
        if (FAILED(hr)) {
            if (errors && errors->GetBufferSize() > 0) {
                log(static_cast<const char*>(errors->GetBufferPointer()));
            } else {
                log("blur: shader compile failed");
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
    ID3DBlob* ds_blob = nullptr;
    ID3DBlob* blur_blob = nullptr;
    ID3DBlob* comp_blob = nullptr;

    bool ok = compile("vs_main", "vs_5_0", &vs_blob) &&
              compile("ps_downsample", "ps_5_0", &ds_blob) &&
              compile("ps_blur", "ps_5_0", &blur_blob) &&
              compile("ps_composite", "ps_5_0", &comp_blob);

    if (ok) {
        ok = SUCCEEDED(device_->CreateVertexShader(vs_blob->GetBufferPointer(),
                                    vs_blob->GetBufferSize(), nullptr, &vs_)) &&
             SUCCEEDED(device_->CreatePixelShader(ds_blob->GetBufferPointer(),
                                    ds_blob->GetBufferSize(), nullptr, &ps_downsample_)) &&
             SUCCEEDED(device_->CreatePixelShader(blur_blob->GetBufferPointer(),
                                    blur_blob->GetBufferSize(), nullptr, &ps_blur_)) &&
             SUCCEEDED(device_->CreatePixelShader(comp_blob->GetBufferPointer(),
                                    comp_blob->GetBufferSize(), nullptr, &ps_composite_));
        if (!ok) {
            log("blur: failed to create shader objects");
        }
    }

    safe_release(vs_blob);
    safe_release(ds_blob);
    safe_release(blur_blob);
    safe_release(comp_blob);
    return ok;
}

bool Blur::create_static_objects() noexcept {
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device_->CreateSamplerState(&sd, &linear_clamp_))) {
        log("blur: failed to create sampler state");
        return false;
    }

    D3D11_BUFFER_DESC cbd = {};
    cbd.ByteWidth = sizeof(float) * 16; // four float4
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&cbd, nullptr, &cb_))) {
        log("blur: failed to create constant buffer");
        return false;
    }

    D3D11_BLEND_DESC bd = {};
    bd.RenderTarget[0].BlendEnable = FALSE;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device_->CreateBlendState(&bd, &blend_))) {
        log("blur: failed to create blend state");
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC dsd = {};
    dsd.DepthEnable = FALSE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dsd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    dsd.StencilEnable = FALSE;
    if (FAILED(device_->CreateDepthStencilState(&dsd, &dss_))) {
        log("blur: failed to create depth stencil state");
        return false;
    }

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = TRUE;
    if (FAILED(device_->CreateRasterizerState(&rd, &rs_))) {
        log("blur: failed to create rasterizer state");
        return false;
    }

    return true;
}

bool Blur::initialize(ID3D11Device* device, LogCallback log_callback) noexcept {
    shutdown();
    log_ = std::move(log_callback);
    last_error_.clear();

    if (!device) {
        log("blur: device is null");
        return false;
    }

    device_ = device;
    device_->AddRef();

    if (!compile_shaders() || !create_static_objects()) {
        log("blur: initialize failed");
        shutdown();
        return false;
    }

    initialized_ = true;
    return true;
}

void Blur::release_targets() noexcept {
    safe_release(srv_a_);
    safe_release(rtv_a_);
    safe_release(tex_a_);
    safe_release(srv_b_);
    safe_release(rtv_b_);
    safe_release(tex_b_);
    safe_release(srv_copy_);
    safe_release(rtv_copy_);
    safe_release(tex_copy_);
    target_width_ = 0;
    target_height_ = 0;
    target_w_ = 0;
    target_h_ = 0;
    target_format_ = DXGI_FORMAT_UNKNOWN;
}

void Blur::release_all() noexcept {
    release_targets();
    safe_release(rs_);
    safe_release(dss_);
    safe_release(blend_);
    safe_release(cb_);
    safe_release(linear_clamp_);
    safe_release(ps_composite_);
    safe_release(ps_blur_);
    safe_release(ps_downsample_);
    safe_release(vs_);
    safe_release(device_);
    initialized_ = false;
}

void Blur::shutdown() noexcept {
    release_all();
    log_ = nullptr;
    last_error_.clear();
}

bool Blur::ensure_targets(UINT width, UINT height, DXGI_FORMAT raw_format) noexcept {
    const DXGI_FORMAT format = blur_target_format(raw_format);
    if (tex_a_ && tex_b_ && tex_copy_ &&
        target_width_ == width && target_height_ == height &&
        target_format_ == format) {
        return true;
    }

    release_targets();

    const UINT w = std::max<UINT>(1, width / 4);
    const UINT h = std::max<UINT>(1, height / 4);

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    // Full-resolution copy target: the swapchain backbuffer may not have
    // D3D11_BIND_SHADER_RESOURCE, so copy the backbuffer here first.
    D3D11_TEXTURE2D_DESC cd = {};
    cd.Width = width;
    cd.Height = height;
    cd.MipLevels = 1;
    cd.ArraySize = 1;
    cd.Format = format;
    cd.SampleDesc.Count = 1;
    cd.Usage = D3D11_USAGE_DEFAULT;
    cd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    if (FAILED(device_->CreateTexture2D(&td, nullptr, &tex_a_)) ||
        FAILED(device_->CreateTexture2D(&td, nullptr, &tex_b_)) ||
        FAILED(device_->CreateRenderTargetView(tex_a_, nullptr, &rtv_a_)) ||
        FAILED(device_->CreateRenderTargetView(tex_b_, nullptr, &rtv_b_)) ||
        FAILED(device_->CreateShaderResourceView(tex_a_, nullptr, &srv_a_)) ||
        FAILED(device_->CreateShaderResourceView(tex_b_, nullptr, &srv_b_)) ||
        FAILED(device_->CreateTexture2D(&cd, nullptr, &tex_copy_)) ||
        FAILED(device_->CreateRenderTargetView(tex_copy_, nullptr, &rtv_copy_)) ||
        FAILED(device_->CreateShaderResourceView(tex_copy_, nullptr, &srv_copy_))) {
        log("blur: failed to create intermediate targets");
        release_targets();
        return false;
    }

    target_width_ = width;
    target_height_ = height;
    target_w_ = w;
    target_h_ = h;
    target_format_ = format;
    return true;
}

void Blur::save_state(ID3D11DeviceContext* ctx) noexcept {
    ctx->OMGetRenderTargets(8, saved_rtvs_, &saved_dsv_);
    ctx->VSGetShader(&saved_vs_, nullptr, nullptr);
    ctx->PSGetShader(&saved_ps_, nullptr, nullptr);
    ctx->IAGetInputLayout(&saved_layout_);
    ctx->IAGetPrimitiveTopology(&saved_topology_);
    ctx->VSGetShaderResources(0, 16, saved_vs_srvs_);
    ctx->PSGetShaderResources(0, 16, saved_ps_srvs_);
    ctx->VSGetSamplers(0, 16, saved_vs_samplers_);
    ctx->PSGetSamplers(0, 16, saved_ps_samplers_);
    ctx->VSGetConstantBuffers(0, 14, saved_vs_cbs_);
    ctx->PSGetConstantBuffers(0, 14, saved_ps_cbs_);
    ctx->OMGetBlendState(&saved_blend_, saved_blend_factor_, &saved_sample_mask_);
    ctx->OMGetDepthStencilState(&saved_dss_, &saved_stencil_ref_);
    ctx->RSGetState(&saved_rs_);
    saved_viewport_count_ = 16;
    ctx->RSGetViewports(&saved_viewport_count_, saved_viewports_);
    saved_scissor_count_ = 16;
    ctx->RSGetScissorRects(&saved_scissor_count_, saved_scissors_);
}

void Blur::restore_state(ID3D11DeviceContext* ctx) noexcept {
    ctx->OMSetRenderTargets(8, saved_rtvs_, saved_dsv_);
    ctx->VSSetShader(saved_vs_, nullptr, 0);
    ctx->PSSetShader(saved_ps_, nullptr, 0);
    ctx->IASetInputLayout(saved_layout_);
    ctx->IASetPrimitiveTopology(saved_topology_);
    ctx->VSSetShaderResources(0, 16, saved_vs_srvs_);
    ctx->PSSetShaderResources(0, 16, saved_ps_srvs_);
    ctx->VSSetSamplers(0, 16, saved_vs_samplers_);
    ctx->PSSetSamplers(0, 16, saved_ps_samplers_);
    ctx->VSSetConstantBuffers(0, 14, saved_vs_cbs_);
    ctx->PSSetConstantBuffers(0, 14, saved_ps_cbs_);
    ctx->OMSetBlendState(saved_blend_, saved_blend_factor_, saved_sample_mask_);
    ctx->OMSetDepthStencilState(saved_dss_, saved_stencil_ref_);
    ctx->RSSetState(saved_rs_);
    if (saved_viewport_count_ > 0) {
        ctx->RSSetViewports(saved_viewport_count_, saved_viewports_);
    }
    if (saved_scissor_count_ > 0) {
        ctx->RSSetScissorRects(saved_scissor_count_, saved_scissors_);
    }

    for (auto*& p : saved_rtvs_) safe_release(p);
    safe_release(saved_dsv_);
    safe_release(saved_vs_);
    safe_release(saved_ps_);
    safe_release(saved_layout_);
    for (auto*& p : saved_vs_srvs_) safe_release(p);
    for (auto*& p : saved_ps_srvs_) safe_release(p);
    for (auto*& p : saved_vs_samplers_) safe_release(p);
    for (auto*& p : saved_ps_samplers_) safe_release(p);
    for (auto*& p : saved_vs_cbs_) safe_release(p);
    for (auto*& p : saved_ps_cbs_) safe_release(p);
    safe_release(saved_blend_);
    safe_release(saved_dss_);
    safe_release(saved_rs_);
}

void Blur::draw_fullscreen(ID3D11DeviceContext* ctx) noexcept {
    ctx->Draw(3, 0);
}

bool Blur::update_constants(ID3D11DeviceContext* ctx,
                            float texel_x,
                            float texel_y,
                            float dir_x,
                            float dir_y,
                            float radius,
                            float rect_cx,
                            float rect_cy,
                            float rect_hx,
                            float rect_hy,
                            float corner_radius) noexcept {
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(ctx->Map(cb_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        log("blur: constant buffer map failed");
        return false;
    }
    float data[16] = {texel_x, texel_y, 0.0f, 0.0f,
                      dir_x, dir_y, radius, 0.0f,
                      rect_cx, rect_cy, 0.0f, 0.0f,
                      rect_hx, rect_hy, corner_radius, 0.0f};
    std::memcpy(mapped.pData, data, sizeof(data));
    ctx->Unmap(cb_, 0);
    return true;
}

bool Blur::render(ID3D11DeviceContext* ctx,
                  ID3D11RenderTargetView* backbuffer,
                  UINT width,
                  UINT height,
                  const RECT* regions,
                  size_t region_count,
                  float radius_scale) noexcept {
    if (!regions || region_count == 0) {
        // Preserve argument validation from the BlurRegion version below.
        if (!initialized_ || !device_) {
            log("blur: render called before initialize");
            return false;
        }
        if (!ctx || !backbuffer || width == 0 || height == 0) {
            log("blur: invalid render arguments");
            return false;
        }
        return true;
    }

    // Convert RECT list to BlurRegion list with radius 0 and delegate.
    std::vector<BlurRegion> converted;
    try {
        converted.resize(region_count);
    } catch (...) {
        log("blur: failed to allocate region list");
        return false;
    }
    for (size_t i = 0; i < region_count; ++i) {
        converted[i].rect = regions[i];
        converted[i].radius = 0.0f;
    }
    return render(ctx, backbuffer, width, height,
                  converted.data(), converted.size(), radius_scale);
}

bool Blur::render(ID3D11DeviceContext* ctx,
                  ID3D11RenderTargetView* backbuffer,
                  UINT width,
                  UINT height,
                  const BlurRegion* regions,
                  size_t count,
                  float radius_scale) noexcept {
    if (!initialized_ || !device_) {
        log("blur: render called before initialize");
        return false;
    }
    if (!ctx || !backbuffer || width == 0 || height == 0) {
        log("blur: invalid render arguments");
        return false;
    }
    if (!regions || count == 0) {
        return true;
    }

    ID3D11Resource* res = nullptr;
    ID3D11Texture2D* tex = nullptr;

    backbuffer->GetResource(&res);
    if (!res) {
        log("blur: failed to get backbuffer resource");
        return false;
    }
    if (FAILED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex))) || !tex) {
        safe_release(res);
        log("blur: backbuffer is not a Texture2D");
        return false;
    }
    // `res` stays alive for CopyResource; `tex` is used for the desc.

    D3D11_TEXTURE2D_DESC desc = {};
    tex->GetDesc(&desc);

    if (desc.SampleDesc.Count > 1) {
        log("blur: MSAA backbuffer is not supported (ResolveSubresource not implemented)");
        safe_release(tex);
        safe_release(res);
        return false;
    }

    if (!ensure_targets(width, height, desc.Format)) {
        safe_release(tex);
        safe_release(res);
        return false;
    }

    float radius = std::isfinite(radius_scale) ? radius_scale : 1.0f;
    radius = std::clamp(radius, 0.0f, 4.0f);

    // Work only over the union of the blur regions (plus the blur
    // tap reach): copying the whole back buffer and running the
    // downsample/blur passes fullscreen every frame cost far more
    // than the panel area needs. Pixels inside the regions are
    // identical: the margin covers the 4-tap reach at 1/4 res
    // (4 quarter texels = 16 full-res pixels) plus filtering slack.
    LONG ul = static_cast<LONG>(width), ut = static_cast<LONG>(height);
    LONG ur = 0, ub = 0;
    for (size_t i = 0; i < count; ++i) {
        ul = std::min(ul, std::max<LONG>(regions[i].rect.left, 0));
        ut = std::min(ut, std::max<LONG>(regions[i].rect.top, 0));
        ur = std::max(ur, std::min<LONG>(regions[i].rect.right,
                                         static_cast<LONG>(width)));
        ub = std::max(ub, std::min<LONG>(regions[i].rect.bottom,
                                         static_cast<LONG>(height)));
    }
    if (ur <= ul || ub <= ut) return true;
    // Tap reach is 4 quarter texels * radius; keep margin above it.
    const LONG kMargin = 28 * static_cast<LONG>(std::ceil(std::max(radius, 1.0f)));
    const LONG cl = std::max<LONG>(ul - kMargin, 0);
    const LONG ct = std::max<LONG>(ut - kMargin, 0);
    const LONG cr = std::min<LONG>(ur + kMargin, static_cast<LONG>(width));
    const LONG cb = std::min<LONG>(ub + kMargin, static_cast<LONG>(height));
    // Quarter-res scissor covering the same area.
    D3D11_RECT quarter_rect = {
        std::max<LONG>(cl / 4 - 1, 0), std::max<LONG>(ct / 4 - 1, 0),
        std::min<LONG>(cr / 4 + 2, static_cast<LONG>(target_w_)),
        std::min<LONG>(cb / 4 + 2, static_cast<LONG>(target_h_))};

    save_state(ctx);

    bool ok = true;
    D3D11_VIEWPORT vp = {};
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    ID3D11ShaderResourceView* null_srv = nullptr;

    // Common pipeline state.
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_, nullptr, 0);
    ctx->PSSetSamplers(0, 1, &linear_clamp_);
    ctx->PSSetConstantBuffers(0, 1, &cb_);
    ctx->OMSetBlendState(blend_, nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(dss_, 0);
    ctx->RSSetState(rs_);

    // 0) Copy the region union of the backbuffer to the temp texture
    // (same coordinates, so downstream UVs are unchanged).
    // Unbind RTVs and the PS SRV slot first so the copy is not blocked.
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->PSSetShaderResources(0, 1, &null_srv);
    {
        D3D11_BOX box{};
        box.left = static_cast<UINT>(cl);
        box.top = static_cast<UINT>(ct);
        box.right = static_cast<UINT>(cr);
        box.bottom = static_cast<UINT>(cb);
        box.back = 1;
        ctx->CopySubresourceRegion(tex_copy_, 0, box.left, box.top, 0,
                                   res, 0, &box);
    }
    safe_release(tex);
    safe_release(res);

    // 1) Downsample temp copy -> A.
    vp.Width = static_cast<float>(target_w_);
    vp.Height = static_cast<float>(target_h_);
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetScissorRects(1, &quarter_rect);
    ctx->OMSetRenderTargets(1, &rtv_a_, nullptr);
    ctx->PSSetShader(ps_downsample_, nullptr, 0);
    ctx->PSSetShaderResources(0, 1, &srv_copy_);
    draw_fullscreen(ctx);

    // 2) Horizontal blur A -> B.
    ctx->PSSetShaderResources(0, 1, &null_srv);
    ok = update_constants(ctx, 1.0f / static_cast<float>(target_w_),
                          1.0f / static_cast<float>(target_h_), 1.0f, 0.0f, radius,
                          0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    if (ok) {
        ctx->OMSetRenderTargets(1, &rtv_b_, nullptr);
        ctx->PSSetShader(ps_blur_, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &srv_a_);
        draw_fullscreen(ctx);
    }

    // 3) Vertical blur B -> A.
    if (ok) {
        ctx->PSSetShaderResources(0, 1, &null_srv);
        ok = update_constants(ctx, 1.0f / static_cast<float>(target_w_),
                              1.0f / static_cast<float>(target_h_), 0.0f, 1.0f, radius,
                              0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    }
    if (ok) {
        ctx->OMSetRenderTargets(1, &rtv_a_, nullptr);
        ctx->PSSetShader(ps_blur_, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &srv_b_);
        draw_fullscreen(ctx);
    }

    // 4) Composite A into each region of the backbuffer.
    if (ok) {
        ctx->PSSetShaderResources(0, 1, &null_srv);
        vp.Width = static_cast<float>(width);
        vp.Height = static_cast<float>(height);
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetRenderTargets(1, &backbuffer, nullptr);
        ctx->PSSetShader(ps_composite_, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &srv_a_);
        for (size_t i = 0; i < count && ok; ++i) {
            LONG l = std::max<LONG>(regions[i].rect.left, 0);
            LONG t = std::max<LONG>(regions[i].rect.top, 0);
            LONG r = std::min<LONG>(regions[i].rect.right, static_cast<LONG>(width));
            LONG b = std::min<LONG>(regions[i].rect.bottom, static_cast<LONG>(height));
            if (r <= l || b <= t) {
                continue;
            }
            const float half_w = static_cast<float>(r - l) * 0.5f;
            const float half_h = static_cast<float>(b - t) * 0.5f;
            float cr = std::isfinite(regions[i].radius) ? regions[i].radius : 0.0f;
            cr = std::clamp(cr, 0.0f, std::min(half_w, half_h));
            ok = update_constants(ctx,
                                  1.0f / static_cast<float>(target_w_),
                                  1.0f / static_cast<float>(target_h_),
                                  0.0f, 0.0f, radius,
                                  static_cast<float>(l + r) * 0.5f,
                                  static_cast<float>(t + b) * 0.5f,
                                  half_w, half_h, cr);
            if (!ok) {
                break;
            }
            D3D11_RECT rc = {l, t, r, b};
            ctx->RSSetScissorRects(1, &rc);
            draw_fullscreen(ctx);
        }
    }

    // Unbind SRVs before releasing/restoring to avoid hazards.
    ctx->PSSetShaderResources(0, 1, &null_srv);
    restore_state(ctx);
    return ok;
}

/*
Open questions (未確定点):
- MSAA backbuffer (SampleDesc.Count > 1): this version returns false and logs.
  Need to add ResolveSubresource into an MSAA-free temp texture, then use that SRV.
- Backbuffer format: the intermediate textures use the backbuffer format.
  If the format is sRGB, sampling returns linear values and blur runs in linear space.
  If the game expects gamma-space blur (for a UI overlay), use a UNORM intermediate
  and convert explicitly. Confirm the target swapchain format on MoonlitNBT.
- Blur radius vs radius_scale: radius_scale is clamped to [0,4] and used as the
  tap spacing in 1/4-resolution texels. The exact on-screen blur strength should be
  tuned against the real UI scale (DPI / GUI scale).
- Regions are plain rectangles. Rounded-corner clipping belongs to Part 3;
  Part 3 may need a mask texture or SDF shader input in the composite pass.
- Creating the backbuffer SRV every frame costs one COM allocation per frame.
  A cache keyed by the backbuffer resource pointer could be added after Part 1
  exposes resize events. The current approach is safe across ResizeBuffers.
- State saving reads all 16 PS SRV slots and 14 VS/PS constant buffer slots.
  If a device uses more slots (PS SRV up to 128 on D3D11.1+), those are not saved.
  Only slot 0 is modified by this component.
- Device-lost: if the device is lost, creating targets/SRVs fails and render returns
  false. Re-initialize after device recreation. No automatic recovery here.
- Thread safety: render() assumes it is called on the Present thread, like Part 1.
  No mutex protects the shared GPU state.
- Scissor/RS restore: if the game had scissor rects count 0 or viewport count 0 before
  render, the restore skips the set call, leaving this component's settings. Normal
  D3D11 usage always has at least one viewport; confirm for the target game.
- HLSL is compiled at runtime on initialize. Startup cost is small, but consider
  precompiled shader bytecode if startup latency matters.
*/
} // namespace liquid
