#pragma once
//
// Moonlit NBT Client - function hooking
//
// OWNERSHIP (two hook systems coexist on purpose)
// -----------------------------------------------
//   hooks.cpp    this file: raw InlineHook/VtableHook + HookManager. Used by
//                chatinput's send detour and item_finder's ItemStack capture.
//   funchook.cpp FuncHook/HookRegistry (MinHook): used by render_bridge and
//                suppress.
// A subsystem removes ONLY the hooks it created. removeAll() exists for the
// eject/shutdown path and for nothing else: calling it from one subsystem
// silently disarms another (that bug existed in item_finder and render_bridge).
//
// Two strategies:
//
//   VtableHook  - swaps one slot of an object's vtable. Needs no code
//                 relocation, so it is the safest and is preferred wherever a
//                 stable virtual exists.
//
//   InlineHook  - two flavours, chosen automatically:
//                   * a 5-byte `jmp rel32` to a nearby relay, which then does
//                     the absolute jump. Needs only 5 relocatable prologue
//                     bytes, so SMALL functions can be hooked.
//                   * a 14-byte `jmp [rip+0]` / imm64 written in place, used
//                     when the 5-byte form is not available.
//                 Both copy and relocate the overwritten prologue so the
//                 original stays callable.
//
//                 The 5-byte form is tried first: requiring 14 bytes silently
//                 rejected every function shorter than 14 bytes, which is
//                 common for thunks and small accessors.
//
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace mc::hook {

    // ------------------------------------------------------------- memory
    // Allocates `size` bytes of RWX memory. When `anchor` is non-null the
    // allocation is made within +/-2GB of it, so rel32 branches stay in range.
    [[nodiscard]] void* allocateCode(std::size_t size, const void* anchor = nullptr);
    void freeCode(void* p, std::size_t size) noexcept;

    [[nodiscard]] unsigned long makeWritable(void* p, std::size_t size) noexcept;
    bool restoreProtection(void* p, std::size_t size, unsigned long oldProtect) noexcept;
    bool patchBytes(void* dst, const void* src, std::size_t len) noexcept;

    // Flushes the instruction cache for a patched range.
    void flushInstructionCache(void* p, std::size_t size) noexcept;

    // --------------------------------------------------------- inline hook
    class InlineHook {
    public:
        InlineHook() = default;
        ~InlineHook();

        InlineHook(const InlineHook&)            = delete;
        InlineHook& operator=(const InlineHook&) = delete;

        bool install(void* target, void* detour, std::string_view name = {});
        bool remove();

        [[nodiscard]] bool  installed() const noexcept { return installed_; }
        [[nodiscard]] void* target() const noexcept { return target_; }
        [[nodiscard]] void* detour() const noexcept { return detour_; }
        [[nodiscard]] void* original() const noexcept { return trampoline_; }
        [[nodiscard]] const std::string& name() const noexcept { return name_; }
        [[nodiscard]] const std::string& lastError() const noexcept { return error_; }

        template <typename Ret, typename... Args>
        Ret callOriginal(Args... args) {
            using Fn = Ret (*)(Args...);
            return reinterpret_cast<Fn>(trampoline_)(args...);
        }

    private:
        // Frees the trampoline and relay and clears the pointers. Used on the
        // error paths so a partially built hook never leaks or stays half-armed.
        void cleanup() noexcept;

        void*        target_{};
        void*        detour_{};
        void*        trampoline_{};
        std::size_t  trampolineSize_{};
        // When set, the target holds a 5-byte `jmp rel32` to `relay_`, and the
        // relay holds the absolute jump to the detour. This lets SMALL functions
        // be hooked (only 5 relocatable bytes are needed instead of 14).
        void*        relay_{};
        bool         usesRelay_{};
        std::uint8_t saved_[64]{};
        std::size_t  savedLen_{};
        bool         installed_{};
        std::string  name_;
        std::string  error_;
    };

    // --------------------------------------------------------- vtable hook
    class VtableHook {
    public:
        VtableHook() = default;
        ~VtableHook();

        VtableHook(const VtableHook&)            = delete;
        VtableHook& operator=(const VtableHook&) = delete;

        bool install(void* object, int index, void* detour, std::string_view name = {});
        bool installOnTable(void** vtable, int index, void* detour, std::string_view name = {});
        bool remove();

        [[nodiscard]] bool  installed() const noexcept { return installed_; }
        [[nodiscard]] void* original() const noexcept { return original_; }
        [[nodiscard]] void* detour() const noexcept { return detour_; }
        [[nodiscard]] int   index() const noexcept { return index_; }
        [[nodiscard]] void** table() const noexcept { return vtable_; }
        [[nodiscard]] const std::string& name() const noexcept { return name_; }

        template <typename Ret, typename... Args>
        Ret callOriginal(Args... args) const {
            using Fn = Ret (*)(Args...);
            return reinterpret_cast<Fn>(original_)(args...);
        }

    private:
        void**      vtable_{};
        int         index_{-1};
        void*       original_{};
        void*       detour_{};
        bool        installed_{};
        std::string name_;
    };

    // ------------------------------------------------------------ manager
    // Owns every hook and tears them all down at shutdown. The game crashes if
    // a detour outlives this DLL, so removal is mandatory.
    class HookManager {
    public:
        static HookManager& get();

        VtableHook& addVtable(std::string_view name, void* object, int index, void* detour);
        VtableHook& addVtableOnTable(std::string_view name, void** vtable, int index, void* detour);
        InlineHook& addInline(std::string_view name, void* target, void* detour);

        InlineHook* findInline(std::string_view name);
        VtableHook* findVtable(std::string_view name);

        void removeAll();
        [[nodiscard]] std::size_t count() const noexcept { return inline_.size() + vtable_.size(); }
        [[nodiscard]] std::size_t installedCount() const noexcept;

    private:
        HookManager() = default;

        // Hooks are non-copyable, so they are held behind unique_ptr to keep the
        // owning vectors movable.
        struct InlineEntry {
            std::string name;
            std::unique_ptr<InlineHook> hook;
        };
        struct VtableEntry {
            std::string name;
            std::unique_ptr<VtableHook> hook;
        };

        std::vector<InlineEntry> inline_;
        std::vector<VtableEntry> vtable_;
    };

    // True when the prologue at `p` can be relocated by our decoder.
    [[nodiscard]] bool looksHookable(const void* p, std::size_t minLen = 5) noexcept;

    // Minimum prologue we can work with: a 5-byte `jmp rel32`.
    constexpr std::size_t kMinPrologue = 5;
    // Size of the in-place jump written into the target.
    constexpr std::size_t kJmpRel32Size = 5;

} // namespace mc::hook
