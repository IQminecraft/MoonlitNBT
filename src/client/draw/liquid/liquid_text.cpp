#include "liquid_text.hpp"

#include <d3dcompiler.h>
#include <dxgi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>


namespace liquid {

namespace {

template <typename T>
void safe_release(T*& p) noexcept {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

} // namespace

TextRenderer::TextRenderer() noexcept = default;

TextRenderer::~TextRenderer() {
    shutdown();
}

void TextRenderer::log(const char* message) noexcept {
    if (!message) {
        return;
    }
    last_error_ = message;
    // Throttle: the same failure repeats every frame (e.g. D2D target
    // creation); log it once until a different message or a success.
    if (last_logged_ == message) {
        return;
    }
    last_logged_ = message;
    if (log_) {
        log_(message);
    }
}

int TextRenderer::make_size_key(float size_px) noexcept {
    if (!std::isfinite(size_px) || size_px <= 0.0f) {
        return 0;
    }
    const float clamped = std::clamp(size_px, 1.0f, 512.0f);
    return static_cast<int>(clamped * 100.0f + 0.5f);
}

bool TextRenderer::initialize(ID3D11Device* device, LogCallback log_callback) noexcept {
    shutdown();
    log_ = std::move(log_callback);
    last_error_.clear();

    if (!device) {
        log("text: device is null");
        return false;
    }
    device_ = device;
    device_->AddRef();

    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d_factory_);
    if (FAILED(hr) || !d2d_factory_) {
        log("text: failed to create D2D1 factory");
        shutdown();
        return false;
    }

    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED,
                             __uuidof(IDWriteFactory),
                             reinterpret_cast<IUnknown**>(&dwrite_factory_));
    if (FAILED(hr) || !dwrite_factory_) {
        log("text: failed to create DWrite factory");
        shutdown();
        return false;
    }

    initialized_ = true;
    return true;
}

void TextRenderer::release_render_target() noexcept {
    if (in_batch_) {
        if (render_target_) {
            render_target_->EndDraw();
        }
        in_batch_ = false;
        safe_release(batch_ctx_);
        safe_release(batch_rtv_);
        batch_target_ = nullptr;
        batch_width_ = 0;
        batch_height_ = 0;
    }
    safe_release(brush_);
    safe_release(render_target_);
    safe_release(intermediate_srv_);
    safe_release(intermediate_rtv_);
    safe_release(intermediate_);
    using_intermediate_ = false;
    intermediate_width_ = 0;
    intermediate_height_ = 0;
    safe_release(cached_target_);
    cached_width_ = 0;
    cached_height_ = 0;
}

void TextRenderer::release_all() noexcept {
    for (auto& e : layouts_) {
        safe_release(e.layout);
    }
    layouts_.clear();

    for (auto& e : formats_) {
        safe_release(e.format);
    }
    formats_.clear();

    release_render_target();
    safe_release(composite_vs_);
    safe_release(composite_ps_);
    safe_release(composite_sampler_);
    safe_release(composite_blend_);
    safe_release(composite_dss_);
    safe_release(composite_rs_);
    composite_tried_ = false;
    composite_ready_ = false;
    last_logged_.clear();
    safe_release(dwrite_factory_);
    safe_release(d2d_factory_);
    safe_release(device_);
    initialized_ = false;
}

void TextRenderer::shutdown() noexcept {
    release_all();
    log_ = nullptr;
    last_error_.clear();
}

bool TextRenderer::create_composite_objects() noexcept {
    if (composite_ready_) return true;
    if (composite_tried_) return false;
    composite_tried_ = true;
    if (!device_) return false;

    static const char* kVs =
        "struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };"
        "O main(uint id : SV_VertexID) {"
        "  O o;"
        "  o.uv = float2((id << 1) & 2, id & 2);"
        "  o.p = float4(o.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);"
        "  return o;"
        "}";
    static const char* kPs =
        "Texture2D t : register(t0);"
        "SamplerState s : register(s0);"
        "float4 main(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target {"
        "  return t.Sample(s, uv);"
        "}";
    ID3DBlob* blob = nullptr;
    ID3DBlob* errors = nullptr;
    HRESULT hr = D3DCompile(kVs, std::strlen(kVs), nullptr, nullptr, nullptr,
                            "main", "vs_4_0", 0, 0, &blob, &errors);
    safe_release(errors);
    if (FAILED(hr) || !blob) {
        log("text: composite VS compile failed");
        safe_release(blob);
        return false;
    }
    hr = device_->CreateVertexShader(blob->GetBufferPointer(),
                                     blob->GetBufferSize(), nullptr,
                                     &composite_vs_);
    safe_release(blob);
    if (FAILED(hr) || !composite_vs_) {
        log("text: composite VS create failed");
        return false;
    }
    hr = D3DCompile(kPs, std::strlen(kPs), nullptr, nullptr, nullptr,
                    "main", "ps_4_0", 0, 0, &blob, &errors);
    safe_release(errors);
    if (FAILED(hr) || !blob) {
        log("text: composite PS compile failed");
        safe_release(blob);
        return false;
    }
    hr = device_->CreatePixelShader(blob->GetBufferPointer(),
                                    blob->GetBufferSize(), nullptr,
                                    &composite_ps_);
    safe_release(blob);
    if (FAILED(hr) || !composite_ps_) {
        log("text: composite PS create failed");
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device_->CreateSamplerState(&sd, &composite_sampler_))) {
        log("text: composite sampler create failed");
        return false;
    }

    // Premultiplied alpha (D2D renders premultiplied into the
    // intermediate): result = src + dst * (1 - src.a).
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device_->CreateBlendState(&bd, &composite_blend_))) {
        log("text: composite blend create failed");
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = FALSE;
    dd.StencilEnable = FALSE;
    if (FAILED(device_->CreateDepthStencilState(&dd, &composite_dss_))) {
        log("text: composite DSS create failed");
        return false;
    }

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.ScissorEnable = TRUE; // composite is scissored to text bounds
    if (FAILED(device_->CreateRasterizerState(&rd, &composite_rs_))) {
        log("text: composite RS create failed");
        return false;
    }

    composite_ready_ = true;
    return true;
}

bool TextRenderer::create_intermediate_target(UINT width,
                                              UINT height) noexcept {
    if (!create_composite_objects()) return false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    // The one format family CreateDxgiSurfaceRenderTarget accepts.
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = device_->CreateTexture2D(&td, nullptr, &intermediate_);
    if (FAILED(hr) || !intermediate_) {
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "text: intermediate texture create failed hr=0x%08lx",
                      static_cast<unsigned long>(hr));
        log(buf);
        return false;
    }
    hr = device_->CreateRenderTargetView(intermediate_, nullptr,
                                         &intermediate_rtv_);
    if (SUCCEEDED(hr)) {
        hr = device_->CreateShaderResourceView(intermediate_, nullptr,
                                               &intermediate_srv_);
    }
    if (FAILED(hr) || !intermediate_rtv_ || !intermediate_srv_) {
        log("text: intermediate view create failed");
        return false;
    }

    IDXGISurface* surface = nullptr;
    hr = intermediate_->QueryInterface(__uuidof(IDXGISurface),
                                       reinterpret_cast<void**>(&surface));
    if (FAILED(hr) || !surface) {
        log("text: intermediate has no IDXGISurface");
        return false;
    }
    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                          D2D1_ALPHA_MODE_PREMULTIPLIED));
    hr = d2d_factory_->CreateDxgiSurfaceRenderTarget(surface, props,
                                                     &render_target_);
    safe_release(surface);
    if (FAILED(hr) || !render_target_) {
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "text: intermediate D2D target failed hr=0x%08lx",
                      static_cast<unsigned long>(hr));
        log(buf);
        return false;
    }
    using_intermediate_ = true;
    intermediate_width_ = width;
    intermediate_height_ = height;
    return true;
}

void TextRenderer::composite_intermediate() noexcept {
    if (!using_intermediate_ || !batch_ctx_ || !batch_rtv_ ||
        !intermediate_srv_ || !composite_ready_) {
        return;
    }
    ID3D11DeviceContext* ctx = batch_ctx_;
    ctx->OMSetRenderTargets(1, &batch_rtv_, nullptr);
    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<FLOAT>(batch_width_);
    vp.Height = static_cast<FLOAT>(batch_height_);
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(composite_rs_);
    {
        // Only the text bounds contain pixels; the rest of the
        // intermediate is transparent and compositing it fullscreen
        // every frame was pure fill-rate cost.
        D3D11_RECT sc{};
        if (bounds_valid_) {
            sc.left = std::max<LONG>(0, static_cast<LONG>(bounds_l_) - 2);
            sc.top = std::max<LONG>(0, static_cast<LONG>(bounds_t_) - 2);
            sc.right = std::min<LONG>(static_cast<LONG>(batch_width_),
                                      static_cast<LONG>(bounds_r_) + 3);
            sc.bottom = std::min<LONG>(static_cast<LONG>(batch_height_),
                                       static_cast<LONG>(bounds_b_) + 3);
        } else {
            sc.right = static_cast<LONG>(batch_width_);
            sc.bottom = static_cast<LONG>(batch_height_);
        }
        if (sc.right <= sc.left || sc.bottom <= sc.top) return;
        ctx->RSSetScissorRects(1, &sc);
    }
    ctx->OMSetBlendState(composite_blend_, nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(composite_dss_, 0);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(composite_vs_, nullptr, 0);
    ctx->PSSetShader(composite_ps_, nullptr, 0);
    ctx->PSSetShaderResources(0, 1, &intermediate_srv_);
    ctx->PSSetSamplers(0, 1, &composite_sampler_);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* null_srv = nullptr;
    ctx->PSSetShaderResources(0, 1, &null_srv);
}

bool TextRenderer::create_render_target(ID3D11RenderTargetView* target,
                                        UINT width,
                                        UINT height) noexcept {
    release_render_target();

    ID3D11Resource* res = nullptr;
    IDXGISurface* surface = nullptr;

    target->GetResource(&res);
    if (!res) {
        log("text: failed to get target resource");
        return false;
    }
    HRESULT hr = res->QueryInterface(__uuidof(IDXGISurface), reinterpret_cast<void**>(&surface));
    safe_release(res);
    if (FAILED(hr) || !surface) {
        log("text: target resource has no IDXGISurface");
        return false;
    }

    // CreateDxgiSurfaceRenderTarget only accepts B8G8R8A8/B8G8R8X8
    // UNORM surfaces. The D3D12 game's wrapped back buffer is another
    // format (R8G8B8A8 family), which made this call fail every frame
    // while panels/blur (plain D3D11) drew fine. Draw into a BGRA
    // intermediate and composite in that case.
    DXGI_SURFACE_DESC sd{};
    const bool have_desc = SUCCEEDED(surface->GetDesc(&sd));
    const bool direct_ok = have_desc &&
        (sd.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
         sd.Format == DXGI_FORMAT_B8G8R8X8_UNORM);
    if (direct_ok) {
        const D2D1_RENDER_TARGET_PROPERTIES props =
            D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(sd.Format,
                                  sd.Format == DXGI_FORMAT_B8G8R8X8_UNORM
                                      ? D2D1_ALPHA_MODE_IGNORE
                                      : D2D1_ALPHA_MODE_PREMULTIPLIED));
        hr = d2d_factory_->CreateDxgiSurfaceRenderTarget(surface, props,
                                                         &render_target_);
    } else {
        hr = E_FAIL;
    }
    safe_release(surface);
    if (FAILED(hr) || !render_target_) {
        safe_release(render_target_);
        if (!create_intermediate_target(width, height)) {
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                          "text: failed to create D2D1 render target "
                          "(surface format %d, direct hr=0x%08lx)",
                          have_desc ? static_cast<int>(sd.Format) : -1,
                          static_cast<unsigned long>(hr));
            log(buf);
            release_render_target();
            return false;
        }
    }

    render_target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    hr = render_target_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush_);
    if (FAILED(hr) || !brush_) {
        log("text: failed to create solid color brush");
        release_render_target();
        return false;
    }

    cached_target_ = target;
    cached_target_->AddRef();
    cached_width_ = width;
    cached_height_ = height;
    last_logged_.clear(); // success: a later failure logs again
    return true;
}

bool TextRenderer::get_format(float size_px, bool bold, IDWriteTextFormat** out) noexcept {
    const int key = make_size_key(size_px);
    for (auto& e : formats_) {
        if (e.size_key == key && e.bold == bold) {
            *out = e.format;
            return true;
        }
    }

    const UINT size_rounded = static_cast<UINT>(std::max(1, key));
    const float real_size = static_cast<float>(size_rounded) / 100.0f;

    // Pick the first available family: Poppins, then Segoe UI.
    const wchar_t* family = L"Segoe UI";
    IDWriteFontCollection* collection = nullptr;
    if (SUCCEEDED(dwrite_factory_->GetSystemFontCollection(&collection, FALSE)) && collection) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(collection->FindFamilyName(L"Poppins", &index, &exists)) && exists) {
            family = L"Poppins";
        }
        safe_release(collection);
    }

    IDWriteTextFormat* fmt = nullptr;
    HRESULT hr = dwrite_factory_->CreateTextFormat(
        family,
        nullptr,
        bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_REGULAR,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        real_size,
        L"ja-jp",
        &fmt);
    if (FAILED(hr) || !fmt) {
        log("text: failed to create text format");
        safe_release(fmt);
        return false;
    }

    // No wrap so the draw rect only clips at the target edges.
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);

    if (formats_.size() >= kMaxFormats) {
        safe_release(formats_.front().format);
        formats_.erase(formats_.begin());
    }
    formats_.push_back(FormatEntry{key, bold, fmt});
    *out = fmt;
    return true;
}

void TextRenderer::evict_oldest_layout() noexcept {
    if (layouts_.empty()) {
        return;
    }
    size_t best = 0;
    for (size_t i = 1; i < layouts_.size(); ++i) {
        if (layouts_[i].last_frame < layouts_[best].last_frame) {
            best = i;
        }
    }
    safe_release(layouts_[best].layout);
    layouts_.erase(layouts_.begin() + static_cast<std::ptrdiff_t>(best));
}

void TextRenderer::prune_layouts() noexcept {
    for (size_t i = 0; i < layouts_.size();) {
        if (frame_ > layouts_[i].last_frame &&
            frame_ - layouts_[i].last_frame > kLayoutKeepFrames) {
            safe_release(layouts_[i].layout);
            layouts_.erase(layouts_.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

bool TextRenderer::get_layout(const wchar_t* text, float size_px, bool bold,
                              IDWriteTextLayout** out) noexcept {
    const int key = make_size_key(size_px);
    const wchar_t* safe_text = text ? text : L"";
    const size_t len = std::min<size_t>(std::wcslen(safe_text), kMaxTextLength);
    std::wstring key_text(safe_text, len);

    for (auto& e : layouts_) {
        if (e.size_key == key && e.bold == bold && e.text == key_text) {
            e.last_frame = frame_;
            *out = e.layout;
            return true;
        }
    }

    IDWriteTextFormat* fmt = nullptr;
    if (!get_format(size_px, bold, &fmt)) {
        return false;
    }

    IDWriteTextLayout* layout = nullptr;
    HRESULT hr = dwrite_factory_->CreateTextLayout(
        key_text.c_str(),
        static_cast<UINT32>(key_text.size()),
        fmt,
        1000000.0f,
        1000000.0f,
        &layout);
    if (FAILED(hr) || !layout) {
        log("text: failed to create text layout");
        safe_release(layout);
        return false;
    }

    if (layouts_.size() >= kMaxLayouts) {
        evict_oldest_layout();
    }
    layouts_.push_back(LayoutEntry{std::move(key_text), key, bold, frame_, layout});
    *out = layout;
    return true;
}

bool TextRenderer::measure(const wchar_t* text, const TextStyle& style,
                           TextMetrics* out) noexcept {
    if (!initialized_ || !dwrite_factory_) {
        log("text: measure called before initialize");
        return false;
    }
    if (!out) {
        log("text: measure output is null");
        return false;
    }

    IDWriteTextLayout* layout = nullptr;
    if (!get_layout(text, style.size_px, style.bold, &layout)) {
        return false;
    }

    DWRITE_TEXT_METRICS m = {};
    HRESULT hr = layout->GetMetrics(&m);
    if (FAILED(hr)) {
        log("text: failed to read text metrics");
        return false;
    }

    out->width = m.widthIncludingTrailingWhitespace;
    out->height = m.height;
    return true;
}

bool TextRenderer::begin(ID3D11DeviceContext* ctx,
                         ID3D11RenderTargetView* target,
                         UINT width,
                         UINT height) noexcept {
    // ctx is only needed to composite the intermediate target in end().
    if (!initialized_ || !d2d_factory_ || !dwrite_factory_) {
        log("text: begin called before initialize");
        return false;
    }

    // Guard: if a batch is already open (possibly for another target), close it first.
    if (in_batch_) {
        if (!end()) {
            return false;
        }
    }

    if (!target || width == 0 || height == 0) {
        log("text: invalid begin arguments");
        return false;
    }

    // The intermediate path's D2D target wraps our own texture, so it
    // is reused across frames regardless of which back buffer (RTV
    // pointer) is current; recreating it (full-screen texture +
    // views + D2D target) every frame was the main text cost.
    const bool reuse_intermediate = render_target_ && using_intermediate_ &&
        intermediate_width_ == width && intermediate_height_ == height;
    if (!reuse_intermediate &&
        (!render_target_ || cached_target_ != target ||
         cached_width_ != width || cached_height_ != height)) {
        if (!create_render_target(target, width, height)) {
            return false;
        }
    }

    bounds_valid_ = false;
    render_target_->BeginDraw();
    if (using_intermediate_) {
        // Clear only where last frame drew (clipped), not fullscreen.
        if (prev_bounds_valid_) {
            render_target_->PushAxisAlignedClip(
                D2D1::RectF(prev_bounds_l_ - 2.0f, prev_bounds_t_ - 2.0f,
                            prev_bounds_r_ + 2.0f, prev_bounds_b_ + 2.0f),
                D2D1_ANTIALIAS_MODE_ALIASED);
            render_target_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
            render_target_->PopAxisAlignedClip();
        } else {
            render_target_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        }
    }
    in_batch_ = true;
    batch_ctx_ = ctx;
    if (batch_ctx_) batch_ctx_->AddRef();
    batch_rtv_ = target;
    if (batch_rtv_) batch_rtv_->AddRef();
    batch_target_ = target;
    batch_width_ = width;
    batch_height_ = height;
    return true;
}

bool TextRenderer::draw_text(float x,
                             float y,
                             const wchar_t* text,
                             const TextStyle& style) noexcept {
    if (!in_batch_ || !render_target_ || !brush_) {
        log("text: draw_text called without begin");
        return false;
    }
    if (!text || text[0] == L'\0') {
        return true;
    }

    IDWriteTextFormat* fmt = nullptr;
    if (!get_format(style.size_px, style.bold, &fmt)) {
        return false;
    }

    const size_t len = std::min<size_t>(std::wcslen(text), kMaxTextLength);

    brush_->SetColor(D2D1::ColorF(style.color[0], style.color[1],
                                  style.color[2], style.color[3]));
    const D2D1_RECT_F rect = D2D1::RectF(x, y, x + 1000000.0f, y + 1000000.0f);
    render_target_->DrawText(text, static_cast<UINT32>(len), fmt, rect, brush_);
    if (using_intermediate_) {
        // Track bounds for the scissored composite / clipped clear.
        // Layout is cached, so this is a metrics read, not a re-layout.
        float w = style.size_px * 0.6f * static_cast<float>(len);
        float h = style.size_px * 1.4f;
        IDWriteTextLayout* layout = nullptr;
        if (get_layout(text, style.size_px, style.bold, &layout) && layout) {
            DWRITE_TEXT_METRICS m{};
            if (SUCCEEDED(layout->GetMetrics(&m))) {
                w = m.widthIncludingTrailingWhitespace;
                h = m.height;
            }
        }
        if (!bounds_valid_) {
            bounds_l_ = x; bounds_t_ = y;
            bounds_r_ = x + w; bounds_b_ = y + h;
            bounds_valid_ = true;
        } else {
            bounds_l_ = std::min(bounds_l_, x);
            bounds_t_ = std::min(bounds_t_, y);
            bounds_r_ = std::max(bounds_r_, x + w);
            bounds_b_ = std::max(bounds_b_, y + h);
        }
    }
    return true;
}

bool TextRenderer::end() noexcept {
    if (!in_batch_) {
        return true;
    }
    in_batch_ = false;
    batch_target_ = nullptr;

    if (!render_target_) {
        safe_release(batch_ctx_);
        safe_release(batch_rtv_);
        batch_width_ = 0;
        batch_height_ = 0;
        return true;
    }

    HRESULT hr = render_target_->EndDraw();
    if (FAILED(hr)) {
        log("text: EndDraw failed");
        safe_release(batch_ctx_);
        safe_release(batch_rtv_);
        batch_width_ = 0;
        batch_height_ = 0;
        // Drop the cached target so the next draw recreates it.
        release_render_target();
        return false;
    }
    composite_intermediate();
    safe_release(batch_ctx_);
    safe_release(batch_rtv_);
    batch_width_ = 0;
    batch_height_ = 0;
    if (using_intermediate_) {
        // Keep the intermediate texture + D2D target for the next
        // frame: it references only our own texture, never the back
        // buffer, so ResizeBuffers is not blocked. Remember where we
        // drew so the next begin() clears just that region. A size
        // change is handled in begin() via intermediate_width_.
        prev_bounds_l_ = bounds_l_; prev_bounds_t_ = bounds_t_;
        prev_bounds_r_ = bounds_r_; prev_bounds_b_ = bounds_b_;
        prev_bounds_valid_ = bounds_valid_;
        safe_release(cached_target_);
        cached_width_ = 0;
        cached_height_ = 0;
    } else {
        // Direct path: do not keep the DXGI surface (back buffer)
        // alive between frames; a held reference blocks
        // ResizeBuffers. Recreated on the next begin().
        release_render_target();
    }
    return true;
}

bool TextRenderer::draw(ID3D11DeviceContext* ctx,
                        ID3D11RenderTargetView* target,
                        UINT width,
                        UINT height,
                        float x,
                        float y,
                        const wchar_t* text,
                        const TextStyle& style) noexcept {
    if (!initialized_ || !d2d_factory_ || !dwrite_factory_) {
        log("text: draw called before initialize");
        return false;
    }
    if (!target || width == 0 || height == 0) {
        log("text: invalid draw arguments");
        return false;
    }
    if (!text || text[0] == L'\0') {
        return true;
    }

    if (!begin(ctx, target, width, height)) {
        return false;
    }
    const bool drew = draw_text(x, y, text, style);
    const bool ended = end();
    return drew && ended;
}

void TextRenderer::begin_frame() noexcept {
    ++frame_;
    prune_layouts();
}

/*
Open questions (未確定点):
- Font fallback: IDWriteFontFallback is not set. Japanese glyphs rely on the
  system locale ("ja-jp") fallback of DirectWrite. If the game runs on a system
  without Japanese fonts, glyphs may be missing. A custom fallback list can be
  added later.
- "Poppins" presence is checked with IDWriteFontCollection::FindFamilyName on
  the system collection. If Poppins is installed privately by the game, it may
  not be found. Use a custom font collection in that case.
- measureText compatibility: width uses widthIncludingTrailingWhitespace and
  height uses layout height. If the existing UI expects widthWithoutTrailingWhitespace
  or line count * line height, adjust measure().
- DrawText draws into a huge rect (1e6) with word wrapping off. Clipping is
  handled by the D2D target bounds. If the game uses the 854x480 virtual canvas,
  draw() uses pixel coordinates of the target, so callers must scale coordinates
  and size_px themselves. Confirm the scaling convention.
- D2D state vs D3D11 context state: the ID2D1RenderTarget created from the
  IDXGISurface uses its own D3D device context, so this component does not call
  the ID3D11DeviceContext directly. However, D2D shares the backbuffer surface;
  EndDraw flushes its batch. If the caller draws D3D11 after draw(), the D3D11
  pipeline state saved by Part 1 is not touched by this component. Confirm that
  mixing D2D and D3D11 on the same backbuffer works with the game's Present hook
  in practice.
- The cached render target is keyed by target pointer + width + height. If the
  backbuffer resource changes while the RTV pointer stays the same (unlikely),
  the cache is stale. Add a resource pointer check if that can happen.
- D2D target is created with default properties (alpha mode unknown). If the
  backbuffer has no alpha or an sRGB format, colors follow the surface format.
  Confirm the swapchain format (BGRA8/BGRX8/sRGB).
- Layout cache: 128 entries, pruned after 120 frames without use; eviction uses
  the oldest frame. Text longer than 4096 wchar is truncated.
- Format cache: 16 entries, FIFO eviction. size_px is rounded to 0.01 px via
  make_size_key(), so draw and measure use the same rounded size.
- begin_frame() must be called once per frame (for example from the Present
  callback). If it is not called, old layouts are never pruned and eviction is
  based on insertion order.
- draw() does not change the bound render target. The caller must have the
  backbuffer RTV bound (Part 1 does this).
- Device-lost: factory/format/layout failures return false. Recreate the device
  and factories with initialize(). D2DERR_RECREATE_TARGET drops the cached target.
- Thread safety: single-threaded D2D factory. Call from the Present thread only.
*/
} // namespace liquid
