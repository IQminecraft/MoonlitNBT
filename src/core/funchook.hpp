#pragma once
//
// Moonlit Client - FuncHook: one hook = target / detour / original
// ---------------------------------------------------------------
// OWNERSHIP: this is the MinHook-backed system (FuncHook/HookRegistry), used by
// render_bridge and suppress. core/hooks.cpp owns the other one (raw
// InlineHook/VtableHook + HookManager, used by chatinput and item_finder).
// HookRegistry::removeAll() is for shutdown only; a subsystem must remove the
// hooks it created so a failed init cannot disarm another subsystem.
//
// Horion-style hook bookkeeping on top of MinHook.
//
// Every hook in the client is owned by exactly one FuncHook, which remembers
//     * the target address (the game function being intercepted),
//     * the detour (our function),
//     * the original (MinHook's trampoline, i.e. the relocated prologue).
//
// The detour is deliberately a plain free function: it decides for itself
// whether to call `callOriginal()` or to skip it entirely. That is the Horion
// convention ("the detour sits where it can choose not to call the original")
// and it is what makes a render hook able to replace a frame.
//
// MinHook is statically linked; `initialize()` is idempotent and is called from
// the client's worker thread before any hook is created.
//
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mc::hook {

    // ------------------------------------------------------------- MinHook
    // Initializes MinHook. Safe to call repeatedly. Returns false only when
    // MH_Initialize itself failed (the module is then unusable).
    bool initialize() noexcept;

    // Removes every remaining hook, then uninitializes MinHook. Called from the
    // eject path only.
    void shutdown() noexcept;

    [[nodiscard]] bool available() noexcept;

    // Disables every MinHook hook WITHOUT removing it (trampolines
    // stay mapped). Eject uses this first so no new detour can
    // fire, waits for in-flight detours to drain, and only then
    // removes hooks / frees the module.
    void disableAll() noexcept;

    // -------------------------------------------------------------- FuncHook
    class FuncHook {
    public:
        FuncHook() = default;
        ~FuncHook();

        FuncHook(const FuncHook&)            = delete;
        FuncHook& operator=(const FuncHook&) = delete;

        // Creates the hook. It is NOT enabled until `enable()` succeeds, so a
        // partially built hook can never fire.
        bool install(std::string_view name, void* target, void* detour);

        bool enable() noexcept;
        bool disable() noexcept;

        // Enables/disables several hooks with ONE MinHook thread freeze
        // (MH_QueueEnableHook/MH_QueueDisableHook + MH_ApplyQueued).
        // A single MH_EnableHook freezes every game thread and costs ~50 ms
        // on this title, so toggling N hooks one by one was N freezes --
        // half a second of inject time for the five suppression hooks
        // alone. Null / uninstalled / already-in-state entries are skipped.
        // Returns false when MinHook refused; per-hook state is then left
        // as it was and the caller may fall back to individual toggles.
        static bool setEnabledBatch(std::span<FuncHook* const> hooks,
                                    bool enable) noexcept;

        // Disables (if needed) and removes the hook. MinHook's trampoline is
        // freed by MH_RemoveHook. Safe to call on an uninstalled hook.
        bool remove() noexcept;

        [[nodiscard]] bool installed() const noexcept { return installed_; }
        [[nodiscard]] bool enabled() const noexcept { return enabled_; }
        [[nodiscard]] void* target() const noexcept { return target_; }
        [[nodiscard]] void* detour() const noexcept { return detour_; }
        [[nodiscard]] void* originalAddress() const noexcept { return original_; }
        [[nodiscard]] const std::string& name() const noexcept { return name_; }
        [[nodiscard]] const std::string& lastError() const noexcept { return error_; }

        // Typed access to the original. The detour chooses when (and whether) to
        // call this. When the hook failed, the result is undefined: check
        // `installed()` first.
        template <typename Fn> [[nodiscard]] Fn original() const noexcept {
            return reinterpret_cast<Fn>(original_);
        }

        template <typename Ret, typename... Args>
        Ret callOriginal(Args... args) const {
            using Fn = Ret (*)(Args...);
            return reinterpret_cast<Fn>(original_)(args...);
        }

        // Declarative metadata for the report: true when the detour may choose
        // not to forward to the original (the Horion convention).
        void setMaySkipOriginal(bool v) noexcept { maySkipOriginal_ = v; }
        [[nodiscard]] bool maySkipOriginal() const noexcept { return maySkipOriginal_; }

    private:
        std::string   name_;
        std::string   error_;
        void*         target_{};
        void*         detour_{};
        void*         original_{};
        bool          installed_{};
        bool          enabled_{};
        bool          maySkipOriginal_{true};
    };

    // Every FuncHook created through the registry. Used for the on-screen
    // report and for the eject path (removeAll).
    class HookRegistry {
    public:
        static HookRegistry& get();

        FuncHook* add(std::string_view name, void* target, void* detour);
        FuncHook* find(std::string_view name);

        // Enables every installed hook. Returns how many were enabled.
        std::size_t enableAll() noexcept;

        // Removes every hook. Must run before this DLL is unloaded: a detour
        // that outlives the module is an immediate crash.
        void removeAll() noexcept;

        [[nodiscard]] std::size_t count() const noexcept { return hooks_.size(); }
        [[nodiscard]] std::size_t enabledCount() const noexcept;
        [[nodiscard]] std::string report() const;

    private:
        HookRegistry() = default;
        std::vector<std::unique_ptr<FuncHook>> hooks_;
    };

} // namespace mc::hook
