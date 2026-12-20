//
// Moonlit NBT Client - function hooking
//
#include "hooks.hpp"
#include "log.hpp"
#include "x64len.hpp"

#include <windows.h>
#include <tlhelp32.h>

#include <cstring>
#include <vector>

namespace mc::hook {
    namespace {

        constexpr std::size_t kJmpStubSize = 14;   // FF 25 00000000 + imm64
        constexpr std::size_t kMaxPrologue  = 48;

        // FREEZES every other thread of this process while a function prologue is
        // rewritten.
        //
        // WHY THIS EXISTS -- it is the cause of every "the client crashes the game"
        // report in this project.
        //
        // Installing an inline hook means writing a 5-byte `jmp` over the first
        // bytes of a function that OTHER THREADS ARE RUNNING RIGHT NOW. The game
        // calls its chat/packet/item functions on its own threads continuously. A
        // thread that enters the function while the patch is half-written executes a
        // stream that is neither the old code nor the new code: the prologue never
        // runs, so the function reads its arguments and stack slots as garbage, and
        // the first thing it does with them -- usually an allocation or a container
        // operation -- fails an internal invariant and raises the game's own
        // assertion. That is why the crash always looked like a random game bug deep
        // inside unrelated code, and why it stopped happening when a debugger was
        // attached (a debugger changes thread timing enough to hide the window).
        //
        // Suspending the other threads closes that window. Suspension alone is not
        // quite enough: a thread can already be parked with its instruction pointer
        // inside the bytes being replaced, and resuming it later would continue in
        // the middle of the new instruction. `anyRipInside` detects that case so the
        // caller can thaw, let the thread finish the function, and try again.
        class FrozenThreads {
        public:
            FrozenThreads() = default;
            FrozenThreads(const FrozenThreads&) = delete;
            FrozenThreads& operator=(const FrozenThreads&) = delete;
            ~FrozenThreads() { thaw(); }

            void freeze() {
                thaw();
                const DWORD self = GetCurrentThreadId();
                const DWORD pid  = GetCurrentProcessId();
                HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
                if (snap == INVALID_HANDLE_VALUE) return;
                THREADENTRY32 te{};
                te.dwSize = sizeof(te);
                if (Thread32First(snap, &te)) {
                    do {
                        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
                        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                                                  THREAD_QUERY_INFORMATION,
                                              FALSE, te.th32ThreadID);
                        if (!h) continue;   // gone, or protected: nothing to freeze
                        if (SuspendThread(h) == static_cast<DWORD>(-1)) {
                            CloseHandle(h);
                            continue;
                        }
                        handles_.push_back(h);
                    } while (Thread32Next(snap, &te));
                }
                CloseHandle(snap);
            }

            // True when a frozen thread is sitting inside [lo, lo+len).
            bool anyRipInside(const void* lo, std::size_t len) const {
                const auto from = reinterpret_cast<std::uintptr_t>(lo);
                const auto to   = from + len;
                for (HANDLE h : handles_) {
                    CONTEXT ctx{};
                    ctx.ContextFlags = CONTEXT_CONTROL;
                    if (!GetThreadContext(h, &ctx)) continue;
                    const auto rip = static_cast<std::uintptr_t>(ctx.Rip);
                    if (rip >= from && rip < to) return true;
                }
                return false;
            }

            // MUST be called before anything that can allocate or log: a frozen
            // thread may be holding the heap or loader lock, and logging from here
            // would then deadlock.
            void thaw() {
                for (HANDLE h : handles_) {
                    ResumeThread(h);
                    CloseHandle(h);
                }
                handles_.clear();
            }

        private:
            std::vector<HANDLE> handles_;
        };

        // Rewrites `len` bytes at `at` to `bytes`, with every other thread frozen and
        // with the retry-on-in-flight-RIP behaviour described above.
        //
        // Returns false only when the memory could not be made writable.
        bool patchCode(void* at, const void* bytes, std::size_t len, bool* protected_ok = nullptr) {
            FrozenThreads frozen;
            for (int attempt = 0; attempt < 100; ++attempt) {
                frozen.freeze();
                if (!frozen.anyRipInside(at, len)) break;
                // Somebody is executing exactly these bytes. Let them out of the
                // function rather than rewriting code under their feet.
                frozen.thaw();
                Sleep(1);
            }

            DWORD old = 0;
            const bool writable = VirtualProtect(at, len, PAGE_EXECUTE_READWRITE, &old) != 0;
            if (writable) {
                std::memcpy(at, bytes, len);
                flushInstructionCache(at, len);
                VirtualProtect(at, len, old, &old);
            }
            frozen.thaw();
            if (protected_ok) *protected_ok = writable;
            return writable;
        }

        // Fills `len` bytes at `at` with NOPs, same guarantees as `patchCode`.

        // Builds `jmp [rip+0]; dq dest` (14 bytes). Works for any destination.
        void writeAbsJmp(std::uint8_t* at, const void* dest) noexcept {
            at[0] = 0xFF;
            at[1] = 0x25;
            std::uint32_t zero = 0;
            std::memcpy(at + 2, &zero, 4);
            std::uint64_t d = reinterpret_cast<std::uint64_t>(dest);
            std::memcpy(at + 6, &d, 8);
        }

    } // namespace

    // ------------------------------------------------------------- memory
    void* allocateCode(std::size_t size, const void* anchor) {
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        const std::size_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;

        if (anchor) {
            // Search outward from `anchor` in 64 KB steps for a free region
            // within +/-2 GB, so rel32 branches from the trampoline stay in range.
            const auto base = reinterpret_cast<std::uintptr_t>(anchor);
            constexpr std::uintptr_t kMaxDelta = 0x7FFF0000ull;

            for (std::uintptr_t delta = gran; delta < kMaxDelta; delta += gran) {
                for (int dir = 0; dir < 2; ++dir) {
                    const std::uintptr_t cand = dir == 0 ? base + delta : base - delta;
                    if (dir == 1 && cand < gran) continue;

                    void* p = VirtualAlloc(reinterpret_cast<void*>(cand), size,
                                           MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
                    if (p) return p;
                }
            }
        }

        void* p = VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT,
                               PAGE_EXECUTE_READWRITE);
        if (!p) {
            log::error("VirtualAlloc({} bytes) に失敗しました (GetLastError={})",
                       size, GetLastError());
        }
        return p;
    }

    void freeCode(void* p, std::size_t size) noexcept {
        (void)size;
        if (p) VirtualFree(p, 0, MEM_RELEASE);
    }

    unsigned long makeWritable(void* p, std::size_t size) noexcept {
        DWORD old = 0;
        if (!VirtualProtect(p, size, PAGE_EXECUTE_READWRITE, &old)) {
            log::error("VirtualProtect に失敗しました p={:p} size={} err={}",
                       p, size, GetLastError());
            return 0;
        }
        return old;
    }

    bool restoreProtection(void* p, std::size_t size, unsigned long oldProtect) noexcept {
        DWORD tmp = 0;
        return VirtualProtect(p, size, static_cast<DWORD>(oldProtect), &tmp) != 0;
    }

    bool patchBytes(void* dst, const void* src, std::size_t len) noexcept {
        if (!dst || !src || len == 0) return false;
        const DWORD old = makeWritable(dst, len);
        if (!old) return false;
        std::memcpy(dst, src, len);
        flushInstructionCache(dst, len);
        restoreProtection(dst, len, old);
        return true;
    }

    void flushInstructionCache(void* p, std::size_t size) noexcept {
        FlushInstructionCache(GetCurrentProcess(), p, size);
    }

    bool looksHookable(const void* p, std::size_t minLen) noexcept {
        if (!p) return false;
        std::uint8_t lens[16]{};
        return x64::measurePrologue(static_cast<const std::uint8_t*>(p),
                                    kMaxPrologue, minLen, lens, 16) != 0;
    }

    // --------------------------------------------------------- InlineHook
    InlineHook::~InlineHook() {
        if (installed_) remove();
    }

    void InlineHook::cleanup() noexcept {
        if (trampoline_) {
            freeCode(trampoline_, trampolineSize_);
            trampoline_ = nullptr;
        }
        if (relay_) {
            freeCode(relay_, kJmpStubSize + 16);
            relay_ = nullptr;
        }
        target_ = detour_ = nullptr;
        installed_ = false;
    }

    bool InlineHook::install(void* target, void* detour, std::string_view name) {
        if (installed_) {
            error_ = "already installed";
            return false;
        }
        if (!target || !detour) {
            error_ = "null target/detour";
            return false;
        }
        name_.assign(name);
        target_ = target;
        detour_ = detour;

        auto* tgt = static_cast<std::uint8_t*>(target);

        // Detect a function that is ALREADY hooked. This happens when the DLL
        // is injected twice (e.g. two builds in the same process): the first
        // instance left a `jmp` at the prologue, and we cannot relocate a jump,
        // so installation would fail with a confusing "cannot move prologue".
        // Naming the real cause saves a lot of head-scratching.
        {
            const std::uint8_t b0 = tgt[0];
            const bool looksJump = (b0 == 0xE9) ||
                                   (b0 == 0xEB) ||
                                   (b0 == 0xFF && tgt[1] == 0x25);
            if (looksJump) {
                error_ = "この関数は既にフックされています "
                         "(DLL が二重に注入されていませんか?)";
                log::error("InlineHook[{}]: {} 対象={:p} 先頭バイト={:02X}",
                           name_.empty() ? "?" : name_, error_, target, b0);
                target_ = detour_ = nullptr;
                return false;
            }
        }

        // 1. Measure the prologue we must steal.
        //
        // We prefer the 5-byte `jmp rel32` form because it works on SMALL
        // functions (thunks, accessors) which the 14-byte form rejects. The
        // relay it jumps to does the absolute jump.
        std::uint8_t lens[16]{};
        std::size_t stolen = x64::measurePrologue(tgt, kMaxPrologue, kJmpRel32Size,
                                                  lens, 16);
        bool useRelay = (stolen != 0);

        if (!useRelay) {
            // Fall back to the in-place 14-byte absolute jump.
            stolen = x64::measurePrologue(tgt, kMaxPrologue, kJmpStubSize, lens, 16);
        }

        if (stolen == 0 || stolen > sizeof(saved_)) {
            error_ = std::format(
                "プロローグを安全に移動できません (5バイト/14バイト両方で失敗)");
            log::error("InlineHook[{}]: {}", name_.empty() ? "?" : name_, error_);
            target_ = detour_ = nullptr;
            return false;
        }
        savedLen_ = stolen;
        usesRelay_ = useRelay;

        // 2. Allocate the trampoline: stolen prologue + absolute jump back.
        // When using a relay we need a second small block for the relay itself.
        trampolineSize_ = stolen + kJmpStubSize + 16;
        trampoline_ = allocateCode(trampolineSize_, tgt);
        if (!trampoline_) {
            error_ = "trampoline allocation failed";
            log::error("InlineHook[{}]: {}", name_.empty() ? "?" : name_, error_);
            target_ = detour_ = nullptr;
            return false;
        }

        if (useRelay) {
            // The relay must be within +-2GB of the target for `jmp rel32`.
            relay_ = allocateCode(kJmpStubSize + 16, tgt);
            if (!relay_) {
                error_ = "relay allocation failed";
                log::error("InlineHook[{}]: {}", name_.empty() ? "?" : name_, error_);
                freeCode(trampoline_, trampolineSize_);
                trampoline_ = nullptr;
                target_ = detour_ = nullptr;
                return false;
            }
            auto* relay = static_cast<std::uint8_t*>(relay_);
            DWORD rp = 0;
            if (!VirtualProtect(relay, kJmpStubSize + 16, PAGE_EXECUTE_READWRITE, &rp)) {
                error_ = "relay protect failed";
                log::error("InlineHook[{}]: {}", name_.empty() ? "?" : name_, error_);
                freeCode(relay_, kJmpStubSize + 16);
                relay_ = nullptr;
                freeCode(trampoline_, trampolineSize_);
                trampoline_ = nullptr;
                target_ = detour_ = nullptr;
                return false;
            }
            writeAbsJmp(relay, detour);
            flushInstructionCache(relay, kJmpStubSize + 16);
        }

        auto* tramp = static_cast<std::uint8_t*>(trampoline_);
        DWORD old = 0;
        if (!VirtualProtect(tramp, trampolineSize_, PAGE_EXECUTE_READWRITE, &old)) {
            error_ = "trampoline protect failed";
            cleanup();
            return false;
        }

        // 3. Copy the stolen bytes, fixing up RIP-relative operands.
        std::memcpy(saved_, tgt, stolen);
        std::memcpy(tramp, tgt, stolen);

        std::size_t off = 0;
        while (off < stolen) {
            const auto d = x64::decode(tgt + off, kMaxPrologue - off);
            if (!d.valid || d.length == 0) {
                error_ = std::format("命令デコード失敗 offset={}", off);
                log::error("InlineHook[{}]: {}", name_.empty() ? "?" : name_, error_);
                cleanup();
                return false;
            }

            if (d.ripRelative) {
                // The copied instruction lives at tramp+off, so the disp must be
                // recomputed against the new location.
                const auto origDispAddr = reinterpret_cast<std::uintptr_t>(tgt + off + d.dispOffset);
                const auto newDispAddr  = reinterpret_cast<std::uintptr_t>(tramp + off + d.dispOffset);

                std::int32_t disp = 0;
                std::memcpy(&disp, reinterpret_cast<const void*>(origDispAddr), 4);
                const auto absTarget = origDispAddr + 4 + static_cast<std::int64_t>(disp);
                const auto newDisp = static_cast<std::int64_t>(absTarget) -
                                     static_cast<std::int64_t>(newDispAddr + 4);

                if (newDisp < INT32_MIN || newDisp > INT32_MAX) {
                    error_ = "trampoline が範囲外です (rel32 overflow)";
                    log::error("InlineHook[{}]: {}", name_.empty() ? "?" : name_, error_);
                    cleanup();
                    return false;
                }
                const auto nd = static_cast<std::int32_t>(newDisp);
                std::memcpy(tramp + off + d.dispOffset, &nd, 4);
            }

            off += d.length;
        }

        // 4. Absolute jump back to the target's tail.
        writeAbsJmp(tramp + stolen, tgt + stolen);
        flushInstructionCache(tramp, trampolineSize_);

        // 5. Overwrite the target prologue with a jump to the detour.
        std::uint8_t stub[kJmpStubSize];
        std::size_t stubLen = 0;

        if (usesRelay_) {
            // 5-byte `jmp rel32` to the relay, which holds the absolute jump.
            const auto from = reinterpret_cast<std::int64_t>(tgt + kJmpRel32Size);
            const auto to = reinterpret_cast<std::int64_t>(relay_);
            const auto delta = to - from;
            if (delta < INT32_MIN || delta > INT32_MAX) {
                error_ = "relay が範囲外です (rel32 overflow)";
                log::error("InlineHook[{}]: {}", name_.empty() ? "?" : name_, error_);
                cleanup();
                return false;
            }
            stub[0] = 0xE9;
            const auto d32 = static_cast<std::int32_t>(delta);
            std::memcpy(stub + 1, &d32, 4);
            stubLen = kJmpRel32Size;
        } else {
            writeAbsJmp(stub, detour);
            stubLen = kJmpStubSize;
        }

        // Pad the stolen region with NOPs so a partially executed stub is
        // impossible, then install the whole thing as one patch taken while every
        // other thread is frozen (see `FrozenThreads`).
        std::uint8_t patched[kMaxPrologue];
        std::memcpy(patched, stub, stubLen);
        std::memset(patched + stubLen, 0x90, stolen - stubLen);

        bool writable = false;
        patchCode(tgt, patched, stolen, &writable);
        if (!writable) {
            error_ = "target protect failed";
            log::error("InlineHook[{}]: {}", name_.empty() ? "?" : name_, error_);
            cleanup();
            return false;
        }

        installed_ = true;
        log::info("InlineHook[{}] 設置 {:p} -> {:p} ({}-byte {}, trampoline {:p})",
                  name_.empty() ? "?" : name_,
                  target, detour, stolen,
                  usesRelay_ ? "jmp rel32+relay" : "jmp [rip]",
                  trampoline_);
        return true;
    }

    bool InlineHook::remove() {
        if (!installed_) return true;
        if (!target_) return false;

        auto* tgt = static_cast<std::uint8_t*>(target_);
        // Restore under the same freeze that installing uses: reverting the prologue
        // while a game thread is executing it corrupts that thread's frame exactly
        // like a careless install would.
        bool writable = false;
        patchCode(tgt, saved_, savedLen_, &writable);
        if (!writable) {
            log::error("InlineHook[{}] の復元に失敗しました", name_);
        }

        // Deliberately LEAK the trampoline and relay pages: a game
        // thread may already be inside the detour and about to call
        // the original through the trampoline, or parked in the
        // relay. Freeing them here (eject path) unmaps code under
        // that thread and crashes the game; a few leaked pages per
        // eject are harmless.
        trampoline_ = nullptr;
        relay_ = nullptr;
        installed_ = false;
        log::info("InlineHook[{}] 解除", name_.empty() ? "?" : name_);
        return true;
    }

    // --------------------------------------------------------- VtableHook
    VtableHook::~VtableHook() {
        if (installed_) remove();
    }

    bool VtableHook::install(void* object, int index, void* detour, std::string_view name) {
        if (!object) {
            log::error("VtableHook[{}]: object が null です", name);
            return false;
        }
        auto** table = *reinterpret_cast<void***>(object);
        return installOnTable(table, index, detour, name);
    }

    bool VtableHook::installOnTable(void** vtable, int index, void* detour, std::string_view name) {
        if (installed_) {
            log::error("VtableHook[{}]: 既に設置済みです", name);
            return false;
        }
        if (!vtable || index < 0 || !detour) {
            log::error("VtableHook[{}]: 引数が不正です (vt={:p} idx={})", name,
                       static_cast<void*>(vtable), index);
            return false;
        }

        name_.assign(name);
        vtable_ = vtable;
        index_ = index;
        detour_ = detour;

        DWORD old = 0;
        if (!VirtualProtect(&vtable[index], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
            log::error("VtableHook[{}]: VirtualProtect 失敗", name_);
            return false;
        }
        original_ = vtable[index];
        vtable[index] = detour;
        flushInstructionCache(&vtable[index], sizeof(void*));
        VirtualProtect(&vtable[index], sizeof(void*), old, &old);

        installed_ = true;
        log::info("VtableHook[{}] 設置 vt={:p} slot={} : {:p} -> {:p}",
                  name_, static_cast<void*>(vtable_), index_, original_, detour_);
        return true;
    }

    bool VtableHook::remove() {
        if (!installed_) return true;
        DWORD old = 0;
        if (VirtualProtect(&vtable_[index_], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
            vtable_[index_] = original_;
            flushInstructionCache(&vtable_[index_], sizeof(void*));
            VirtualProtect(&vtable_[index_], sizeof(void*), old, &old);
        }
        installed_ = false;
        log::info("VtableHook[{}] 解除", name_);
        return true;
    }

    // ------------------------------------------------------ HookManager
    HookManager& HookManager::get() {
        static HookManager mgr;
        return mgr;
    }

    VtableHook& HookManager::addVtable(std::string_view name, void* object, int index, void* detour) {
        auto hook = std::make_unique<VtableHook>();
        hook->install(object, index, detour, name);
        vtable_.push_back({std::string(name), std::move(hook)});
        return *vtable_.back().hook;
    }

    VtableHook& HookManager::addVtableOnTable(std::string_view name, void** vtable,
                                              int index, void* detour) {
        auto hook = std::make_unique<VtableHook>();
        hook->installOnTable(vtable, index, detour, name);
        vtable_.push_back({std::string(name), std::move(hook)});
        return *vtable_.back().hook;
    }

    InlineHook& HookManager::addInline(std::string_view name, void* target, void* detour) {
        auto hook = std::make_unique<InlineHook>();
        hook->install(target, detour, name);
        inline_.push_back({std::string(name), std::move(hook)});
        return *inline_.back().hook;
    }

    InlineHook* HookManager::findInline(std::string_view name) {
        for (auto& e : inline_) {
            if (e.name == name) return e.hook.get();
        }
        return nullptr;
    }

    VtableHook* HookManager::findVtable(std::string_view name) {
        for (auto& e : vtable_) {
            if (e.name == name) return e.hook.get();
        }
        return nullptr;
    }

    void HookManager::removeAll() {
        // Reverse order so nested hooks unwind cleanly.
        for (auto it = inline_.rbegin(); it != inline_.rend(); ++it) {
            if (it->hook) it->hook->remove();
        }
        for (auto it = vtable_.rbegin(); it != vtable_.rend(); ++it) {
            if (it->hook) it->hook->remove();
        }
        inline_.clear();
        vtable_.clear();
    }

    std::size_t HookManager::installedCount() const noexcept {
        std::size_t n = 0;
        for (const auto& e : inline_) if (e.hook && e.hook->installed()) ++n;
        for (const auto& e : vtable_) if (e.hook && e.hook->installed()) ++n;
        return n;
    }

} // namespace mc::hook
