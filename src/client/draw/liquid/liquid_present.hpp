#pragma once

// Design memo:
// - Hook the shared IDXGISwapChain vtable[8] (Present) and vtable[13] (ResizeBuffers)
//   found from a temporary D3D11 swapchain with MinHook.
// - On ResizeBuffers for the current swapchain: release our RTV before the original call so
//   the resize succeeds, then clear have_desc_ so the next Present reacquires the RTV.
//   If the ResizeBuffers hook cannot be created, log and continue with Present only.
// - On each Present: reacquire state if the swapchain changes, recreate the RTV when GetDesc dimensions/format change.
// - If the swapchain is D3D12, capture the game's direct command queue via an
//   ExecuteCommandLists hook and draw through D3D11On12 wrapped back buffers,
//   reusing the D3D11 components unchanged. Setup failure disables drawing
//   (disabled()) so the host falls back to the old UI.
// - Save/restore OM render targets + DSV, blend, depth-stencil, rasterizer, viewports, and scissor rects around the callback.
// - shutdown(): set the stopping flag, disable the hook, wait for in-flight Present calls, remove the hook, then release resources.
// - Errors use bool/log only, no exceptions; one active instance; callbacks must not call install() or shutdown().

#include <d3d11.h>
#include <d3d11on12.h>
#include <d3d12.h>
#include <dxgi.h>
#include <dxgi1_4.h>

#include <atomic>
#include <functional>
#include <mutex>

namespace liquid {

class PresentHook {
public:
    using LogCallback = std::function<void(const char* message)>;
    using DrawCallback = std::function<void(ID3D11Device* device,
                                             ID3D11DeviceContext* context,
                                             ID3D11RenderTargetView* target,
                                             UINT width,
                                             UINT height)>;

    PresentHook() noexcept;
    ~PresentHook();

    PresentHook(const PresentHook&) = delete;
    PresentHook& operator=(const PresentHook&) = delete;

    // Creates the dummy swapchain, hooks Present, and enables the hook.
    // Returns false on failure. Never throws. Does not require on_draw to be set.
    bool install(LogCallback log_callback, DrawCallback on_draw) noexcept;

    // Safe to call more than once. Unhooks first, then releases D3D11 resources.
    // Never throws.
    void shutdown() noexcept;

    bool installed() const noexcept { return installed_.load(std::memory_order_acquire); }
    bool disabled() const noexcept { return disabled_.load(std::memory_order_acquire); }

private:
    static HRESULT WINAPI present_detour(IDXGISwapChain* swap_chain, UINT sync_interval, UINT flags) noexcept;
    static HRESULT WINAPI present1_detour(IDXGISwapChain1* swap_chain,
                                          UINT sync_interval,
                                          UINT flags,
                                          const DXGI_PRESENT_PARAMETERS* params) noexcept;
    static HRESULT WINAPI resize_buffers_detour(IDXGISwapChain* swap_chain,
                                                UINT buffer_count,
                                                UINT width,
                                                UINT height,
                                                DXGI_FORMAT format,
                                                UINT flags) noexcept;
    static HRESULT WINAPI resize_buffers1_detour(IDXGISwapChain3* swap_chain,
                                                 UINT buffer_count,
                                                 UINT width,
                                                 UINT height,
                                                 DXGI_FORMAT format,
                                                 UINT flags,
                                                 const UINT* creation_node_mask,
                                                 IUnknown* const* present_queue) noexcept;
    static void WINAPI execute_command_lists_detour(ID3D12CommandQueue* queue,
                                                    UINT command_list_count,
                                                    ID3D12CommandList* const* command_lists) noexcept;

    void handle_present(IDXGISwapChain* swap_chain) noexcept;
    bool acquire_device(IDXGISwapChain* swap_chain) noexcept;
    bool acquire_device12(IDXGISwapChain* swap_chain) noexcept;
    bool ensure_render_target(IDXGISwapChain* swap_chain) noexcept;
    void draw_with_saved_state(UINT width, UINT height) noexcept;

    void release_render_target() noexcept;
    void release_device() noexcept;
    void log(const char* message) noexcept;

    LogCallback log_;
    DrawCallback on_draw_;

    void* present_target_ = nullptr;
    void* present_trampoline_ = nullptr;
    bool hook_created_ = false;
    void* present1_target_ = nullptr;
    void* present1_trampoline_ = nullptr;
    bool present1_hook_created_ = false;
    void* resize_target_ = nullptr;
    void* resize_trampoline_ = nullptr;
    bool resize_hook_created_ = false;
    void* resize1_target_ = nullptr;
    void* resize1_trampoline_ = nullptr;
    bool resize1_hook_created_ = false;
    void* exec_target_ = nullptr;
    void* exec_trampoline_ = nullptr;
    bool exec_hook_created_ = false;
    bool mh_initialized_by_us_ = false;

    std::atomic<bool> installed_{false};
    std::atomic<bool> shutting_down_{false};
    std::atomic<bool> disabled_{false};
    std::atomic<int> present_in_flight_{0};
    std::atomic<int> resize_in_flight_{0};
    std::atomic<int> exec_in_flight_{0};
    // D3D12 queue capture (ExecuteCommandLists detour -> Present thread).
    std::atomic<ID3D12CommandQueue*> captured_queue_{nullptr};
    std::atomic<ID3D12Device*> expected_device12_{nullptr};
    // Diagnostics: detect a D3D12 queue without any observed Present detour.
    std::atomic<bool> present_seen_{false};
    std::atomic<unsigned> exec_calls_{0};
    std::atomic<bool> logged_present_missing_{false};

    std::mutex resource_mutex_;

    const void* last_swapchain_key_ = nullptr;
    DXGI_SWAP_CHAIN_DESC last_desc_{};
    bool have_desc_ = false;

    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    ID3D11RenderTargetView* rtv_ = nullptr; // owned in D3D11 mode; alias of rtvs_[i] in D3D12 mode

    // D3D12 mode (D3D11On12).
    bool d3d12_mode_ = false;
    ID3D12Device* device12_ = nullptr;
    ID3D11On12Device* on12_ = nullptr;
    IDXGISwapChain3* swapchain3_ = nullptr;
    static constexpr UINT kMaxBuffers = 8;
    ID3D11Resource* wrapped_[kMaxBuffers] = {};
    ID3D11RenderTargetView* rtvs_[kMaxBuffers] = {};
    UINT buffer_count_ = 0;
    bool logged_waiting_queue_ = false;

    bool logged_disabled_ = false;
    bool logged_device_fail_ = false;
    bool logged_desc_fail_ = false;
    bool logged_rtv_fail_ = false;
};

} // namespace liquid
