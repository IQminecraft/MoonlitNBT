#include "liquid_present.hpp"

#include <MinHook.h>

#include <dxgi1_2.h>

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <utility>


namespace {

std::atomic<liquid::PresentHook*> g_instance{nullptr};

constexpr UINT kPresentVtableIndex = 8;       // IDXGISwapChain::Present, fixed COM interface order.
constexpr UINT kResizeBuffersVtableIndex = 13; // IDXGISwapChain::ResizeBuffers, fixed COM interface order.
constexpr UINT kPresent1VtableIndex = 22; // IDXGISwapChain1::Present1.
constexpr UINT kResizeBuffers1VtableIndex = 39; // IDXGISwapChain3::ResizeBuffers1.
constexpr UINT kExecuteCommandListsVtableIndex = 10; // ID3D12CommandQueue::ExecuteCommandLists.

void release_dummy(ID3D11DeviceContext*& context,
                   ID3D11Device*& device,
                   IDXGISwapChain*& swap_chain) noexcept {
    if (context) { context->Release(); context = nullptr; }
    if (device) { device->Release(); device = nullptr; }
    if (swap_chain) { swap_chain->Release(); swap_chain = nullptr; }
}

// Composition swapchain dummy: no HWND. Creating a Win32 window and an
// HWND swapchain inside the UWP/GDK game process is the prime suspect for
// the 2026-12-29 startup crash (log stopped right before install), so the
// dummy is created the same way UWP apps create theirs: a D3D11 device
// plus IDXGIFactory2::CreateSwapChainForComposition. If that fails we
// return false and the host falls back to the old UI instead of trying
// the HWND path.
bool create_dummy_present_target(void*& out_present_target, void*& out_present1_target,
                                 void*& out_resize_target, void*& out_resize1_target,
                                 const std::function<void(const char*)>& log) noexcept {
    out_present_target = nullptr;
    out_present1_target = nullptr;
    out_resize_target = nullptr;
    out_resize1_target = nullptr;

    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    if (log) log("PresentHook: dummy D3D11CreateDevice (hardware)");
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                   nullptr, 0, D3D11_SDK_VERSION, &device,
                                   nullptr, &context);
    if (FAILED(hr) || !device) {
        if (log) log("PresentHook: dummy D3D11CreateDevice (hardware) failed, trying WARP");
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                               nullptr, 0, D3D11_SDK_VERSION, &device,
                               nullptr, &context);
    }
    if (FAILED(hr) || !device) {
        if (log) log("PresentHook: dummy D3D11CreateDevice failed");
        { IDXGISwapChain* none = nullptr; release_dummy(context, device, none); }
        return false;
    }

    if (log) log("PresentHook: dummy device OK, IDXGIFactory2 lookup");
    IDXGIDevice* dxgi_device = nullptr;
    hr = device->QueryInterface(__uuidof(IDXGIDevice),
                                reinterpret_cast<void**>(&dxgi_device));
    IDXGIAdapter* adapter = nullptr;
    if (SUCCEEDED(hr) && dxgi_device)
        hr = dxgi_device->GetAdapter(&adapter);
    IDXGIFactory2* factory = nullptr;
    if (SUCCEEDED(hr) && adapter)
        hr = adapter->GetParent(__uuidof(IDXGIFactory2),
                                reinterpret_cast<void**>(&factory));
    if (FAILED(hr) || !factory) {
        if (log) log("PresentHook: dummy IDXGIFactory2 lookup failed");
        if (factory) factory->Release();
        if (adapter) adapter->Release();
        if (dxgi_device) dxgi_device->Release();
        { IDXGISwapChain* none = nullptr; release_dummy(context, device, none); }
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = 8;
    sd.Height = 8;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

    if (log) log("PresentHook: dummy CreateSwapChainForComposition");
    IDXGISwapChain1* swap_chain = nullptr;
    hr = factory->CreateSwapChainForComposition(device, &sd, nullptr,
                                                &swap_chain);
    factory->Release();
    adapter->Release();
    dxgi_device->Release();
    if (FAILED(hr) || !swap_chain) {
        if (log) log("PresentHook: CreateSwapChainForComposition failed");
        { IDXGISwapChain* none = nullptr; release_dummy(context, device, none); }
        return false;
    }

    bool ok = false;
    void** vtable = *reinterpret_cast<void***>(swap_chain);
    if (vtable && vtable[kPresentVtableIndex]) {
        out_present_target = vtable[kPresentVtableIndex];
        if (vtable[kPresent1VtableIndex])
            out_present1_target = vtable[kPresent1VtableIndex];
        if (vtable[kResizeBuffersVtableIndex])
            out_resize_target = vtable[kResizeBuffersVtableIndex];
        if (vtable[kResizeBuffers1VtableIndex])
            out_resize1_target = vtable[kResizeBuffers1VtableIndex];
        ok = true;
    }
    swap_chain->Release();
    { IDXGISwapChain* none = nullptr; release_dummy(context, device, none); }
    if (log) log(ok ? "PresentHook: dummy composition swapchain OK"
                    : "PresentHook: dummy vtable lookup failed");
    return ok;
}

// Dummy D3D12 device + direct queue, only to learn the shared
// ID3D12CommandQueue vtable slot for ExecuteCommandLists. The game queue
// itself is captured later when it executes (see the detour).
void* create_dummy_exec_target(const std::function<void(const char*)>& log) noexcept {
    ID3D12Device* device = nullptr;
    HRESULT hr = D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0,
                                   __uuidof(ID3D12Device),
                                   reinterpret_cast<void**>(&device));
    if (FAILED(hr) || !device) {
        if (log) log("PresentHook: dummy D3D12CreateDevice failed; D3D12 queue capture unavailable");
        if (device) device->Release();
        return nullptr;
    }
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* queue = nullptr;
    hr = device->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue),
                                    reinterpret_cast<void**>(&queue));
    device->Release();
    if (FAILED(hr) || !queue) {
        if (log) log("PresentHook: dummy CreateCommandQueue failed; D3D12 queue capture unavailable");
        if (queue) queue->Release();
        return nullptr;
    }
    void** vtable = *reinterpret_cast<void***>(queue);
    void* target = vtable ? vtable[kExecuteCommandListsVtableIndex] : nullptr;
    queue->Release();
    if (log) log(target ? "PresentHook: dummy D3D12 queue OK"
                        : "PresentHook: dummy D3D12 vtable lookup failed");
    return target;
}

bool is_mh_ok_or_disabled(MH_STATUS status) noexcept {
    return status == MH_OK || status == MH_ERROR_DISABLED;
}

// Convert typeless swapchain formats to a concrete view format.
// D3D11 view creation fails when a typeless resource has no view desc.
DXGI_FORMAT concrete_view_format(DXGI_FORMAT format) noexcept {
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

bool create_typed_rtv(ID3D11Device* device, ID3D11Resource* resource,
                      DXGI_FORMAT format, ID3D11RenderTargetView** out) noexcept {
    *out = nullptr;
    if (!device || !resource) return false;
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format = concrete_view_format(format);
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    rd.Texture2D.MipSlice = 0;
    HRESULT hr = device->CreateRenderTargetView(resource, &rd, out);
    if (FAILED(hr)) {
        *out = nullptr;
        return false;
    }
    return *out != nullptr;
}

} // namespace

namespace liquid {

PresentHook::PresentHook() noexcept = default;

PresentHook::~PresentHook() {
    shutdown();
}

bool PresentHook::install(LogCallback log_callback, DrawCallback on_draw) noexcept {
    try {
        if (installed_.load(std::memory_order_acquire) || hook_created_) {
            return false;
        }
        if (g_instance.load(std::memory_order_acquire) != nullptr) {
            return false;
        }

        log_ = std::move(log_callback);
        on_draw_ = std::move(on_draw);
        shutting_down_.store(false, std::memory_order_release);
        disabled_.store(false, std::memory_order_release);
        logged_disabled_ = false;
        logged_device_fail_ = false;
        logged_desc_fail_ = false;
        logged_rtv_fail_ = false;

        captured_queue_.store(nullptr, std::memory_order_release);
        expected_device12_.store(nullptr, std::memory_order_release);
        present_seen_.store(false, std::memory_order_release);
        exec_calls_.store(0, std::memory_order_release);
        logged_present_missing_.store(false, std::memory_order_release);
        logged_waiting_queue_ = false;

        void* target = nullptr;
        void* present1_target = nullptr;
        void* resize_target = nullptr;
        void* resize1_target = nullptr;
        log("PresentHook: creating dummy composition swapchain");
        if (!create_dummy_present_target(target, present1_target, resize_target, resize1_target, log_)) {
            log("PresentHook: failed to create dummy D3D11 swapchain");
            return false;
        }

        MH_STATUS status = MH_Initialize();
        if (status == MH_OK) {
            mh_initialized_by_us_ = true;
        } else if (status != MH_ERROR_ALREADY_INITIALIZED) {
            log("PresentHook: MH_Initialize failed");
            return false;
        }

        present_target_ = target;
        status = MH_CreateHook(present_target_,
                               reinterpret_cast<LPVOID>(&PresentHook::present_detour),
                               &present_trampoline_);
        if (status != MH_OK || !present_trampoline_) {
            log("PresentHook: MH_CreateHook failed");
            if (mh_initialized_by_us_) {
                MH_Uninitialize();
                mh_initialized_by_us_ = false;
            }
            present_target_ = nullptr;
            return false;
        }
        hook_created_ = true;

        // Optional hooks (ResizeBuffers / ResizeBuffers1 / ExecuteCommandLists):
        // created before enabling Present so no frame slips through with the
        // back buffers wrapped but no resize protection. Each failure only
        // logs; Present-only still works for D3D11, and D3D12 without the
        // queue hook disables itself at the first Present (old UI fallback).
        auto create_optional = [this](void* opt_target, void* detour,
                                      void** trampoline, bool& created,
                                      const char* label) {
            if (!opt_target) {
                log(label);
                return;
            }
            MH_STATUS st = MH_CreateHook(opt_target,
                                         reinterpret_cast<LPVOID>(detour),
                                         trampoline);
            if (st != MH_OK || !*trampoline) {
                log(label);
                *trampoline = nullptr;
                return;
            }
            created = true;
        };
        present1_target_ = present1_target;
        create_optional(present1_target_,
                        reinterpret_cast<void*>(&PresentHook::present1_detour),
                        &present1_trampoline_, present1_hook_created_,
                        "PresentHook: Present1 hook unavailable; continuing with Present only");
        if (!present1_hook_created_) present1_target_ = nullptr;
        resize_target_ = resize_target;
        create_optional(resize_target_,
                        reinterpret_cast<void*>(&PresentHook::resize_buffers_detour),
                        &resize_trampoline_, resize_hook_created_,
                        "PresentHook: ResizeBuffers hook unavailable; continuing");
        if (!resize_hook_created_) resize_target_ = nullptr;
        resize1_target_ = resize1_target;
        create_optional(resize1_target_,
                        reinterpret_cast<void*>(&PresentHook::resize_buffers1_detour),
                        &resize1_trampoline_, resize1_hook_created_,
                        "PresentHook: ResizeBuffers1 hook unavailable; continuing");
        if (!resize1_hook_created_) resize1_target_ = nullptr;
        exec_target_ = create_dummy_exec_target(log_);
        create_optional(exec_target_,
                        reinterpret_cast<void*>(&PresentHook::execute_command_lists_detour),
                        &exec_trampoline_, exec_hook_created_,
                        "PresentHook: ExecuteCommandLists hook unavailable; D3D12 will fall back");
        if (!exec_hook_created_) exec_target_ = nullptr;

        g_instance.store(this, std::memory_order_release);
        // Enable the queue capture first so the game's queue is known by
        // the time the first Present detour runs.
        if (exec_hook_created_ &&
            MH_EnableHook(exec_target_) != MH_OK) {
            log("PresentHook: ExecuteCommandLists MH_EnableHook failed; D3D12 will fall back");
            MH_RemoveHook(exec_target_);
            exec_hook_created_ = false;
            exec_trampoline_ = nullptr;
            exec_target_ = nullptr;
        }
        log("PresentHook: enabling Present hook");
        status = MH_EnableHook(present_target_);
        if (status != MH_OK) {
            log("PresentHook: MH_EnableHook failed");
            g_instance.store(nullptr, std::memory_order_release);
            MH_RemoveHook(present_target_);
            hook_created_ = false;
            present_trampoline_ = nullptr;
            present_target_ = nullptr;
            for (auto [t, created] : {std::pair{present1_target_, &present1_hook_created_},
                                      std::pair{resize_target_, &resize_hook_created_},
                                      std::pair{resize1_target_, &resize1_hook_created_},
                                      std::pair{exec_target_, &exec_hook_created_}}) {
                if (*created && t) {
                    MH_DisableHook(t);
                    MH_RemoveHook(t);
                    *created = false;
                }
            }
            present1_target_ = resize_target_ = resize1_target_ = exec_target_ = nullptr;
            present1_trampoline_ = resize_trampoline_ = resize1_trampoline_ = exec_trampoline_ = nullptr;
            if (mh_initialized_by_us_) {
                MH_Uninitialize();
                mh_initialized_by_us_ = false;
            }
            return false;
        }
        if (present1_hook_created_ &&
            MH_EnableHook(present1_target_) != MH_OK) {
            log("PresentHook: Present1 MH_EnableHook failed; continuing with Present only");
            MH_RemoveHook(present1_target_);
            present1_hook_created_ = false;
            present1_trampoline_ = nullptr;
            present1_target_ = nullptr;
        }
        if (resize_hook_created_ &&
            MH_EnableHook(resize_target_) != MH_OK) {
            log("PresentHook: ResizeBuffers MH_EnableHook failed; continuing with Present only");
            MH_RemoveHook(resize_target_);
            resize_hook_created_ = false;
            resize_trampoline_ = nullptr;
            resize_target_ = nullptr;
        }
        if (resize1_hook_created_ &&
            MH_EnableHook(resize1_target_) != MH_OK) {
            log("PresentHook: ResizeBuffers1 MH_EnableHook failed; continuing");
            MH_RemoveHook(resize1_target_);
            resize1_hook_created_ = false;
            resize1_trampoline_ = nullptr;
            resize1_target_ = nullptr;
        }

        installed_.store(true, std::memory_order_release);
        log("PresentHook: installed");
        return true;
    } catch (...) {
        log("PresentHook: install failed with exception");
        return false;
    }
}

void PresentHook::shutdown() noexcept {
    try {
        shutting_down_.store(true, std::memory_order_release);
        installed_.store(false, std::memory_order_release);

        struct HookSlot { void* target; bool* created; void** trampoline; const char* label; };
        HookSlot slots[] = {
            {present_target_, &hook_created_, &present_trampoline_, "Present"},
            {present1_target_, &present1_hook_created_, &present1_trampoline_, "Present1"},
            {resize_target_, &resize_hook_created_, &resize_trampoline_, "ResizeBuffers"},
            {resize1_target_, &resize1_hook_created_, &resize1_trampoline_, "ResizeBuffers1"},
            {exec_target_, &exec_hook_created_, &exec_trampoline_, "ExecuteCommandLists"},
        };
        bool any_hook = false;
        for (auto& slot : slots) any_hook = any_hook || (*slot.created && slot.target);

        if (any_hook) {
            for (auto& slot : slots) {
                if (*slot.created && slot.target &&
                    !is_mh_ok_or_disabled(MH_DisableHook(slot.target))) {
                    log("PresentHook: MH_DisableHook failed for a hook");
                }
            }

            // Wait for calls that already entered the detours. The second
            // zero check catches a thread that enters right after the first.
            bool idle = false;
            const ULONGLONG deadline = GetTickCount64() + 5000;
            for (;;) {
                if (present_in_flight_.load(std::memory_order_acquire) == 0 &&
                    resize_in_flight_.load(std::memory_order_acquire) == 0 &&
                    exec_in_flight_.load(std::memory_order_acquire) == 0) {
                    Sleep(1);
                    if (present_in_flight_.load(std::memory_order_acquire) == 0 &&
                        resize_in_flight_.load(std::memory_order_acquire) == 0 &&
                        exec_in_flight_.load(std::memory_order_acquire) == 0) {
                        idle = true;
                        break;
                    }
                }
                if (GetTickCount64() >= deadline) break;
                Sleep(1);
            }

            if (!idle) {
                // Do not free the trampolines or D3D resources while a call may still use them.
                log("PresentHook: shutdown timed out waiting for in-flight calls; resources kept");
                return;
            }

            g_instance.store(nullptr, std::memory_order_release);
            for (auto& slot : slots) {
                if (*slot.created && slot.target &&
                    MH_RemoveHook(slot.target) != MH_OK) {
                    log("PresentHook: MH_RemoveHook failed for a hook");
                }
                *slot.created = false;
                *slot.trampoline = nullptr;
            }
            present_target_ = present1_target_ = resize_target_ = resize1_target_ = exec_target_ = nullptr;

            if (mh_initialized_by_us_) {
                MH_Uninitialize();
                mh_initialized_by_us_ = false;
            }
        } else {
            g_instance.store(nullptr, std::memory_order_release);
            present_trampoline_ = present1_trampoline_ = resize_trampoline_ = nullptr;
            resize1_trampoline_ = exec_trampoline_ = nullptr;
            present_target_ = present1_target_ = resize_target_ = resize1_target_ = exec_target_ = nullptr;
            hook_created_ = present1_hook_created_ = resize_hook_created_ = false;
            resize1_hook_created_ = exec_hook_created_ = false;
        }

        std::lock_guard<std::mutex> lock(resource_mutex_);
        // Release D3D11 views/wrapped resources and devices first, then the
        // captured queue (queue holds its own device reference).
        release_render_target();
        release_device();
        if (ID3D12CommandQueue* queue =
                captured_queue_.exchange(nullptr, std::memory_order_acq_rel)) {
            queue->Release();
        }
        expected_device12_.store(nullptr, std::memory_order_release);
        last_swapchain_key_ = nullptr;
        have_desc_ = false;
        std::memset(&last_desc_, 0, sizeof(last_desc_));
        log("PresentHook: shutdown complete");
    } catch (...) {
        // Never propagate exceptions out of shutdown.
    }
}

HRESULT WINAPI PresentHook::present_detour(IDXGISwapChain* swap_chain, UINT sync_interval, UINT flags) noexcept {
    PresentHook* self = g_instance.load(std::memory_order_acquire);
    if (!self) {
        return DXGI_ERROR_INVALID_CALL;
    }

    self->present_in_flight_.fetch_add(1, std::memory_order_acq_rel);

    HRESULT result = DXGI_ERROR_INVALID_CALL;
    try {
        if (!self->shutting_down_.load(std::memory_order_acquire) &&
            !self->disabled_.load(std::memory_order_acquire)) {
            self->handle_present(swap_chain);
        }

        using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
        PresentFn original = reinterpret_cast<PresentFn>(self->present_trampoline_);
        if (original) {
            result = original(swap_chain, sync_interval, flags);
        }
    } catch (...) {
        // Keep the game running even if user callback code throws.
    }

    self->present_in_flight_.fetch_sub(1, std::memory_order_acq_rel);
    return result;
}

HRESULT WINAPI PresentHook::present1_detour(IDXGISwapChain1* swap_chain,
                                            UINT sync_interval,
                                            UINT flags,
                                            const DXGI_PRESENT_PARAMETERS* params) noexcept {
    PresentHook* self = g_instance.load(std::memory_order_acquire);
    if (!self) {
        return DXGI_ERROR_INVALID_CALL;
    }

    self->present_in_flight_.fetch_add(1, std::memory_order_acq_rel);

    HRESULT result = DXGI_ERROR_INVALID_CALL;
    try {
        if (!self->shutting_down_.load(std::memory_order_acquire) &&
            !self->disabled_.load(std::memory_order_acquire)) {
            self->handle_present(swap_chain);
        }

        using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT,
                                                       const DXGI_PRESENT_PARAMETERS*);
        Present1Fn original = reinterpret_cast<Present1Fn>(self->present1_trampoline_);
        if (original) {
            result = original(swap_chain, sync_interval, flags, params);
        }
    } catch (...) {
        // Keep the game running even if user callback code throws.
    }

    self->present_in_flight_.fetch_sub(1, std::memory_order_acq_rel);
    return result;
}

HRESULT WINAPI PresentHook::resize_buffers_detour(IDXGISwapChain* swap_chain,
                                                   UINT buffer_count,
                                                   UINT width,
                                                   UINT height,
                                                   DXGI_FORMAT format,
                                                   UINT flags) noexcept {
    PresentHook* self = g_instance.load(std::memory_order_acquire);
    if (!self) {
        return DXGI_ERROR_INVALID_CALL;
    }

    self->resize_in_flight_.fetch_add(1, std::memory_order_acq_rel);

    HRESULT result = DXGI_ERROR_INVALID_CALL;
    try {
        bool matched = false;
        if (!self->shutting_down_.load(std::memory_order_acquire) &&
            !self->disabled_.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lock(self->resource_mutex_);
            if (static_cast<const void*>(swap_chain) == self->last_swapchain_key_ ||
                swap_chain == static_cast<IDXGISwapChain*>(self->swapchain3_)) {
                // Release our RTV/wrapped buffers before the original call so ResizeBuffers is not blocked.
                self->release_render_target();
                matched = true;
            }
        }

        using ResizeFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
        ResizeFn original = reinterpret_cast<ResizeFn>(self->resize_trampoline_);
        if (original) {
            result = original(swap_chain, buffer_count, width, height, format, flags);
        }

        if (matched) {
            std::lock_guard<std::mutex> lock(self->resource_mutex_);
            // Force the next Present to reacquire the RTV and its desc.
            self->have_desc_ = false;
        }
    } catch (...) {
        // Keep the game running even if user callback code throws.
    }

    self->resize_in_flight_.fetch_sub(1, std::memory_order_acq_rel);
    return result;
}

HRESULT WINAPI PresentHook::resize_buffers1_detour(IDXGISwapChain3* swap_chain,
                                                   UINT buffer_count,
                                                   UINT width,
                                                   UINT height,
                                                   DXGI_FORMAT format,
                                                   UINT flags,
                                                   const UINT* creation_node_mask,
                                                   IUnknown* const* present_queue) noexcept {
    PresentHook* self = g_instance.load(std::memory_order_acquire);
    if (!self) return DXGI_ERROR_INVALID_CALL;

    self->resize_in_flight_.fetch_add(1, std::memory_order_acq_rel);
    HRESULT result = DXGI_ERROR_INVALID_CALL;
    try {
        bool matched = false;
        if (!self->shutting_down_.load(std::memory_order_acquire) &&
            !self->disabled_.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lock(self->resource_mutex_);
            if (static_cast<const void*>(swap_chain) == self->last_swapchain_key_ ||
                swap_chain == self->swapchain3_) {
                // Wrapped back buffers must be released or the resize fails.
                self->release_render_target();
                matched = true;
            }
        }
        using Resize1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT,
                                                      DXGI_FORMAT, UINT, const UINT*,
                                                      IUnknown* const*);
        Resize1Fn original = reinterpret_cast<Resize1Fn>(self->resize1_trampoline_);
        if (original) {
            result = original(swap_chain, buffer_count, width, height, format,
                              flags, creation_node_mask, present_queue);
        }
        if (matched) {
            std::lock_guard<std::mutex> lock(self->resource_mutex_);
            self->have_desc_ = false;
        }
    } catch (...) {
    }
    self->resize_in_flight_.fetch_sub(1, std::memory_order_acq_rel);
    return result;
}

void WINAPI PresentHook::execute_command_lists_detour(
        ID3D12CommandQueue* queue, UINT command_list_count,
        ID3D12CommandList* const* command_lists) noexcept {
    PresentHook* self = g_instance.load(std::memory_order_acquire);
    if (!self) return;

    self->exec_in_flight_.fetch_add(1, std::memory_order_acq_rel);
    try {
        // Capture the game's direct queue once. Until the first Present
        // tells us which D3D12 device the swapchain uses, accept the first
        // direct queue; acquire_device12 verifies the device and drops a
        // mismatch so capture can retry.
        if (queue &&
            !self->captured_queue_.load(std::memory_order_acquire) &&
            !self->shutting_down_.load(std::memory_order_acquire) &&
            queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            ID3D12Device* expected =
                self->expected_device12_.load(std::memory_order_acquire);
            bool matches = true;
            if (expected) {
                ID3D12Device* queue_device = nullptr;
                if (SUCCEEDED(queue->GetDevice(__uuidof(ID3D12Device),
                                               reinterpret_cast<void**>(&queue_device))) &&
                    queue_device) {
                    matches = (queue_device == expected);
                    queue_device->Release();
                } else {
                    matches = false;
                }
            }
            if (matches) {
                queue->AddRef();
                ID3D12CommandQueue* expected_null = nullptr;
                if (self->captured_queue_.compare_exchange_strong(
                        expected_null, queue, std::memory_order_acq_rel)) {
                    self->log("PresentHook: captured D3D12 direct command queue");
                } else {
                    queue->Release();
                }
            }
        }

        // Detection: D3D12 work is submitted, but no Present detour has run
        // yet. Log once so a non-firing Present hook is visible in logs.
        const unsigned calls =
            self->exec_calls_.fetch_add(1, std::memory_order_acq_rel) + 1;
        if (calls == 600 &&
            !self->present_seen_.load(std::memory_order_acquire) &&
            !self->logged_present_missing_.exchange(true, std::memory_order_acq_rel)) {
            self->log("PresentHook: D3D12 work submitted but Present/Present1 detour not observed; check swapchain hook");
        }
        using ExecFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT,
                                                ID3D12CommandList* const*);
        ExecFn original = reinterpret_cast<ExecFn>(self->exec_trampoline_);
        if (original) original(queue, command_list_count, command_lists);
    } catch (...) {
    }
    self->exec_in_flight_.fetch_sub(1, std::memory_order_acq_rel);
}

void PresentHook::handle_present(IDXGISwapChain* swap_chain) noexcept {
    if (!swap_chain) {
        return;
    }
    present_seen_.store(true, std::memory_order_release);

    std::lock_guard<std::mutex> lock(resource_mutex_);
    if (shutting_down_.load(std::memory_order_acquire) || disabled_.load(std::memory_order_acquire)) {
        return;
    }

    const void* swapchain_key = static_cast<const void*>(swap_chain);
    if (swapchain_key != last_swapchain_key_) {
        release_render_target();
        release_device();
        last_swapchain_key_ = swapchain_key;
        have_desc_ = false;
    }

    if (!device_ || !context_) {
        if (!acquire_device(swap_chain)) {
            return;
        }
    }

    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swap_chain->GetDesc(&desc))) {
        if (!logged_desc_fail_) {
            logged_desc_fail_ = true;
            log("PresentHook: IDXGISwapChain::GetDesc failed");
        }
        return;
    }
    logged_desc_fail_ = false;

    const bool need_rtv = !have_desc_ ||
                          (d3d12_mode_ ? !wrapped_[0] : !rtv_) ||
                          desc.BufferCount != last_desc_.BufferCount ||
                          desc.BufferDesc.Width != last_desc_.BufferDesc.Width ||
                          desc.BufferDesc.Height != last_desc_.BufferDesc.Height ||
                          desc.BufferDesc.Format != last_desc_.BufferDesc.Format ||
                          desc.SampleDesc.Count != last_desc_.SampleDesc.Count ||
                          desc.SampleDesc.Quality != last_desc_.SampleDesc.Quality;

    if (need_rtv) {
        if (!ensure_render_target(swap_chain)) {
            return;
        }
        last_desc_ = desc;
        have_desc_ = true;
    }

    UINT buffer_index = 0;
    if (d3d12_mode_) {
        if (swapchain3_) buffer_index = swapchain3_->GetCurrentBackBufferIndex();
        if (buffer_index >= buffer_count_) buffer_index = 0;
        rtv_ = rtvs_[buffer_index];
    }
    if (!rtv_ || !on_draw_) {
        return;
    }

    if (d3d12_mode_ && on12_) {
        if (!wrapped_[buffer_index]) {
            return;
        }
        // The game leaves the back buffer in PRESENT state at Present;
        // Acquire transitions it for D3D11 use, Release returns it.
        // draw_with_saved_state catches callback exceptions, so the
        // Acquire/Release pair is always closed.
        on12_->AcquireWrappedResources(&wrapped_[buffer_index], 1);
        draw_with_saved_state(desc.BufferDesc.Width, desc.BufferDesc.Height);
        on12_->ReleaseWrappedResources(&wrapped_[buffer_index], 1);
        context_->Flush();
    } else {
        draw_with_saved_state(desc.BufferDesc.Width, desc.BufferDesc.Height);
    }
}

bool PresentHook::acquire_device(IDXGISwapChain* swap_chain) noexcept {
    ID3D11Device* device = nullptr;
    HRESULT hr = swap_chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device));
    if (SUCCEEDED(hr) && device) {
        ID3D11DeviceContext* context = nullptr;
        device->GetImmediateContext(&context);
        if (!context) {
            device->Release();
            if (!logged_device_fail_) {
                logged_device_fail_ = true;
                log("PresentHook: GetImmediateContext failed");
            }
            return false;
        }
        device_ = device;
        context_ = context;
        d3d12_mode_ = false;
        log("PresentHook: D3D11 swapchain; drawing directly");
        return true;
    }
    if (device) device->Release();
    // Not D3D11: try the D3D12 / D3D11On12 path before giving up.
    return acquire_device12(swap_chain);
}

bool PresentHook::acquire_device12(IDXGISwapChain* swap_chain) noexcept {
    ID3D12Device* device12 = nullptr;
    HRESULT hr = swap_chain->GetDevice(__uuidof(ID3D12Device),
                                       reinterpret_cast<void**>(&device12));
    if (FAILED(hr) || !device12) {
        if (device12) device12->Release();
        disabled_.store(true, std::memory_order_release);
        if (!logged_disabled_) {
            logged_disabled_ = true;
            log("PresentHook: swapchain is neither D3D11 nor D3D12; Liquid GUI disabled");
        }
        return false;
    }
    // Tell the ExecuteCommandLists detour which device's queue we need.
    expected_device12_.store(device12, std::memory_order_release);

    ID3D12CommandQueue* queue =
        captured_queue_.load(std::memory_order_acquire);
    if (!queue) {
        device12->Release();
        if (!logged_waiting_queue_) {
            logged_waiting_queue_ = true;
            log("PresentHook: D3D12 swapchain; waiting for command queue capture");
        }
        return false; // transient: retry on the next Present
    }
    // Verify the captured queue belongs to this device.
    ID3D12Device* queue_device = nullptr;
    hr = queue->GetDevice(__uuidof(ID3D12Device),
                          reinterpret_cast<void**>(&queue_device));
    const bool queue_matches = SUCCEEDED(hr) && queue_device == device12;
    if (queue_device) queue_device->Release();
    if (!queue_matches) {
        // Wrong queue (another device): drop it and let capture retry.
        ID3D12CommandQueue* taken =
            captured_queue_.exchange(nullptr, std::memory_order_acq_rel);
        if (taken) taken->Release();
        device12->Release();
        log("PresentHook: captured queue is for another device; recapturing");
        return false;
    }

    ID3D11Device* device11 = nullptr;
    ID3D11DeviceContext* context11 = nullptr;
    IUnknown* queues[] = {queue};
    hr = D3D11On12CreateDevice(device12, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                               nullptr, 0, queues, 1, 0,
                               &device11, &context11, nullptr);
    if (FAILED(hr) || !device11 || !context11) {
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "PresentHook: D3D11On12CreateDevice failed hr=0x%08lx; Liquid GUI disabled",
                      static_cast<unsigned long>(hr));
        log(buf);
        if (context11) context11->Release();
        if (device11) device11->Release();
        device12->Release();
        disabled_.store(true, std::memory_order_release);
        logged_disabled_ = true;
        return false;
    }
    ID3D11On12Device* on12 = nullptr;
    hr = device11->QueryInterface(__uuidof(ID3D11On12Device),
                                  reinterpret_cast<void**>(&on12));
    if (FAILED(hr) || !on12) {
        log("PresentHook: ID3D11On12Device query failed; Liquid GUI disabled");
        if (on12) on12->Release();
        context11->Release();
        device11->Release();
        device12->Release();
        disabled_.store(true, std::memory_order_release);
        logged_disabled_ = true;
        return false;
    }
    IDXGISwapChain3* swapchain3 = nullptr;
    swap_chain->QueryInterface(__uuidof(IDXGISwapChain3),
                               reinterpret_cast<void**>(&swapchain3));

    device12_ = device12;
    device_ = device11;
    context_ = context11;
    on12_ = on12;
    swapchain3_ = swapchain3; // may be null; buffer index then stays 0
    d3d12_mode_ = true;
    log("PresentHook: D3D12 swapchain; drawing via D3D11On12");
    return true;
}

bool PresentHook::ensure_render_target(IDXGISwapChain* swap_chain) noexcept {
    release_render_target();

    if (!d3d12_mode_) {
        ID3D11Texture2D* back_buffer = nullptr;
        HRESULT hr = swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
        if (FAILED(hr) || !back_buffer) {
            if (back_buffer) back_buffer->Release();
            if (!logged_rtv_fail_) {
                logged_rtv_fail_ = true;
                log("PresentHook: IDXGISwapChain::GetBuffer failed");
            }
            return false;
        }
        DXGI_SWAP_CHAIN_DESC bb_desc{};
        DXGI_FORMAT rtv_format = DXGI_FORMAT_UNKNOWN;
        if (SUCCEEDED(swap_chain->GetDesc(&bb_desc))) {
            rtv_format = bb_desc.BufferDesc.Format;
        }
        ID3D11RenderTargetView* rtv = nullptr;
        hr = S_OK;
        if (rtv_format != DXGI_FORMAT_UNKNOWN) {
            if (!create_typed_rtv(device_, back_buffer, rtv_format, &rtv)) hr = E_FAIL;
        } else {
            hr = device_->CreateRenderTargetView(back_buffer, nullptr, &rtv);
        }
        back_buffer->Release();
        if (FAILED(hr) || !rtv) {
            if (rtv) rtv->Release();
            if (!logged_rtv_fail_) {
                logged_rtv_fail_ = true;
                log("PresentHook: CreateRenderTargetView failed");
            }
            return false;
        }
        rtv_ = rtv;
        logged_rtv_fail_ = false;
        return true;
    }

    // D3D12: wrap every back buffer once; Present picks the current one.
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swap_chain->GetDesc(&desc)) || desc.BufferCount == 0 ||
        desc.BufferCount > kMaxBuffers) {
        if (!logged_rtv_fail_) {
            logged_rtv_fail_ = true;
            log("PresentHook: D3D12 buffer count unsupported");
        }
        return false;
    }
    D3D11_RESOURCE_FLAGS flags{};
    // SHADER_RESOURCE lets D2D/text and potential SRV users read the wrapped
    // back buffer. If the resource rejects it, retry with RENDER_TARGET only.
    flags.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    bool prefer_shader_resource = true;
    for (UINT i = 0; i < desc.BufferCount; ++i) {
        flags.BindFlags = prefer_shader_resource
            ? (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE)
            : D3D11_BIND_RENDER_TARGET;
        ID3D12Resource* back_buffer = nullptr;
        HRESULT hr = swap_chain->GetBuffer(i, __uuidof(ID3D12Resource),
                                           reinterpret_cast<void**>(&back_buffer));
        if (FAILED(hr) || !back_buffer) {
            if (back_buffer) back_buffer->Release();
            release_render_target();
            if (!logged_rtv_fail_) {
                logged_rtv_fail_ = true;
                log("PresentHook: D3D12 GetBuffer failed");
            }
            return false;
        }
        ID3D11Resource* wrapped = nullptr;
        hr = on12_->CreateWrappedResource(back_buffer, &flags,
                                          D3D12_RESOURCE_STATE_PRESENT,
                                          D3D12_RESOURCE_STATE_PRESENT,
                                          __uuidof(ID3D11Resource),
                                          reinterpret_cast<void**>(&wrapped));
        if ((FAILED(hr) || !wrapped) && prefer_shader_resource) {
            if (wrapped) { wrapped->Release(); wrapped = nullptr; }
            prefer_shader_resource = false;
            flags.BindFlags = D3D11_BIND_RENDER_TARGET;
            hr = on12_->CreateWrappedResource(back_buffer, &flags,
                                              D3D12_RESOURCE_STATE_PRESENT,
                                              D3D12_RESOURCE_STATE_PRESENT,
                                              __uuidof(ID3D11Resource),
                                              reinterpret_cast<void**>(&wrapped));
            if (SUCCEEDED(hr) && wrapped) {
                log("PresentHook: wrapped back buffer created without SHADER_RESOURCE");
            }
        }
        back_buffer->Release();
        if (FAILED(hr) || !wrapped) {
            if (wrapped) wrapped->Release();
            release_render_target();
            char buf[128];
            std::snprintf(buf, sizeof(buf),
                          "PresentHook: CreateWrappedResource failed hr=0x%08lx",
                          static_cast<unsigned long>(hr));
            log(buf);
            return false;
        }
        // Use the wrapped texture's concrete format for the RTV. A typeless
        // swapchain format needs an explicit view format, and sRGB must keep
        // its sRGB format on the view.
        DXGI_FORMAT rtv_format = desc.BufferDesc.Format;
        ID3D11Texture2D* wrapped_tex = nullptr;
        if (SUCCEEDED(wrapped->QueryInterface(__uuidof(ID3D11Texture2D),
                                              reinterpret_cast<void**>(&wrapped_tex))) &&
            wrapped_tex) {
            D3D11_TEXTURE2D_DESC wd{};
            wrapped_tex->GetDesc(&wd);
            if (wd.Format != DXGI_FORMAT_UNKNOWN) rtv_format = wd.Format;
            wrapped_tex->Release();
        }
        ID3D11RenderTargetView* rtv = nullptr;
        if (!create_typed_rtv(device_, wrapped, rtv_format, &rtv)) {
            if (rtv) rtv->Release();
            wrapped->Release();
            release_render_target();
            if (!logged_rtv_fail_) {
                logged_rtv_fail_ = true;
                log("PresentHook: D3D12 CreateRenderTargetView failed");
            }
            return false;
        }
        wrapped_[i] = wrapped;
        rtvs_[i] = rtv;
    }
    buffer_count_ = desc.BufferCount;
    rtv_ = rtvs_[0];
    logged_rtv_fail_ = false;
    log("PresentHook: D3D12 wrapped back buffers ready");
    return true;
}

void PresentHook::draw_with_saved_state(UINT width, UINT height) noexcept {
    ID3D11RenderTargetView* saved_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D11DepthStencilView* saved_dsv = nullptr;
    context_->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, saved_rtvs, &saved_dsv);

    ID3D11RasterizerState* saved_rs = nullptr;
    context_->RSGetState(&saved_rs);

    ID3D11BlendState* saved_blend = nullptr;
    FLOAT saved_blend_factor[4] = {};
    UINT saved_sample_mask = 0;
    context_->OMGetBlendState(&saved_blend, saved_blend_factor, &saved_sample_mask);

    ID3D11DepthStencilState* saved_dss = nullptr;
    UINT saved_stencil_ref = 0;
    context_->OMGetDepthStencilState(&saved_dss, &saved_stencil_ref);

    UINT saved_viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT saved_viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
    context_->RSGetViewports(&saved_viewport_count, saved_viewports);

    UINT saved_scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_RECT saved_scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
    context_->RSGetScissorRects(&saved_scissor_count, saved_scissors);

    ID3D11RenderTargetView* target = rtv_;
    context_->OMSetRenderTargets(1, &target, nullptr);
    D3D11_VIEWPORT viewport{};
    viewport.TopLeftX = 0.0f;
    viewport.TopLeftY = 0.0f;
    viewport.Width = static_cast<FLOAT>(width);
    viewport.Height = static_cast<FLOAT>(height);
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    context_->RSSetViewports(1, &viewport);

    if (on_draw_) {
        try {
            on_draw_(device_, context_, rtv_, width, height);
        } catch (...) {
            // Never let a callback exception skip state restore or ReleaseWrappedResources.
        }
    }

    context_->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, saved_rtvs, saved_dsv);
    context_->OMSetBlendState(saved_blend, saved_blend_factor, saved_sample_mask);
    context_->OMSetDepthStencilState(saved_dss, saved_stencil_ref);
    context_->RSSetState(saved_rs);
    if (saved_viewport_count > 0) {
        context_->RSSetViewports(saved_viewport_count, saved_viewports);
    }
    if (saved_scissor_count > 0) {
        context_->RSSetScissorRects(saved_scissor_count, saved_scissors);
    }

    for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
        if (saved_rtvs[i]) {
            saved_rtvs[i]->Release();
        }
    }
    if (saved_dsv) {
        saved_dsv->Release();
    }
    if (saved_rs) {
        saved_rs->Release();
    }
    if (saved_blend) {
        saved_blend->Release();
    }
    if (saved_dss) {
        saved_dss->Release();
    }
}

void PresentHook::release_render_target() noexcept {
    if (d3d12_mode_) {
        for (UINT i = 0; i < kMaxBuffers; ++i) {
            if (rtvs_[i]) { rtvs_[i]->Release(); rtvs_[i] = nullptr; }
            if (wrapped_[i]) { wrapped_[i]->Release(); wrapped_[i] = nullptr; }
        }
        buffer_count_ = 0;
        rtv_ = nullptr; // alias only in this mode
        return;
    }
    if (rtv_) {
        rtv_->Release();
        rtv_ = nullptr;
    }
}

void PresentHook::release_device() noexcept {
    if (swapchain3_) {
        swapchain3_->Release();
        swapchain3_ = nullptr;
    }
    if (on12_) {
        on12_->Release();
        on12_ = nullptr;
    }
    if (context_) {
        context_->Release();
        context_ = nullptr;
    }
    if (device_) {
        device_->Release();
        device_ = nullptr;
    }
    if (device12_) {
        // Clear the capture filter before the pointer can be reused.
        ID3D12Device* expected = device12_;
        expected_device12_.compare_exchange_strong(
            expected, nullptr, std::memory_order_acq_rel);
        device12_->Release();
        device12_ = nullptr;
    }
    d3d12_mode_ = false;
}

void PresentHook::log(const char* message) noexcept {
    if (!log_) {
        return;
    }
    try {
        log_(message);
    } catch (...) {
        // Logging must not break the hook or the game.
    }
}

} // namespace liquid

// Open points:
// - The hook relies on the D3D12 swapchain sharing the same dxgi Present slot; if it does not, the detour never sees D3D12 Present.
// - install() should not be called under the loader lock (for example directly inside DllMain); it creates a D3D11 device and window.
// - The draw callback must not call install() or shutdown(); shutdown() waits for the in-flight Present and would deadlock.
// - Only one PresentHook instance is supported at a time; a second install() returns false.
// - State outside the saved list (shaders, input layout, topology, UAVs, constant buffers) is not restored if the callback changes it.
// - ResizeBuffers (vtable[13]) is hooked: the RTV is released before the original call and have_desc_ is cleared after it. Device-lost recovery is not implemented; the next Present retries target creation.
// - If shutdown() times out waiting for Present, it keeps the trampoline and D3D resources alive to avoid crashes.
