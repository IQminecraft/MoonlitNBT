//
// Moonlit Client - FuncHook / MinHook integration
//
#include "funchook.hpp"

#include "log.hpp"

#include <MinHook.h>

#include <format>
#include <mutex>

namespace mc::hook {
    namespace {
        std::mutex g_minhookMutex;
        bool       g_initialized = false;

        [[nodiscard]] const char* mhName(MH_STATUS s) noexcept {
            switch (s) {
                case MH_OK: return "MH_OK";
                case MH_ERROR_ALREADY_INITIALIZED: return "MH_ERROR_ALREADY_INITIALIZED";
                case MH_ERROR_NOT_INITIALIZED: return "MH_ERROR_NOT_INITIALIZED";
                case MH_ERROR_ALREADY_CREATED: return "MH_ERROR_ALREADY_CREATED";
                case MH_ERROR_NOT_CREATED: return "MH_ERROR_NOT_CREATED";
                case MH_ERROR_ENABLED: return "MH_ERROR_ENABLED";
                case MH_ERROR_DISABLED: return "MH_ERROR_DISABLED";
                case MH_ERROR_NOT_EXECUTABLE: return "MH_ERROR_NOT_EXECUTABLE";
                case MH_ERROR_UNSUPPORTED_FUNCTION: return "MH_ERROR_UNSUPPORTED_FUNCTION";
                case MH_ERROR_MEMORY_ALLOC: return "MH_ERROR_MEMORY_ALLOC";
                case MH_ERROR_MEMORY_PROTECT: return "MH_ERROR_MEMORY_PROTECT";
                case MH_ERROR_MODULE_NOT_FOUND: return "MH_ERROR_MODULE_NOT_FOUND";
                case MH_ERROR_FUNCTION_NOT_FOUND: return "MH_ERROR_FUNCTION_NOT_FOUND";
                default: return "MH_ERROR_UNKNOWN";
            }
        }
    } // namespace

    bool initialize() noexcept {
        std::scoped_lock lock(g_minhookMutex);
        if (g_initialized) return true;
        const MH_STATUS s = MH_Initialize();
        if (s != MH_OK) {
            log::error("MinHook: MH_Initialize 失敗 ({})", mhName(s));
            return false;
        }
        g_initialized = true;
        log::info("MinHook: 初期化 OK (静的リンク)");
        return true;
    }

    void shutdown() noexcept {
        std::scoped_lock lock(g_minhookMutex);
        if (!g_initialized) return;
        // Hooks must already be gone; removing them here as a last resort keeps
        // a missed eject path from leaving trampolines behind.
        MH_DisableHook(MH_ALL_HOOKS);
        MH_RemoveHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        g_initialized = false;
    }

    void disableAll() noexcept {
        std::scoped_lock lock(g_minhookMutex);
        if (!g_initialized) return;
        (void)MH_DisableHook(MH_ALL_HOOKS);
    }

    bool available() noexcept {
        std::scoped_lock lock(g_minhookMutex);
        return g_initialized;
    }

    // ------------------------------------------------------------- FuncHook
    FuncHook::~FuncHook() { remove(); }

    bool FuncHook::install(std::string_view name, void* target, void* detour) {
        name_.assign(name);
        error_.clear();
        if (!initialize()) {
            error_ = "MinHook が初期化されていません";
            log::error("hook: {} を作成できません ({})", name_.c_str(), error_);
            return false;
        }
        if (!target || !detour) {
            error_ = "target/detour が null";
            log::error("hook: {} を作成できません ({})", name_.c_str(), error_);
            return false;
        }

        std::scoped_lock lock(g_minhookMutex);
        const MH_STATUS s = MH_CreateHook(target, detour, &original_);
        if (s != MH_OK) {
            error_ = mhName(s);
            target_ = detour_ = original_ = nullptr;
            log::error("hook: {} を作成できません ({} target={:p} detour={:p})",
                       name_.c_str(), error_, target, detour);
            return false;
        }
        target_ = target;
        detour_ = detour;
        installed_ = true;
        enabled_ = false;
        log::info("hook: {} 作成 OK (target={:p} detour={:p} original={:p})",
                  name_.c_str(), target, detour, original_);
        return true;
    }

    bool FuncHook::enable() noexcept {
        if (!installed_ || enabled_) return installed_;
        std::scoped_lock lock(g_minhookMutex);
        const MH_STATUS s = MH_EnableHook(target_);
        if (s != MH_OK) {
            error_ = mhName(s);
            log::error("hook: {} を有効化できません ({})", name_.c_str(), error_);
            return false;
        }
        enabled_ = true;
        log::info("hook: {} 有効", name_.c_str());
        return true;
    }

    bool FuncHook::setEnabledBatch(std::span<FuncHook* const> hooks,
                                   bool enable) noexcept {
        std::scoped_lock lock(g_minhookMutex);
        std::size_t queued = 0;
        for (FuncHook* h : hooks) {
            if (!h || !h->installed_ || h->enabled_ == enable) continue;
            const MH_STATUS s = enable ? MH_QueueEnableHook(h->target_)
                                       : MH_QueueDisableHook(h->target_);
            if (s != MH_OK) {
                h->error_ = mhName(s);
                log::error("hook: {} をキューできません ({})", h->name_.c_str(),
                           h->error_);
                // Cancel the entries already queued, so a later
                // MH_ApplyQueued() from another batch cannot apply a
                // half-finished toggle behind our back. Queueing a hook
                // back to its current state makes ApplyQueued skip it.
                for (FuncHook* q : hooks) {
                    if (!q || !q->installed_ || q->enabled_ == enable) {
                        continue;
                    }
                    if (enable) {
                        (void)MH_QueueDisableHook(q->target_);
                    } else {
                        (void)MH_QueueEnableHook(q->target_);
                    }
                }
                return false;
            }
            ++queued;
        }
        if (queued == 0) return true;
        const MH_STATUS s = MH_ApplyQueued();
        if (s != MH_OK) {
            log::error("hook: 一括{}に失敗しました ({})",
                       enable ? "有効化" : "無効化", mhName(s));
            return false;
        }
        for (FuncHook* h : hooks) {
            if (!h || !h->installed_ || h->enabled_ == enable) continue;
            h->enabled_ = enable;
            log::info("hook: {} {}", h->name_.c_str(),
                      enable ? "有効" : "無効");
        }
        return true;
    }

    bool FuncHook::disable() noexcept {
        if (!installed_ || !enabled_) return true;
        std::scoped_lock lock(g_minhookMutex);
        const MH_STATUS s = MH_DisableHook(target_);
        if (s != MH_OK) {
            error_ = mhName(s);
            log::error("hook: {} を無効化できません ({})", name_.c_str(), error_);
            return false;
        }
        enabled_ = false;
        log::info("hook: {} 無効", name_.c_str());
        return true;
    }

    bool FuncHook::remove() noexcept {
        if (!installed_) return true;
        (void)disable();
        std::scoped_lock lock(g_minhookMutex);
        const MH_STATUS s = MH_RemoveHook(target_);
        if (s != MH_OK && s != MH_ERROR_NOT_CREATED) {
            error_ = mhName(s);
            log::warn("hook: {} を削除できません ({})", name_.c_str(), error_);
            return false;
        }
        installed_ = false;
        enabled_ = false;
        target_ = detour_ = original_ = nullptr;
        log::info("hook: {} 削除", name_.c_str());
        return true;
    }

    // ---------------------------------------------------------- HookRegistry
    HookRegistry& HookRegistry::get() {
        static HookRegistry inst;
        return inst;
    }

    FuncHook* HookRegistry::add(std::string_view name, void* target, void* detour) {
        auto owned = std::make_unique<FuncHook>();
        if (!owned->install(name, target, detour)) {
            log::warn("hook: 登録を中止しました ({})", name);
            return nullptr;
        }
        FuncHook* raw = owned.get();
        hooks_.push_back(std::move(owned));
        return raw;
    }

    FuncHook* HookRegistry::find(std::string_view name) {
        for (auto& h : hooks_) {
            if (h->name() == name) return h.get();
        }
        return nullptr;
    }

    std::size_t HookRegistry::enableAll() noexcept {
        std::size_t n = 0;
        for (auto& h : hooks_) {
            if (h->installed() && h->enable()) ++n;
        }
        return n;
    }

    void HookRegistry::removeAll() noexcept {
        // Remove in reverse order: later hooks may depend on earlier trampolines.
        for (auto it = hooks_.rbegin(); it != hooks_.rend(); ++it) {
            (*it)->remove();
        }
        hooks_.clear();
    }

    std::size_t HookRegistry::enabledCount() const noexcept {
        std::size_t n = 0;
        for (const auto& h : hooks_) {
            if (h->enabled()) ++n;
        }
        return n;
    }

    std::string HookRegistry::report() const {
        std::string out;
        for (const auto& h : hooks_) {
            out += std::format("{}: target={:p} detour={:p} original={:p} {}{}\n",
                               h->name(), h->target(), h->detour(), h->originalAddress(),
                               h->enabled() ? "enabled" : "disabled",
                               h->maySkipOriginal() ? " (may skip original)" : "");
        }
        return out;
    }

} // namespace mc::hook
