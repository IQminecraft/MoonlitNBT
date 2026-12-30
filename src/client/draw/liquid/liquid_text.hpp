#pragma once

// Part 4: DirectWrite text renderer on top of Direct2D.
// - Uses D2D1 SDF/aliased? No: uses ID2D1RenderTarget created from the target
//   IDXGISurface (via ID3D11Resource from the RTV).
// - Measures text with IDWriteTextLayout for measureText-compatible widths.
// - Caches text formats (size/bold) and layouts (text/size/bold, max 128).
// - Errors use bool + log callback. No exceptions.
// - Open questions are listed at the end of liquid_text.cpp.

#include <d2d1.h>
#include <dwrite.h>
#include <d3d11.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace liquid {

struct TextStyle {
    float size_px;    // font size in pixels
    float color[4];   // RGBA 0..1 (straight alpha)
    bool bold;
};

struct TextMetrics {
    float width;
    float height;
};

class TextRenderer {
public:
    using LogCallback = std::function<void(const char* message)>;

    TextRenderer() noexcept;
    ~TextRenderer();

    TextRenderer(const TextRenderer&) = delete;
    TextRenderer& operator=(const TextRenderer&) = delete;

    // Creates the D2D1 and DWrite factories. Safe to call again.
    // Never throws.
    bool initialize(ID3D11Device* device, LogCallback log_callback) noexcept;

    // Releases all COM objects. Safe to call more than once. Never throws.
    void shutdown() noexcept;

    // Measures text in pixels. Uses the layout cache. Never throws.
    bool measure(const wchar_t* text, const TextStyle& style, TextMetrics* out) noexcept;

    // Draws text at pixel position (x, y) on the target RTV (backbuffer).
    // Does not change the target RTV binding. Never throws.
    // Wrapper around begin() + draw_text() + end().
    bool draw(ID3D11DeviceContext* ctx,
              ID3D11RenderTargetView* target,
              UINT width,
              UINT height,
              float x,
              float y,
              const wchar_t* text,
              const TextStyle& style) noexcept;

    // Batched drawing: begin() calls BeginDraw() once, draw_text() can be called
    // many times, and end() calls EndDraw() once. If begin() is called while a
    // batch is open, the open batch is ended first (target change guard).
    // Never throws.
    bool begin(ID3D11DeviceContext* ctx,
               ID3D11RenderTargetView* target,
               UINT width,
               UINT height) noexcept;
    bool draw_text(float x,
                   float y,
                   const wchar_t* text,
                   const TextStyle& style) noexcept;
    bool end() noexcept;

    // Advances the frame counter and prunes old layout cache entries.
    void begin_frame() noexcept;

private:
    static constexpr size_t kMaxFormats = 16;
    static constexpr size_t kMaxLayouts = 128;
    static constexpr uint64_t kLayoutKeepFrames = 120;
    static constexpr size_t kMaxTextLength = 4096;

    struct FormatEntry {
        int size_key; // hundredths of a pixel
        bool bold;
        IDWriteTextFormat* format;
    };

    struct LayoutEntry {
        std::wstring text;
        int size_key;
        bool bold;
        uint64_t last_frame;
        IDWriteTextLayout* layout;
    };

    bool create_render_target(ID3D11RenderTargetView* target, UINT width, UINT height) noexcept;
    bool create_intermediate_target(UINT width, UINT height) noexcept;
    bool create_composite_objects() noexcept;
    void composite_intermediate() noexcept;
    void release_render_target() noexcept;
    void release_all() noexcept;
    void log(const char* message) noexcept;

    bool get_format(float size_px, bool bold, IDWriteTextFormat** out) noexcept;
    bool get_layout(const wchar_t* text, float size_px, bool bold, IDWriteTextLayout** out) noexcept;
    void prune_layouts() noexcept;
    void evict_oldest_layout() noexcept;
    static int make_size_key(float size_px) noexcept;

    LogCallback log_;
    std::string last_error_;

    ID3D11Device* device_ = nullptr;
    bool initialized_ = false;

    ID2D1Factory* d2d_factory_ = nullptr;
    IDWriteFactory* dwrite_factory_ = nullptr;

    // Cached render target for the current backbuffer RTV.
    ID3D11RenderTargetView* cached_target_ = nullptr;
    UINT cached_width_ = 0;
    UINT cached_height_ = 0;
    ID2D1RenderTarget* render_target_ = nullptr;
    ID2D1SolidColorBrush* brush_ = nullptr;

    // Intermediate BGRA target used when the back buffer format is not
    // D2D-compatible (CreateDxgiSurfaceRenderTarget only accepts
    // B8G8R8A8/B8G8R8X8 UNORM; the D3D12 game's wrapped back buffer is
    // not). Text is drawn into this texture with D2D and composited
    // over the back buffer with a fullscreen triangle in end().
    ID3D11Texture2D* intermediate_ = nullptr;
    ID3D11RenderTargetView* intermediate_rtv_ = nullptr;
    ID3D11ShaderResourceView* intermediate_srv_ = nullptr;
    bool using_intermediate_ = false;
    UINT intermediate_width_ = 0;
    UINT intermediate_height_ = 0;

    // Composite pipeline (created lazily; failure only disables the
    // intermediate path, the direct BGRA path keeps working).
    ID3D11VertexShader* composite_vs_ = nullptr;
    ID3D11PixelShader* composite_ps_ = nullptr;
    ID3D11SamplerState* composite_sampler_ = nullptr;
    ID3D11BlendState* composite_blend_ = nullptr;
    ID3D11DepthStencilState* composite_dss_ = nullptr;
    ID3D11RasterizerState* composite_rs_ = nullptr;
    bool composite_tried_ = false;
    bool composite_ready_ = false;

    // Log throttling: identical consecutive messages are logged once.
    std::string last_logged_;

    std::vector<FormatEntry> formats_;
    std::vector<LayoutEntry> layouts_;
    uint64_t frame_ = 0;

    // Open batch state (borrowed pointers; used only for comparison).
    bool in_batch_ = false;
    ID3D11DeviceContext* batch_ctx_ = nullptr;
    ID3D11RenderTargetView* batch_rtv_ = nullptr;
    const ID3D11RenderTargetView* batch_target_ = nullptr;
    UINT batch_width_ = 0;
    UINT batch_height_ = 0;

    // Union of this batch's text bounds (pixels), for scissoring the
    // intermediate composite and clipping the next clear. The
    // intermediate texture itself is kept across frames (it is our
    // own texture, holding it does not block ResizeBuffers); only
    // the direct back-buffer path releases its D2D target per frame.
    float bounds_l_ = 0.0f, bounds_t_ = 0.0f;
    float bounds_r_ = 0.0f, bounds_b_ = 0.0f;
    bool bounds_valid_ = false;
    float prev_bounds_l_ = 0.0f, prev_bounds_t_ = 0.0f;
    float prev_bounds_r_ = 0.0f, prev_bounds_b_ = 0.0f;
    bool prev_bounds_valid_ = false;
};

} // namespace liquid
