//
// Moonlit Client - CodeBuilder module (World)
//
#include "codebuilder_module.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>

#include <windows.h>

#include "../../core/funchook.hpp"
#include "../../core/heap.hpp"
#include "../../core/hooks.hpp"
#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../codebuilder_companion.hpp"
#include "../codebuilder_pack_install.hpp"
#include "../codebuilder_webview.hpp"
#include "../commands.hpp"
#include "../game.hpp"
#include "../instance.hpp"
#include "../overlay.hpp"
#include "clickgui.hpp"
#include "settings_window.hpp"

namespace mc::modules {
    namespace {

        // The captured LevelData-like object of the current world.
        // Detours return true only for this exact `this`; everything
        // else calls the original slot function.
        std::atomic<void*> g_obj{nullptr};
        hook::FuncHook*    g_hooks[3]{};
        void*              g_targets[3]{};

        using GateFn = bool(__fastcall*)(void*);

        template <int N>
        bool __fastcall detourGate(void* self) {
            if (self && self == g_obj.load(std::memory_order_relaxed))
                return true;
            auto* hook = g_hooks[N];
            if (hook && hook->originalAddress())
                return hook->callOriginal<bool>(self);
            return false;
        }

        template <typename T>
        bool readAt(const void* base, std::size_t off, T& out) {
            if (!base) return false;
            const auto* p = static_cast<const std::uint8_t*>(base) + off;
            if (!mem::isReadable(p, sizeof(T))) return false;
            std::memcpy(&out, p, sizeof(T));
            return true;
        }

        // Null-root guard for the direct screen opener. Retail
        // packs have no "code.code_screen" UI definition (this
        // module supplies one as a global resource pack, but it
        // only applies from the next game start), so root
        // creation returns null and the layout function
        // (Profile::codebuilderScreenLayout) dereferences
        // [arg2+8] unchecked (crash 2026-12-19 23:40 JST,
        // 0xc0000005 at 71 RVA 0x5e9e7a5). Installed only around
        // the opener call; a null root skips the layout and sets
        // the flag so openScreenNow can warn instead of crashing.
        std::atomic<bool> g_layoutNullRoot{false};
        hook::FuncHook*   g_layoutHook{nullptr};

        void __fastcall detourScreenLayout(void* a, void* b) {
            void* root = nullptr;
            if (!b || !readAt(b, 8, root) || !root) {
                g_layoutNullRoot.store(true,
                                       std::memory_order_relaxed);
                return;
            }
            if (g_layoutHook && g_layoutHook->originalAddress())
                g_layoutHook->callOriginal<void>(a, b);
        }

        // Supply the code.code_screen UI definition pack (retail has
        // none; see codebuilder_pack_install.hpp). Called on module ON
        // -- menu toggle or config restore at inject, i.e. before
        // world entry -- and again from openScreenNow, because the
        // Open button works while the module is OFF. Idempotent; a
        // first install/repair only applies on the next game start,
        // which is announced by log + toast exactly once.
        bool g_packRestartToasted{false};
        bool g_packFailToasted{false};

        void ensureUiPack() {
            const auto r = cbpack::ensureInstalled();
            if (r.state == cbpack::InstallState::Failed) {
                if (!g_packFailToasted) {
                    g_packFailToasted = true;
                    ui::toast("Code Builder UIパックを配置できませんでした: " +
                                  r.detail,
                              9000);
                }
                return;
            }
            g_packFailToasted = false;
            if (r.wrote && !g_packRestartToasted) {
                g_packRestartToasted = true;
                ui::toast("Code Builder UIパックを配置しました。"
                          "画面を開くにはゲームを再起動してください",
                          9000);
            }
        }

        // LocalPlayer+0x200 = Level*, Level+0x90 = gate object
        // (shared_ptr at +0x80/+0x88). Validates the whole chain and
        // the three slot functions before anything is hooked.
        void* resolveGateObject(void* (&slots)[3]) {
            void* player = instance::localPlayer();
            void* level = nullptr;
            void* obj = nullptr;
            void* control = nullptr;
            std::uint8_t sharedAlive = 0;
            if (!player || !readAt(player, 0x200, level) || !level ||
                !readAt(level, 0x80, sharedAlive) || sharedAlive == 0 ||
                !readAt(level, 0x88, control) || !control ||
                !readAt(level, 0x90, obj) || !obj)
                return nullptr;
            void* vtable = nullptr;
            if (!readAt(obj, 0, vtable) || !vtable ||
                !mem::inMainModule(vtable))
                return nullptr;
            constexpr std::size_t kSlotOff[3] = {0x20, 0x30, 0x48};
            for (int i = 0; i < 3; ++i) {
                void* fn = nullptr;
                if (!readAt(vtable, kSlotOff[i], fn) || !fn ||
                    !mem::inMainModule(fn) || !mem::isExecutable(fn))
                    return nullptr;
                slots[i] = fn;
            }
            return obj;
        }

        void removeHooks() {
            g_obj.store(nullptr, std::memory_order_relaxed);
            for (int i = 0; i < 3; ++i) {
                if (g_hooks[i]) {
                    g_hooks[i]->remove();
                    g_hooks[i] = nullptr;
                }
                g_targets[i] = nullptr;
            }
        }

        std::uintptr_t rvaOf(const void* p) {
            const auto& mod = mem::mainModule();
            return reinterpret_cast<std::uintptr_t>(p) -
                   reinterpret_cast<std::uintptr_t>(mod.base);
        }

        // Registration-gate je (Profile::codebuilderRegGate):
        //   84 c0                test al, al   ; isEducationEditionLevel()
        //   74 59                je +0x59      ; skip education commands
        //   48 8b b5 98 01 00 00 mov rsi, [rbp+0x198]
        // Unique in .text on both retail builds. NOPing the je makes
        // the registry build on world entry register the education
        // command block (codebuilder included); restoring 74 59
        // returns to vanilla. The full 11-byte context is verified
        // before every write, so a wrong address is never patched.
        constexpr std::uint8_t kRegPrefix[2] = {0x84, 0xC0};
        constexpr std::uint8_t kRegJe[2]     = {0x74, 0x59};
        constexpr std::uint8_t kRegNop[2]    = {0x90, 0x90};
        constexpr std::uint8_t kRegSuffix[7] = {0x48, 0x8B, 0xB5, 0x98,
                                                0x01, 0x00, 0x00};

        // Writes the je (nop=false) or NOPs (nop=true). Returns true
        // when the site ends up in the requested state (including
        // already being there, e.g. a leftover patch from a previous
        // inject). False = unpinned build, byte mismatch, or write
        // failure; the caller logs and carries on with the runtime
        // gate hooks only.
        bool patchRegGate(bool nop) {
            const std::uintptr_t gate = game::P().codebuilderRegGate;
            if (!gate) return false;
            auto* site = static_cast<std::uint8_t*>(game::va(gate));
            if (!site || !mem::inMainModule(site) ||
                !mem::isReadable(site - 2, 11))
                return false;
            if (std::memcmp(site - 2, kRegPrefix, sizeof(kRegPrefix)) != 0 ||
                std::memcmp(site + 2, kRegSuffix, sizeof(kRegSuffix)) != 0)
                return false;
            const std::uint8_t* want = nop ? kRegNop : kRegJe;
            if (std::memcmp(site, want, 2) == 0) return true;
            const std::uint8_t* other = nop ? kRegJe : kRegNop;
            if (std::memcmp(site, other, 2) != 0) return false;
            // hook::patchBytes: VirtualProtect + memcpy + instruction
            // cache flush + protection restore (the PhotoHD path).
            if (!hook::patchBytes(site, want, 2)) return false;
            return std::memcmp(site, want, 2) == 0;
        }

        // AvailableCommands visibility filter mask byte
        // (Profile::codebuilderAvailMask):
        //   f6 80 bc 00 00 00 14   testb $0x14, 0xbc(%rax) ; flags
        //   74 47                  je include-in-payload
        // /codebuilder (flags=4) and /agent (flags=6) are filtered
        // out of the payload even when registered, so they never
        // reach client completion. Rewriting the mask 0x14 -> 0x10
        // includes bit2 commands while bit4 commands (help etc.)
        // stay hidden. The full 9-byte context is verified before
        // every write; pattern is unique in .text on 70/71.
        constexpr std::uint8_t kAvailPrefix[6] = {0xF6, 0x80, 0xBC,
                                                  0x00, 0x00, 0x00};
        constexpr std::uint8_t kAvailSuffix[2] = {0x74, 0x47};

        // Writes the mask byte (0x10 when widened, 0x14 vanilla).
        // Same contract as patchRegGate.
        bool patchAvailMask(bool widen) {
            const std::uintptr_t mask = game::P().codebuilderAvailMask;
            if (!mask) return false;
            auto* site = static_cast<std::uint8_t*>(game::va(mask));
            if (!site || !mem::inMainModule(site) ||
                !mem::isReadable(site - 6, 9))
                return false;
            if (std::memcmp(site - 6, kAvailPrefix,
                            sizeof(kAvailPrefix)) != 0 ||
                std::memcmp(site + 1, kAvailSuffix,
                            sizeof(kAvailSuffix)) != 0)
                return false;
            const std::uint8_t want = widen ? 0x10 : 0x14;
            if (*site == want) return true;
            const std::uint8_t other = widen ? 0x14 : 0x10;
            if (*site != other) return false;
            if (!hook::patchBytes(site, &want, 1)) return false;
            return *site == want;
        }

        bool inWorld() {
            void* slots[3]{};
            return resolveGateObject(slots) != nullptr;
        }

        // ------------------------------------------------ branch patches
        // One context-verified branch rewrite (flags-clear je,
        // MultiAgent reuse branches). Same contract as patchRegGate:
        // prefix/suffix must match exactly and the site must hold
        // either the original or the patched bytes, so a wrong
        // address is never written and a leftover patch from a
        // previous inject is recognised. All contexts below were
        // measured byte-identical on retail 70 and 71
        // (2026-12-19).
        struct BranchPatch {
            std::uintptr_t       va;
            const std::uint8_t*  prefix;
            std::size_t          prefixLen;
            const std::uint8_t*  orig;
            const std::uint8_t*  patched;
            std::size_t          len;
            const std::uint8_t*  suffix;
            std::size_t          suffixLen;
        };

        bool applyBranchPatch(const BranchPatch& p, bool apply) {
            if (!p.va) return false;
            auto* site = static_cast<std::uint8_t*>(game::va(p.va));
            if (!site || !mem::inMainModule(site) ||
                !mem::isReadable(site - p.prefixLen,
                                 p.prefixLen + p.len + p.suffixLen))
                return false;
            if (std::memcmp(site - p.prefixLen, p.prefix, p.prefixLen) != 0 ||
                std::memcmp(site + p.len, p.suffix, p.suffixLen) != 0)
                return false;
            const std::uint8_t* want = apply ? p.patched : p.orig;
            if (std::memcmp(site, want, p.len) == 0) return true;
            const std::uint8_t* other = apply ? p.orig : p.patched;
            if (std::memcmp(site, other, p.len) != 0) return false;
            if (!hook::patchBytes(site, want, p.len)) return false;
            return std::memcmp(site, want, p.len) == 0;
        }

        // Flags-clear je (Profile::codebuilderFlagsClearGate):
        //   40 84 f6             test sil, sil  ; education service?
        //   74 0f                je +0x0f       ; skip the clear
        //   41 81 e5 f1 ff 00 00 and r13d, 0xfff1 ; flags &= ~bits1-3
        //   66 44 89 ad 7c 01 00 00 mov [rbp+0x17c], r13w
        // NOPing the je makes registration always clear bits 1-3
        // (like Education), removing the bit2 origin-kind block on
        // /agent (flags=6) and /codebuilder (flags=4). The
        // permission=1 requirement is elsewhere and remains.
        bool patchFlagsClear(bool nop) {
            static constexpr std::uint8_t kPrefix[] = {0x40, 0x84, 0xF6};
            static constexpr std::uint8_t kOrig[]   = {0x74, 0x0F};
            static constexpr std::uint8_t kNop[]    = {0x90, 0x90};
            static constexpr std::uint8_t kSuffix[] = {
                0x41, 0x81, 0xE5, 0xF1, 0xFF, 0x00, 0x00, 0x66,
                0x44, 0x89, 0xAD, 0x7C, 0x01, 0x00, 0x00};
            return applyBranchPatch(
                {game::P().codebuilderFlagsClearGate, kPrefix,
                 sizeof(kPrefix), kOrig, kNop, sizeof(kOrig), kSuffix,
                 sizeof(kSuffix)},
                nop);
        }

        // Spawn-body reuse je (Profile::agentReuseGate):
        //   48 85 c0                test rax, rax ; existing agent?
        //   74 0d                   je +0x0d      ; none -> create
        //   80 b8 99 02 00 00 00    cmp byte [rax+0x299], 0
        // 74 0d -> eb 0d always creates (MultiAgent).
        bool patchAgentReuse(bool alwaysCreate) {
            static constexpr std::uint8_t kPrefix[]  = {0x48, 0x85, 0xC0};
            static constexpr std::uint8_t kOrig[]    = {0x74, 0x0D};
            static constexpr std::uint8_t kPatched[] = {0xEB, 0x0D};
            static constexpr std::uint8_t kSuffix[]  = {
                0x80, 0xB8, 0x99, 0x02, 0x00, 0x00, 0x00};
            return applyBranchPatch(
                {game::P().agentReuseGate, kPrefix, sizeof(kPrefix),
                 kOrig, kPatched, sizeof(kOrig), kSuffix,
                 sizeof(kSuffix)},
                alwaysCreate);
        }

        // /agent create reuse je (Profile::agentCreateReuseGate):
        //   48 85 c0             test rax, rax ; existing agent?
        //   0f 84 cf 00 00 00    je +0xcf      ; none -> create
        //   49 89 c7 48 89 f9    mov r15, rax / mov rcx, rdi
        // 0f 84 -> e9 .. 90 (jmp rel32 + nop) always creates.
        bool patchAgentCreateReuse(bool alwaysCreate) {
            static constexpr std::uint8_t kPrefix[]  = {0x48, 0x85, 0xC0};
            static constexpr std::uint8_t kOrig[]    = {0x0F, 0x84, 0xCF,
                                                        0x00, 0x00, 0x00};
            static constexpr std::uint8_t kPatched[] = {0xE9, 0xCF, 0x00,
                                                        0x00, 0x00, 0x90};
            static constexpr std::uint8_t kSuffix[]  = {0x49, 0x89, 0xC7,
                                                        0x48, 0x89, 0xF9};
            return applyBranchPatch(
                {game::P().agentCreateReuseGate, kPrefix,
                 sizeof(kPrefix), kOrig, kPatched, sizeof(kOrig),
                 kSuffix, sizeof(kSuffix)},
                alwaysCreate);
        }

        // ------------------------------------------------ queued buttons
        std::int64_t nowMs() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now().time_since_epoch())
                .count();
        }

        // Takes a queued button press. Presses older than 3s are
        // dropped: onTick only runs in a world, so a press queued
        // from the menu settings window must not fire on entry.
        bool consumePending(std::atomic<std::int64_t>& slot,
                            const char* what) {
            const std::int64_t at = slot.exchange(0);
            if (!at) return false;
            if (nowMs() - at > 3000) {
                log::warn("CodeBuilder: {} の押下が古いため破棄しました "
                          "(ワールド内で押してください)",
                          what);
                return false;
            }
            return true;
        }

        // --------------------------------------- MSVC shared_ptr release
        // The screen opener returns a shared_ptr<Screen> through its
        // out parameter. The game's own callers release it with the
        // standard _Ref_count_base sequence -- uses at control+8,
        // weaks at control+0xc, vtable[0] = _Destroy, vtable[1] =
        // _Delete_this (71 caller 0x1c490e0, 70 caller 0x1c240c0,
        // identical). Replicated exactly here instead of trusting
        // this DLL's STL to match the game's; the vtable and both
        // slots are validated first, and anything unexpected leaks
        // the reference deliberately rather than calling blind.
        bool validControlBlock(void* control) {
            void* vtable = nullptr;
            void* destroy = nullptr;
            void* deleteThis = nullptr;
            return control && mem::isReadable(control, 16) &&
                   readAt(control, 0, vtable) && vtable &&
                   mem::inMainModule(vtable) &&
                   readAt(vtable, 0, destroy) && destroy &&
                   mem::inMainModule(destroy) &&
                   mem::isExecutable(destroy) &&
                   readAt(vtable, 8, deleteThis) && deleteThis &&
                   mem::inMainModule(deleteThis) &&
                   mem::isExecutable(deleteThis);
        }

        std::atomic_ref<std::int32_t> refCountAt(void* control,
                                                 std::size_t off) {
            auto* p = static_cast<std::int32_t*>(
                static_cast<void*>(static_cast<std::uint8_t*>(control) +
                                   off));
            return std::atomic_ref<std::int32_t>(*p);
        }

        void callControlSlot(void* control, std::size_t slotOff) {
            void* vtable = nullptr;
            void* fn = nullptr;
            if (!readAt(control, 0, vtable) ||
                !readAt(vtable, slotOff, fn) || !fn)
                return;
            using Fn = void(__fastcall*)(void*);
            reinterpret_cast<Fn>(fn)(control);
        }

        // One strong reference, exactly as the game caller does it.
        void releaseSharedStrong(void* control) {
            if (!control) return;
            if (!validControlBlock(control)) {
                log::warn("CodeBuilder: 画面shared_ptrの制御ブロックを"
                          "検証できないため意図的にリークします ({:p})",
                          control);
                return;
            }
            if (refCountAt(control, 8).fetch_sub(1) == 1) {
                callControlSlot(control, 0);  // _Destroy
                if (refCountAt(control, 12).fetch_sub(1) == 1)
                    callControlSlot(control, 8);  // _Delete_this
            }
        }

        // One weak reference (the one this module retains).
        void releaseSharedWeak(void* control) {
            if (!control) return;
            if (!validControlBlock(control)) {
                log::warn("CodeBuilder: 画面weak参照の制御ブロックを"
                          "検証できないため意図的にリークします ({:p})",
                          control);
                return;
            }
            if (refCountAt(control, 12).fetch_sub(1) == 1)
                callControlSlot(control, 8);  // _Delete_this
        }


        // ------------------------------------------ WebView enablement
        // Retail never creates WebviewSystem and its renderer
        // early-returns, both behind the platform singleton's
        // vtable+0x9b0 gate (false stub in retail). The pieces
        // below replicate the exe's own paths, re-verified
        // 2026-12-20 on 70 and 71 (findings-codebuilder-
        // webview.md); every address comes from the profile and
        // every chain is validated before it is called or
        // written, so a mismatch degrades to a warning and the
        // previous (invisible-screen) behaviour, never a crash
        // or a half-built object.

        // The singleton NonOwnerPointer triple in .data: alive
        // flag pointer at slot-0x10, control block at slot-0x8,
        // object at slot (Profile::webviewGateSingleton). The
        // exe's gate call sites (startup, renderer, display
        // caller) all read exactly this triple, check *alive==1,
        // then vcall(obj, vtable+0x9b0). We do not take the
        // control reference the exe takes: the singleton lives
        // for the process lifetime, and we only read the object
        // and (once) rewrite its static vtable slot.
        bool resolveGateSingleton(void*& obj, void*& slot,
                                  void*& currentFn) {
            obj = slot = currentFn = nullptr;
            const std::uintptr_t slotVa = game::P().webviewGateSingleton;
            if (!slotVa) return false;
            auto* slotAddr =
                static_cast<std::uint8_t*>(game::va(slotVa));
            if (!slotAddr || !mem::inMainModule(slotAddr) ||
                !mem::isReadable(slotAddr - 0x10, 0x18))
                return false;
            const bool* alive = nullptr;
            if (!readAt(slotAddr - 0x10, 0, alive) ||
                !alive || !mem::isReadable(alive, sizeof(bool)) ||
                !*alive)
                return false;
            if (!readAt(slotAddr, 0, obj) || !obj) return false;
            void* vtable = nullptr;
            if (!readAt(obj, 0, vtable) || !vtable ||
                !mem::inMainModule(vtable) ||
                !mem::isReadable(
                    static_cast<std::uint8_t*>(vtable) + 0x9B0, 8))
                return false;
            slot = static_cast<std::uint8_t*>(vtable) + 0x9B0;
            if (!readAt(slot, 0, currentFn) || !currentFn ||
                !mem::inMainModule(currentFn) ||
                !mem::isExecutable(currentFn))
                return false;
            return true;
        }

        // True when fn's bytes are exactly the given stub
        // (false: 31 c0 c3, true: b8 01 00 00 00 c3; both unique
        // patterns at the same RVA on 70/71).
        bool stubBytesMatch(const void* fn,
                            const std::uint8_t* bytes,
                            std::size_t len) {
            std::uint8_t head[16]{};
            return fn && len <= sizeof(head) &&
                   mem::safeRead(fn, head, len) &&
                   std::memcmp(head, bytes, len) == 0;
        }

        // Platform WebView creation is absent in retail.
        // WebView instance creation (71 0x93fbd0) ends by
        // calling the platform singleton's vtable+0x9b8 with
        // (singleton, out shared_ptr, &vector of delegate
        // shared_ptrs); in retail that slot is a stub that
        // zeroes the out shared_ptr and returns (71
        // 0xb404d0: mov rax,rdx / xorps xmm0,xmm0 / movups
        // [rdx],xmm0 / ret), so the instance table stays
        // empty no matter what files sit next to the exe.
        // Education instead imports libcef.dll and ships
        // Minecraft.CodeBuilder.exe + the CEF runtime;
        // retail imports neither, so copying CEF files into
        // a retail instance cannot create the platform
        // object. Late-creating the holder/WebviewSystem
        // anyway registered the CodeBuilder subsystem
        // mid-world and the game crashed immediately after
        // the screen push (2026-12-20 01:26 real hardware,
        // no WER event, .crashedsession at the push
        // second). Until we host a web view ourselves, the
        // safe behaviour is the pre-holder one: screen
        // opens, navigate/renderer see the empty instance
        // and no-op, nothing crashes.
        // Self-hosted WebView2 host (codebuilder_webview.hpp):
        // when the platform create slot is the retail stub, the
        // navigate detour shows our own window with the final
        // URL instead of creating holder/WebviewSystem (the
        // 2026-12-20 01:26 crash path). The experimental flag
        // opts back into that path with the create slot swapped
        // to a delegate-capturing stub; default OFF.
        std::atomic<bool> g_selfHostedWebView{true};
        std::atomic<std::int64_t> g_pendingOpenMs{0};
        std::atomic<bool> g_captureDelegate{false};
        std::atomic<bool> g_selfHostedShown{false};
        std::atomic<bool> g_companionProbe{false};

        bool platformWebViewAbsent() {
            void* obj = nullptr;
            void* slot = nullptr;
            void* gateFn = nullptr;
            if (!resolveGateSingleton(obj, slot, gateFn))
                return false;  // unknown: keep old behaviour
            void* vtable = nullptr;
            void* createFn = nullptr;
            if (!readAt(obj, 0, vtable) || !vtable ||
                !readAt(vtable, 0x9B8, createFn) || !createFn ||
                !mem::inMainModule(createFn) ||
                !mem::isExecutable(createFn))
                return false;
            static constexpr std::uint8_t kEmptySharedStub[] = {
                0x48, 0x89, 0xD0, 0x0F, 0x57, 0xC0,
                0x0F, 0x11, 0x02, 0xC3};
            return stubBytesMatch(createFn, kEmptySharedStub,
                                  sizeof(kEmptySharedStub));
        }

        // Temporary companion-origin diagnosis (2026-12-20).
        // The exe's setup (71 0x9407a0) reaches the companion
        // service owner through the embedded object at
        // [root+0x20]+0x18: vtable+0x10 locks the WebView holder,
        // vtable+0x30 locks the owner that is passed to the
        // companion service factory (71 0x267f080). This probe
        // only reads those two owners and their fields; it never
        // creates a holder, a WebviewSystem or a service.
        void probeCompanionOwners(void* rootObj) {
            static std::atomic<void*> lastRoot{nullptr};
            if (!rootObj || lastRoot.exchange(rootObj) == rootObj)
                return;
            void* inner = nullptr;
            if (!readAt(rootObj, 0x20, inner) || !inner) {
                log::warn("CodeBuilder: companion probe root+0x20 "
                          "null (root={:p})", rootObj);
                return;
            }
            void* embedded =
                static_cast<std::uint8_t*>(inner) + 0x18;
            void* vtable = nullptr;
            if (!readAt(embedded, 0, vtable) || !vtable ||
                !mem::isReadable(
                    static_cast<std::uint8_t*>(vtable) + 0x38, 8)) {
                log::warn("CodeBuilder: companion probe embedded "
                          "vtable unreadable (root={:p} inner={:p} "
                          "embedded={:p} vtable={:p})",
                          rootObj, inner, embedded, vtable);
                return;
            }
            void* lock10 = nullptr;
            void* lock30 = nullptr;
            readAt(vtable, 0x10, lock10);
            readAt(vtable, 0x30, lock30);
            log::info("CodeBuilder: companion probe root={:p} "
                      "inner={:p} embedded={:p} vtableRVA={:#x} "
                      "lock10RVA={:#x} lock30RVA={:#x}",
                      rootObj, inner, embedded, rvaOf(vtable),
                      lock10 && mem::inMainModule(lock10)
                          ? rvaOf(lock10) : 0,
                      lock30 && mem::inMainModule(lock30)
                          ? rvaOf(lock30) : 0);
            struct NonOwnerPtr {
                const bool* alive;
                void*       ctrl;
                void*       ptr;
            };
            using LockFn = void* (__fastcall*)(void*, void*);
            auto describe = [&](const char* name, void* fn) {
                if (!fn || !mem::inMainModule(fn) ||
                    !mem::isExecutable(fn)) {
                    log::warn("CodeBuilder: companion probe {} lock "
                              "function invalid ({:p})", name, fn);
                    return;
                }
                NonOwnerPtr out{nullptr, nullptr, nullptr};
                log::info("CodeBuilder: companion probe {} calling "
                          "lock fnRVA={:#x}", name, rvaOf(fn));
                reinterpret_cast<LockFn>(fn)(embedded, &out);
                int alive = -1;
                if (out.alive &&
                    mem::isReadable(out.alive, sizeof(bool)))
                    alive = *out.alive ? 1 : 0;
                void* ptrVtable = nullptr;
                void* f28 = nullptr;
                void* fd8 = nullptr;
                bool f124ok = false;
                std::uint32_t f124 = 0;
                if (out.ptr && !mem::inMainModule(out.ptr)) {
                    readAt(out.ptr, 0, ptrVtable);
                    readAt(out.ptr, 0x28, f28);
                    readAt(out.ptr, 0xD8, fd8);
                    f124ok = readAt(out.ptr, 0x124, f124);
                }
                const auto snap = instance::snapshot();
                log::info("CodeBuilder: companion probe {} alive={} "
                          "ctrl={:p} ptr={:p} ptrVtableRVA={:#x} "
                          "equalsCI={} CI={:p} +0x28={:p} +0xd8={:p} "
                          "+0x124={}{}",
                          name, alive, out.ctrl, out.ptr,
                          ptrVtable && mem::inMainModule(ptrVtable)
                              ? rvaOf(ptrVtable) : 0,
                          out.ptr && out.ptr == snap.ci, snap.ci,
                          f28, fd8, f124ok ? f124 : 0,
                          f124ok ? "" : " (unreadable)");
                if (out.ctrl) releaseSharedStrong(out.ctrl);
            };
            describe("holder", lock10);
            describe("owner", lock30);
        }

        // Last-resort crash logger: the 01:26 crash left no
        // WER event and no dump, so the faulting RVA was
        // unknowable after the fact. Log fatal exceptions
        // (code, fault address, module-relative RVA,
        // registers) and pass them on untouched.
        std::atomic<bool> g_crashLoggerInstalled{false};
        LONG WINAPI crashLogger(EXCEPTION_POINTERS* ep) {
            static std::atomic<bool> inside{false};
            if (!ep || !ep->ExceptionRecord || !ep->ContextRecord)
                return EXCEPTION_CONTINUE_SEARCH;
            const DWORD code = ep->ExceptionRecord->ExceptionCode;
            if (code != EXCEPTION_ACCESS_VIOLATION &&
                code != EXCEPTION_ILLEGAL_INSTRUCTION &&
                code != EXCEPTION_STACK_OVERFLOW &&
                code != 0xC0000409)  // stack buffer overrun / abort
                return EXCEPTION_CONTINUE_SEARCH;
            bool expected = false;
            if (!inside.compare_exchange_strong(expected, true))
                return EXCEPTION_CONTINUE_SEARCH;
            const auto* ctx = ep->ContextRecord;
            void* fault = ep->ExceptionRecord->ExceptionAddress;
            const auto faultVa =
                reinterpret_cast<std::uintptr_t>(fault);
            std::uintptr_t mainBase = 0;
            if (void* mainMod = GetModuleHandleW(nullptr))
                mainBase = reinterpret_cast<std::uintptr_t>(mainMod);
            log::error(
                "CodeBuilder: fatal exception code={:#010x} "
                "fault={:p} mainRVA={:#x} rip={:#x} rsp={:#x} "
                "rax={:#x} rbx={:#x} rcx={:#x} rdx={:#x} "
                "rsi={:#x} rdi={:#x} r8={:#x} r9={:#x}",
                code, fault,
                mainBase && faultVa >= mainBase
                    ? faultVa - mainBase
                    : std::uintptr_t{0},
                ctx->Rip, ctx->Rsp, ctx->Rax, ctx->Rbx, ctx->Rcx,
                ctx->Rdx, ctx->Rsi, ctx->Rdi, ctx->R8, ctx->R9);
            inside.store(false);
            return EXCEPTION_CONTINUE_SEARCH;
        }

        void installCrashLogger() {
            bool expected = false;
            if (!g_crashLoggerInstalled.compare_exchange_strong(
                    expected, true))
                return;
            if (AddVectoredExceptionHandler(1, &crashLogger))
                log::info("CodeBuilder: crash logger installed");
            else
                g_crashLoggerInstalled.store(false);
        }

        // Holder acquisition, mirroring the navigate getter
        // (71 0x2e3d190 / 70 0x2e18160): inner = [root+0x20],
        // the embedded object at inner+0x18 is locked through
        // its vtable+0x10, yielding a NonOwnerPointer
        // {alive, ctrl, holder}. root is the UI root control
        // the controller holds at +0xbf0 (grand-base ctor
        // 71 0x3a046f0 stores the root shared_ptr there; the
        // navigate function passes [controller+0xbf0] to the
        // getter). It is NOT the screen opener's game argument:
        // feeding that in was the real-hardware failure of
        // 2026-12-20 (holder acquisition failed every time,
        // because [game+0x20] is not the getter's inner object,
        // so WebviewSystem was never created and the screen
        // stayed blank). The exe releases the control
        // block twice for this lock (two strong references in
        // its OwnerPointer); we release once via
        // releaseSharedStrong, deliberately leaking the other
        // reference rather than risking an over-release -- the
        // holder is process-lifetime either way.
        struct HolderLock {
            void* holder{nullptr};
            void* ctrl{nullptr};
        };

        // Stage-by-stage diagnostics for lockWebViewHolder: the
        // 2026-12-20 01:11 real-hardware run failed here with no
        // stage information (root valid, navigate detour ran,
        // screen pushed, holder never acquired), so every
        // failure now logs the values it saw, including the raw
        // embedded-object fields, to tell a not-yet-ready holder
        // (alive/ptr empty, retry may fix) from a validation
        // mismatch (vtable/lockFn outside the main module --
        // the exe calls the slot regardless, so inMainModule is
        // no longer required below, only readability of the
        // vtable and executability of the lock function).
        void logEmbeddedRaw(void* embedded) {
            void* f8 = nullptr;
            void* f10 = nullptr;
            void* f18 = nullptr;
            void* f20 = nullptr;
            readAt(embedded, 0x8, f8);
            readAt(embedded, 0x10, f10);
            readAt(embedded, 0x18, f18);
            readAt(embedded, 0x20, f20);
            log::warn("CodeBuilder: holder lock診断 embedded={:p} "
                      "raw+0x8={:p} +0x10={:p} +0x18={:p} "
                      "+0x20={:p}",
                      embedded, f8, f10, f18, f20);
        }

        bool lockWebViewHolder(void* rootObj, HolderLock& out) {
            out = {};
            void* inner = nullptr;
            if (!rootObj || !readAt(rootObj, 0x20, inner) || !inner) {
                log::warn("CodeBuilder: holder lock失敗 stage=root+0x20 "
                          "(root={:p} inner={:p})",
                          rootObj, inner);
                return false;
            }
            void* embedded =
                static_cast<std::uint8_t*>(inner) + 0x18;
            if (!mem::isReadable(embedded, 8)) {
                log::warn("CodeBuilder: holder lock失敗 "
                          "stage=embedded読取不可 (root={:p} "
                          "inner={:p} embedded={:p})",
                          rootObj, inner, embedded);
                return false;
            }
            void* vtable = nullptr;
            void* lockFn = nullptr;
            if (!readAt(embedded, 0, vtable) || !vtable ||
                !mem::isReadable(
                    static_cast<std::uint8_t*>(vtable) + 0x10, 8) ||
                !readAt(vtable, 0x10, lockFn) || !lockFn ||
                !mem::isExecutable(lockFn)) {
                log::warn("CodeBuilder: holder lock失敗 "
                          "stage=vtable/lockFn検証 (root={:p} "
                          "inner={:p} embedded={:p} vtable={:p} "
                          "vtableRVA={:#x} vtable主モジュール内={} "
                          "lockFn={:p} lockFnRVA={:#x} "
                          "lockFn主モジュール内={} lockFn実行可={})",
                          rootObj, inner, embedded, vtable,
                          vtable && mem::inMainModule(vtable)
                              ? rvaOf(vtable)
                              : 0,
                          vtable && mem::inMainModule(vtable),
                          lockFn,
                          lockFn && mem::inMainModule(lockFn)
                              ? rvaOf(lockFn)
                              : 0,
                          lockFn && mem::inMainModule(lockFn),
                          lockFn && mem::isExecutable(lockFn));
                logEmbeddedRaw(embedded);
                return false;
            }
            struct NonOwnerPtr {
                const bool* alive;
                void*       ctrl;
                void*       ptr;
            };
            NonOwnerPtr locked{nullptr, nullptr, nullptr};
            using LockFn = void*(__fastcall*)(void*, void*);
            reinterpret_cast<LockFn>(lockFn)(embedded, &locked);
            out.ctrl = locked.ctrl;
            int aliveValue = -1;
            if (locked.alive &&
                mem::isReadable(locked.alive, sizeof(bool)))
                aliveValue = *locked.alive ? 1 : 0;
            void* holder30 = nullptr;
            void* holder60 = nullptr;
            const bool holder30Readable =
                locked.ptr &&
                readAt(locked.ptr, 0x30, holder30);
            const bool holder60Readable =
                locked.ptr &&
                readAt(locked.ptr, 0x60, holder60);
            if (aliveValue != 1 || !locked.ptr ||
                !holder30Readable || !holder60Readable) {
                log::warn("CodeBuilder: holder lock失敗 "
                          "stage=lock結果検証 (root={:p} inner={:p} "
                          "vtableRVA={:#x} lockFnRVA={:#x} "
                          "alivePtr={:p} alive値={} ctrl={:p} "
                          "holder={:p} holder+0x30={:p} (読取{}) "
                          "holder+0x60={:p} (読取{}))。exe経路でも"
                          "alive!=1なら取得失敗になるため、"
                          "タイミング起因ならpush後リトライで"
                          "回復する可能性があります",
                          rootObj, inner,
                          mem::inMainModule(vtable) ? rvaOf(vtable) : 0,
                          mem::inMainModule(lockFn) ? rvaOf(lockFn) : 0,
                          static_cast<const void*>(locked.alive),
                          aliveValue, locked.ctrl, locked.ptr,
                          holder30, holder30Readable, holder60,
                          holder60Readable);
                logEmbeddedRaw(embedded);
                releaseSharedStrong(out.ctrl);
                out = {};
                return false;
            }
            log::info("CodeBuilder: holder lock成功 root={:p} "
                      "inner={:p} vtableRVA={:#x} lockFnRVA={:#x} "
                      "holder={:p} holder+0x30={:p} "
                      "holder+0x60={:p}",
                      rootObj, inner,
                      mem::inMainModule(vtable) ? rvaOf(vtable) : 0,
                      mem::inMainModule(lockFn) ? rvaOf(lockFn) : 0,
                      locked.ptr, holder30, holder60);
            out.holder = locked.ptr;
            return true;
        }

        // Game allocator (Profile::allocatorGlobal, vtable+8 =
        // alloc(this, size)) -- the same allocator and call
        // shape the startup WebviewSystem creation uses. Must
        // be the game's: the object is later freed by game code.
        void* gameAllocWebView(std::size_t size) {
            void* allocator = nullptr;
            if (!mem::safeRead(game::va(game::P().allocatorGlobal),
                               &allocator, sizeof(allocator)) ||
                !allocator)
                return nullptr;
            void* vtable = nullptr;
            void* fn = nullptr;
            if (!readAt(allocator, 0, vtable) || !vtable ||
                !mem::inMainModule(vtable) ||
                !readAt(vtable, 8, fn) || !fn ||
                !mem::inMainModule(fn) || !mem::isExecutable(fn))
                return nullptr;
            using AllocFn = void*(__fastcall*)(void*, std::size_t);
            return reinterpret_cast<AllocFn>(fn)(allocator, size);
        }

        // MSVC std::string (SSO buffer, size +0x10, capacity
        // +0x18), built exactly as the startup code builds the
        // "WebviewSystem" argument on its stack. The base ctor
        // takes it by move (std::string&&) and empties it.
        struct MsvcString {
            char          buf[16];
            std::uint64_t size;
            std::uint64_t capacity;
        };
        static_assert(sizeof(MsvcString) == 32);

        // Reads a game MSVC string for diagnostics only.
        // Strictly validated (size/capacity sane, printable
        // ASCII) so a wrong offset cannot produce garbage logs
        // or read out of bounds.
        bool readGameString(const void* base, std::size_t off,
                            std::string& out) {
            out.clear();
            MsvcString s{};
            if (!base || !mem::safeRead(
                             static_cast<const std::uint8_t*>(base) +
                                 off,
                             &s, sizeof(s)))
                return false;
            if (s.size == 0 || s.size > 2048 ||
                s.capacity < s.size || s.capacity > 65536)
                return false;
            const char* data = s.buf;
            if (s.capacity > 15) {
                void* heap = nullptr;
                std::memcpy(&heap, s.buf, sizeof(heap));
                if (!heap || !mem::isReadable(heap, s.size + 1))
                    return false;
                data = static_cast<const char*>(heap);
            }
            for (std::uint64_t i = 0; i < s.size; ++i) {
                const auto c = static_cast<unsigned char>(data[i]);
                if (c < 0x21 || c > 0x7E) return false;
            }
            out.assign(data, static_cast<std::size_t>(s.size));
            return true;
        }

        // Creates the WebView holder itself when retail never
        // did. The navigate getter locks inner+0x18's embedded
        // object (vtable+0x10, 71 0x1251a40), which reads
        // [embedded+0x1698] == [inner+0x16b0]; that field is
        // only written by the startup init step
        // (Profile::webviewHolderInit), gated by the embedded
        // vtable+0x38 education check -- so in retail it stays
        // null and every lock returns empty (2026-12-20 01:16
        // real-hardware log: stage=lock結果検証 alivePtr=0,
        // retries included). We call the exe's own init step
        // late, with the +0x38 slot swapped to the return-true
        // stub for the duration of the call only, so holder
        // construction and its registration tail run exactly
        // as at startup (the holder ctor in turn creates
        // WebviewSystem when the singleton gate is already
        // true). The holder is game-owned and process-lifetime;
        // it is never removed on OFF/eject.
        bool createWebViewHolder(void* rootObj) {
            const std::uintptr_t initVa = game::P().webviewHolderInit;
            if (!initVa || !game::P().webviewGateTrueStub)
                return false;
            void* inner = nullptr;
            if (!rootObj || !readAt(rootObj, 0x20, inner) || !inner ||
                !mem::isReadable(
                    static_cast<std::uint8_t*>(inner) + 0x16B0, 8))
                return false;
            void* existing = nullptr;
            if (!readAt(inner, 0x16B0, existing)) return false;
            if (existing) return true; // lock failure is not absence
            void* embedded =
                static_cast<std::uint8_t*>(inner) + 0x18;
            void* vtable = nullptr;
            void* gateSlot = nullptr;
            void* gateFn = nullptr;
            if (!readAt(embedded, 0, vtable) || !vtable ||
                !mem::inMainModule(vtable) ||
                !mem::isReadable(
                    static_cast<std::uint8_t*>(vtable) + 0x38, 8) ||
                !readAt(vtable, 0x38, gateFn) || !gateFn ||
                !mem::inMainModule(gateFn) ||
                !mem::isExecutable(gateFn))
                return false;
            gateSlot = static_cast<std::uint8_t*>(vtable) + 0x38;
            void* trueStub = game::va(game::P().webviewGateTrueStub);
            static constexpr std::uint8_t kTrueStub[] = {
                0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3};
            if (!trueStub || !mem::inMainModule(trueStub) ||
                !stubBytesMatch(trueStub, kTrueStub, sizeof(kTrueStub)))
                return false;
            void* initFn = game::va(initVa);
            // Prologue pin, byte-identical on 70/71 (includes
            // mov rsi,[rcx+8] / mov rax,[rcx+0x10], the arg
            // struct loads).
            static constexpr std::uint8_t kInitPrologue[] = {
                0x55, 0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53,
                0x48, 0x81, 0xEC, 0xA8, 0x00, 0x00, 0x00, 0x48,
                0x8D, 0xAC, 0x24, 0x80, 0x00, 0x00, 0x00, 0x48,
                0xC7, 0x45, 0x20, 0xFE, 0xFF, 0xFF, 0xFF, 0x48,
                0x8B, 0x71, 0x08, 0x48, 0x8B, 0x41, 0x10};
            std::uint8_t head[sizeof(kInitPrologue)]{};
            if (!initFn || !mem::inMainModule(initFn) ||
                !mem::isExecutable(initFn) ||
                !mem::safeRead(initFn, head, sizeof(head)) ||
                std::memcmp(head, kInitPrologue, sizeof(head)) != 0) {
                log::warn("CodeBuilder: holder初期化関数のプロローグ"
                          "検証に失敗しました ({:p})。holderは"
                          "生成されません",
                          initFn);
                return false;
            }
            const bool swapped = gateFn != trueStub;
            if (swapped &&
                !hook::patchBytes(gateSlot, &trueStub, sizeof(trueStub))) {
                log::warn("CodeBuilder: holder生成ゲート "
                          "(vtable+0x38) の差し替えに失敗しました "
                          "(slot={:p})",
                          gateSlot);
                return false;
            }
            struct NameView {
                const char*  ptr;
                std::size_t  len;
            };
            struct InitArg {
                void*     unused;
                void*     inner;
                NameView* name;
            };
            NameView name{nullptr, 0};
            InitArg arg{nullptr, inner, &name};
            using InitFn = bool(__fastcall*)(void*);
            const bool initOk =
                reinterpret_cast<InitFn>(initFn)(&arg);
            if (swapped)
                hook::patchBytes(gateSlot, &gateFn, sizeof(gateFn));
            void* holder = nullptr;
            readAt(inner, 0x16B0, holder);
            log::info("CodeBuilder: holder初期化ステップを実行しました "
                      "(init RVA {:#x} 戻り={} inner={:p} "
                      "holder={:p} gateFn RVA {:#x} 差し替え={})",
                      rvaOf(initFn), initOk, inner, holder,
                      rvaOf(gateFn), swapped);
            return holder != nullptr;
        }

        // Creates WebviewSystem into holder+0x60 when null.
        // rootObj is the UI root control at controller+0xbf0
        // (see lockWebViewHolder). True when a system is
        // present afterwards. Every piece is validated before
        // allocating and the object is stored only once fully
        // constructed, so a failure never leaves a half-built
        // system behind; the caller (navigate detour) still
        // runs the original navigate either way.
        bool ensureWebViewSystemForRoot(void* rootObj) {
            installCrashLogger();
            if (platformWebViewAbsent()) {
                // CaptureDelegateExperimental used to opt back
                // into holder creation here; it crashed again
                // 2026-12-20 02:17 (holder+0x70 null, RVA
                // 0x121235f) with the setting restored ON from
                // config, so it is inert on retail now.
                // Retail: no platform WebView. Do NOT create the
                // holder/WebviewSystem (01:26 crash); the
                // navigate detour shows the self-hosted WebView2
                // window with the captured final URL instead.
                // Returning true here only means "no retry owed":
                // the original navigate still runs and no-ops on
                // the empty instance table, as before.
                static std::atomic<bool> warned{false};
                bool expected = false;
                if (warned.compare_exchange_strong(expected, true)) {
                    log::warn(
                        "CodeBuilder: retail build has no platform "
                        "WebView implementation (singleton "
                        "vtable+0x9b8 is an empty-shared_ptr stub; "
                        "no libcef import). Holder/WebviewSystem "
                        "creation is skipped so opening the screen "
                        "cannot crash; the self-hosted WebView2 "
                        "window shows the editor instead. Copying "
                        "CEF files next to the exe does not "
                        "change this.");
                    if (!g_selfHostedWebView.load(
                            std::memory_order_relaxed))
                        ui::toast(
                            "Code Builder: SelfHostedWebView OFF "
                            "のため編集画面は空白です",
                            9000);
                }
                return true;
            }
            if (!game::P().webviewSystemVtable ||
                !game::P().webviewSystemBaseCtor) {
                log::warn("CodeBuilder: このビルド ({}) ではWebviewSystem"
                          "生成は未対応です (画面は従来どおり開きます)",
                          game::P().id);
                return false;
            }
            HolderLock lock;
            if (!lockWebViewHolder(rootObj, lock) &&
                !(createWebViewHolder(rootObj) &&
                  lockWebViewHolder(rootObj, lock))) {
                log::warn("CodeBuilder: WebView holderを取得できませんでした "
                          "(root={:p})。画面は従来どおり開きますが、"
                          "HTMLは読み込まれない可能性があります",
                          rootObj);
                return false;
            }
            // Release the holder reference on every path below.
            struct LockGuard {
                void* ctrl;
                ~LockGuard() { releaseSharedStrong(ctrl); }
            } guard{lock.ctrl};

            void* existing = nullptr;
            if (!readAt(lock.holder, 0x60, existing)) {
                log::warn("CodeBuilder: holder+0x60を読めませんでした "
                          "(holder={:p})",
                          lock.holder);
                return false;
            }
            void* expectedVtable =
                game::va(game::P().webviewSystemVtable);
            log::info("CodeBuilder: WebView診断 root={:p} holder={:p} "
                      "holder+0x60 (WebviewSystem)={:p}",
                      rootObj, lock.holder, existing);
            if (existing) {
                void* vtable = nullptr;
                if (readAt(existing, 0, vtable) &&
                    vtable != expectedVtable)
                    log::warn("CodeBuilder: 既存WebviewSystemのvtableが"
                              "想定と異なります (vtable RVA {:#x})。"
                              "そのまま使います",
                              vtable ? rvaOf(vtable) : 0);
                return true;
            }
            // Startup sequence (71 0x2111f27-0x2111fcc /
            // 70 0x20ecf07-0x20ecfac), replicated exactly.
            void* parent = nullptr;
            if (!readAt(lock.holder, 0x30, parent) || !parent) {
                log::warn("CodeBuilder: holder+0x30が空のため"
                          "WebviewSystemを生成しません (holder={:p})",
                          lock.holder);
                return false;
            }
            void* baseCtor = game::va(game::P().webviewSystemBaseCtor);
            // Base-ctor prologue, byte-identical on 70/71 (the
            // std::string&& move at its head included).
            static constexpr std::uint8_t kBaseCtorPrologue[] = {
                0x55, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x70, 0x48,
                0x8D, 0x6C, 0x24, 0x70, 0x48, 0xC7, 0x45, 0xF8,
                0xFE, 0xFF, 0xFF, 0xFF, 0x48, 0x89, 0xCE, 0x0F,
                0x10, 0x02, 0x0F, 0x10, 0x4A, 0x10, 0x0F, 0x29};
            std::uint8_t head[sizeof(kBaseCtorPrologue)]{};
            void* vtableSlot0 = nullptr;
            if (!baseCtor || !mem::inMainModule(baseCtor) ||
                !mem::isExecutable(baseCtor) ||
                !mem::safeRead(baseCtor, head, sizeof(head)) ||
                std::memcmp(head, kBaseCtorPrologue, sizeof(head)) != 0 ||
                !expectedVtable || !mem::inMainModule(expectedVtable) ||
                !readAt(expectedVtable, 0, vtableSlot0) ||
                !vtableSlot0 || !mem::inMainModule(vtableSlot0) ||
                !mem::isExecutable(vtableSlot0)) {
                log::warn("CodeBuilder: WebviewSystem基底ctor/vtableを"
                          "検証できませんでした (baseCtor={:p} "
                          "vtable={:p})。生成しません",
                          baseCtor, expectedVtable);
                return false;
            }
            void* memBlock = gameAllocWebView(0xD0);
            if (!memBlock) {
                log::warn("CodeBuilder: WebviewSystem用メモリ (0xd0) を"
                          "ゲームアロケータで確保できませんでした");
                return false;
            }
            MsvcString name{};
            std::memcpy(name.buf, "WebviewSystem", 13);
            name.size = 13;
            name.capacity = 15;
            using BaseCtorFn = void(__fastcall*)(void*, void*);
            reinterpret_cast<BaseCtorFn>(baseCtor)(memBlock, &name);
            auto* bytes = static_cast<std::uint8_t*>(memBlock);
            std::memcpy(bytes, &expectedVtable, sizeof(expectedVtable));
            std::memset(bytes + 0x88, 0, 0xD0 - 0x88);
            std::memcpy(bytes + 0xB8, &parent, sizeof(parent));
            // Store only if still null; if the game created one in
            // the meantime, keep theirs and leak ours deliberately
            // (freeing a game-allocator object from here is not a
            // verified path, and 0xd0 bytes once is harmless).
            void* nowExisting = nullptr;
            if (!readAt(lock.holder, 0x60, nowExisting) || nowExisting) {
                log::warn("CodeBuilder: 生成中にholder+0x60が埋まったため"
                          "自前生成分は格納しません (existing={:p}、"
                          "生成分 {:p} は意図的にリーク)",
                          nowExisting, memBlock);
                return nowExisting != nullptr;
            }
            std::memcpy(static_cast<std::uint8_t*>(lock.holder) + 0x60,
                        &memBlock, sizeof(memBlock));
            void* stored = nullptr;
            if (!readAt(lock.holder, 0x60, stored) ||
                stored != memBlock) {
                log::warn("CodeBuilder: WebviewSystem格納後の検証に"
                          "失敗しました (holder={:p} stored={:p})",
                          lock.holder, stored);
                return false;
            }
            log::info("CodeBuilder: WebviewSystemを生成しました "
                      "(holder={:p} system={:p} vtable RVA {:#x} "
                      "[+0xb8]=holder+0x30={:p})。この後のnavigateで"
                      "WebViewインスタンス生成とURL読み込みが進みます",
                      lock.holder, memBlock, rvaOf(expectedVtable),
                      parent);
            return true;
        }

        // Controller navigate hook. The root control (and thus
        // the holder) only exists once the controller ctor
        // runs, and the ctor calls navigate(controller,
        // &finalURL) itself -- so the detour creates
        // WebviewSystem from [controller+0xbf0] first and then
        // calls the original, letting instance creation, URL
        // load and delegate registration proceed in exe order.
        // Navigate is CodeBuilder-specific (71 callers: ctor
        // 0x168e6e4 and the modal-OK lambda 0x16c1f43; 70
        // likewise), so hooking it while ON also covers the
        // /codebuilder command path. The captured controller
        // feeds the post-open diagnostics (screen+0x10 is a
        // refcount pair, not the controller).
        hook::FuncHook*    g_navigateHook{nullptr};
        std::atomic<void*> g_capturedController{nullptr};
        // Result of the most recent ensure inside the detour, so
        // openScreenNow knows whether a post-push retry is owed.
        std::atomic<bool> g_lastEnsureOk{false};
        // Post-push retry state (see tickWebViewRetry below):
        // the holder may not be lockable yet at ctor/navigate
        // time (2026-12-20 01:11: detour ran, root valid, lock
        // failed, screen pushed but blank), so a failed ensure
        // is retried a few times over the next ~1.5s of ticks,
        // re-running navigate once the system exists.
        std::atomic<void*> g_retryController{nullptr};
        std::atomic<int>   g_retryTicksLeft{0};
        std::atomic<int>   g_retryAttemptsLeft{0};

        void scheduleWebViewRetry(void* controller) {
            if (!controller) return;
            g_retryController.store(controller,
                                    std::memory_order_relaxed);
            g_retryAttemptsLeft.store(4, std::memory_order_relaxed);
            g_retryTicksLeft.store(2, std::memory_order_relaxed);
            log::info("CodeBuilder: WebviewSystem生成をpush後"
                      "リトライに回しました (controller={:p}、"
                      "最大4回・約1.5秒)",
                      controller);
        }

        void clearWebViewRetry() {
            g_retryAttemptsLeft.store(0, std::memory_order_relaxed);
            g_retryController.store(nullptr,
                                    std::memory_order_relaxed);
        }

        // Experimental delegate capture (setting default OFF):
        // swap singleton vtable+0x9b8 to this function, which
        // logs the delegates vector the instance creation
        // (71 0x93fbd0) passes -- element 0 is the WebView
        // instance shared_ptr, element 1 the codeScreen
        // delegate (71 vtable RVA 0x10299ac0; canHandle +0x10
        // 0x93f5a0, handle +0x18 0x93f670, onLoad +0x30
        // 0x93f910) -- retains a strong reference to it, and
        // leaves *out empty exactly like the retail stub.
        // Enabling this re-enters holder/WebviewSystem
        // creation, which crashed on 2026-12-20 01:26, so it
        // is opt-in only and never the default path. Even
        // captured, handle() is not called yet: its payload is
        // a game Json::Value passed by value (type byte at
        // +0x10; verified in 0x93f670), which we cannot
        // construct from the IPC JSON string yet.
        void* g_createSlot{nullptr};
        void* g_createOriginal{nullptr};
        void* g_capturedDelegate{nullptr};
        void* g_capturedDelegateControl{nullptr};

        void __fastcall detourPlatformCreate(void* singleton,
                                             void** out,
                                             void* delegates) {
            if (out) {
                out[0] = nullptr;
                out[1] = nullptr;
            }
            void* begin = nullptr;
            void* end = nullptr;
            if (delegates && readAt(delegates, 0, begin) &&
                readAt(delegates, 8, end) && begin && end &&
                end >= begin) {
                const std::size_t count =
                    (static_cast<std::uint8_t*>(end) -
                     static_cast<std::uint8_t*>(begin)) / 16;
                log::warn("CodeBuilder: platform create捕捉 "
                          "(singleton={:p} delegates={}件)",
                          singleton, count);
                for (std::size_t i = 0; i < count && i < 8; ++i) {
                    void* obj = nullptr;
                    void* control = nullptr;
                    void* vtable = nullptr;
                    const auto* elem =
                        static_cast<std::uint8_t*>(begin) + i * 16;
                    if (!readAt(elem, 0, obj) ||
                        !readAt(elem, 8, control) || !obj ||
                        !readAt(obj, 0, vtable))
                        continue;
                    log::warn("CodeBuilder: delegate[{}] obj={:p} "
                              "control={:p} vtable RVA {:#x}",
                              i, obj, control,
                              vtable && mem::inMainModule(vtable)
                                  ? rvaOf(vtable)
                                  : std::uintptr_t{0});
                    // Retain the codeScreen delegate (71 vtable
                    // RVA pinned; other builds log only).
                    if (vtable && mem::inMainModule(vtable) &&
                        rvaOf(vtable) == 0x10299AC0 &&
                        control && validControlBlock(control) &&
                        !g_capturedDelegate) {
                        refCountAt(control, 8).fetch_add(1);
                        g_capturedDelegate = obj;
                        g_capturedDelegateControl = control;
                        log::warn("CodeBuilder: codeScreen delegate"
                                  "を保持しました (obj={:p}。"
                                  "handle配線は未実装: payloadは"
                                  "Json::Value値渡し)",
                                  obj);
                    }
                }
            } else {
                log::warn("CodeBuilder: platform create捕捉 "
                          "(singleton={:p} delegates読取不可 {:p})",
                          singleton, delegates);
            }
        }

        bool installCreateCapture() {
            if (g_createSlot) return true;
            void* obj = nullptr;
            void* slot = nullptr;
            void* gateFn = nullptr;
            if (!resolveGateSingleton(obj, slot, gateFn))
                return false;
            void* vtable = nullptr;
            void* createFn = nullptr;
            if (!readAt(obj, 0, vtable) || !vtable ||
                !readAt(vtable, 0x9B8, createFn) || !createFn)
                return false;
            void* createSlot =
                static_cast<std::uint8_t*>(vtable) + 0x9B8;
            void* ours =
                reinterpret_cast<void*>(&detourPlatformCreate);
            if (!hook::patchBytes(createSlot, &ours, sizeof(ours)))
                return false;
            g_createSlot = createSlot;
            g_createOriginal = createFn;
            log::warn("CodeBuilder: 実験的delegate捕捉を設置"
                      "しました (vtable+0x9b8: RVA {:#x} -> 自前。"
                      "holder生成経路のためクラッシュ注意)",
                      mem::inMainModule(createFn)
                          ? rvaOf(createFn)
                          : std::uintptr_t{0});
            return true;
        }

        void removeCreateCapture() {
            if (g_capturedDelegateControl) {
                releaseSharedStrong(g_capturedDelegateControl);
                g_capturedDelegateControl = nullptr;
                g_capturedDelegate = nullptr;
            }
            if (!g_createSlot) return;
            void* current = nullptr;
            void* ours =
                reinterpret_cast<void*>(&detourPlatformCreate);
            if (readAt(g_createSlot, 0, current) && current == ours)
                hook::patchBytes(g_createSlot, &g_createOriginal,
                                 sizeof(g_createOriginal));
            g_createSlot = nullptr;
            g_createOriginal = nullptr;
        }

        void __fastcall detourNavigate(void* controller, void* url) {
            g_capturedController.store(controller,
                                       std::memory_order_relaxed);
            void* root = nullptr;
            bool ok = false;
            const bool platformAbsent = platformWebViewAbsent();
            if (g_companionProbe.load(std::memory_order_relaxed) &&
                controller &&
                readAt(controller, 0xBF0, root) && root) {
                probeCompanionOwners(root);
            }
            // Companion-origin command service, created without a
            // WebviewSystem or platform WebView (the exe's own factory
            // only needs the owner locked from root+0x20+0x18).
            if (platformAbsent && controller &&
                readAt(controller, 0xBF0, root) && root &&
                !mc::companion::ensure(root)) {
                log::warn("CodeBuilder: companion serviceを初期化"
                          "できませんでした。コマンドは従来の"
                          "プレイヤーorigin経路で実行します");
            }
            // Self-hosted path: capture the final URL (the
            // navigate argument, falling back to controller
            // +0xd80) and show our WebView2 window. This runs
            // instead of holder creation on retail; the
            // original navigate below still runs and no-ops.
            if (g_selfHostedWebView.load(
                    std::memory_order_relaxed) &&
                platformAbsent) {
                std::string finalUrl;
                if (url) readGameString(url, 0, finalUrl);
                if (finalUrl.empty() && controller)
                    readGameString(controller, 0xD80, finalUrl);
                if (!finalUrl.empty()) {
                    log::info("CodeBuilder: 自前WebViewで表示します "
                              "(最終URL={})",
                              finalUrl);
                    cbwebview::show(finalUrl);
                    g_selfHostedShown.store(
                        true, std::memory_order_relaxed);
                    ok = true;
                } else {
                    log::warn("CodeBuilder: 最終URLを捕捉できない"
                              "ため自前WebViewを表示できません "
                              "(controller={:p} url={:p})",
                              controller, url);
                }
            }
            if (!ok && controller &&
                readAt(controller, 0xBF0, root) && root) {
                if (g_captureDelegate.load(
                        std::memory_order_relaxed) &&
                    !platformWebViewAbsent())
                    installCreateCapture();
                ok = ensureWebViewSystemForRoot(root);
            }
            else if (!ok)
                log::warn("CodeBuilder: navigate時にrootコントロール"
                          "(controller+0xbf0)を取得できませんでした "
                          "(controller={:p})。WebviewSystem生成を"
                          "スキップします",
                          controller);
            g_lastEnsureOk.store(ok, std::memory_order_relaxed);
            // A retry navigate (below) only runs after a
            // successful ensure, so scheduling here cannot loop:
            // the re-run sees the existing system and succeeds.
            if (!ok) scheduleWebViewRetry(controller);
            if (g_navigateHook && g_navigateHook->originalAddress())
                g_navigateHook->callOriginal<void>(controller, url);
        }

        bool installNavigateHook() {
            if (g_navigateHook) return true;
            const std::uintptr_t navigateVa = game::P().webviewNavigate;
            if (!navigateVa) {
                log::warn("CodeBuilder: このビルド ({}) ではWebviewSystem"
                          "生成は未対応です (画面は従来どおり開きます)",
                          game::P().id);
                return false;
            }
            // Prologue pin, byte-identical on 70/71 (includes
            // mov rcx,[rcx+0xbf0] -- the root load itself).
            static constexpr std::uint8_t kPrologue[] = {
                0x55, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x38,
                0x48, 0x8D, 0x6C, 0x24, 0x30, 0x48, 0xC7, 0x45,
                0x00, 0xFE, 0xFF, 0xFF, 0xFF, 0x48, 0x89, 0xD6,
                0x48, 0x89, 0xCF, 0x48, 0x8B, 0x89, 0xF0, 0x0B,
                0x00, 0x00};
            void* navigate = game::va(navigateVa);
            std::uint8_t head[sizeof(kPrologue)]{};
            if (!navigate || !mem::inMainModule(navigate) ||
                !mem::isExecutable(navigate) ||
                !mem::safeRead(navigate, head, sizeof(head)) ||
                std::memcmp(head, kPrologue, sizeof(head)) != 0) {
                log::warn("CodeBuilder: navigate関数のプロローグ検証に"
                          "失敗しました ({:p})。WebviewSystemは"
                          "生成されません",
                          navigate);
                return false;
            }
            if (!hook::initialize()) {
                log::warn("CodeBuilder: MinHookを初期化できないため"
                          "navigateフックを設置できません");
                return false;
            }
            auto* h = hook::HookRegistry::get().add(
                "CodeBuilder::webviewNavigate", navigate,
                reinterpret_cast<void*>(&detourNavigate));
            if (!h || !h->enable()) {
                log::warn("CodeBuilder: navigateフックを有効化できません");
                if (h) h->remove();
                return false;
            }
            g_navigateHook = h;
            log::info("CodeBuilder: WebView navigateフックを設置しました "
                      "(RVA {:#x}。ctor内navigate直前にrootから"
                      "WebviewSystemを生成します)",
                      rvaOf(navigate));
            return true;
        }

        void removeNavigateHook() {
            if (!g_navigateHook) return;
            g_navigateHook->remove();
            g_navigateHook = nullptr;
        }

        // One retry attempt: validate the captured controller
        // still looks like the CodeBuilder controller (the user
        // may have closed the screen meanwhile), ensure
        // WebviewSystem from its root, and on success re-run
        // navigate with the final URL at +0xd80 -- the same
        // re-run the modal-OK lambda performs in the exe, so
        // instance creation / URL load / delegate registration
        // proceed in exe order. Calling the profile address
        // goes through the detour while the permanent hook is
        // installed (ensure then sees the existing system and
        // passes through) and is the original function while
        // OFF. True when the system is present and navigate
        // was re-run.
        bool retryWebViewNow(void* controller, const char* why) {
            void* vtable = nullptr;
            void* root = nullptr;
            std::int32_t state = -1;
            std::int32_t mode = -1;
            std::uint8_t loading = 0xFF;
            std::string url;
            const bool valid =
                controller &&
                readAt(controller, 0, vtable) && vtable &&
                mem::inMainModule(vtable) &&
                readAt(controller, 0xBF0, root) && root &&
                mem::isReadable(
                    static_cast<std::uint8_t*>(controller) + 0xD80,
                    0x58) &&
                readAt(controller, 0xDA8, state) && state >= 0 &&
                state <= 6 && readAt(controller, 0xDAC, mode) &&
                mode == 2 && readAt(controller, 0xDD1, loading) &&
                loading <= 1 &&
                readGameString(controller, 0xD80, url);
            if (!valid) {
                log::warn("CodeBuilder: WebViewリトライ中止 ({}) "
                          "controller検証失敗 (controller={:p} "
                          "root={:p} da8={} mode={} dd1={})。"
                          "画面が既に閉じられた可能性があります",
                          why, controller, root, state, mode,
                          loading);
                return false;
            }
            log::info("CodeBuilder: WebViewリトライ実行 ({}) "
                      "controller={:p} root={:p} da8={} dd1={} "
                      "最終URL={}",
                      why, controller, root, state, loading, url);
            if (!ensureWebViewSystemForRoot(root)) return false;
            void* navigate = game::va(game::P().webviewNavigate);
            if (!navigate || !mem::inMainModule(navigate) ||
                !mem::isExecutable(navigate)) {
                log::warn("CodeBuilder: WebViewリトライ navigate"
                          "アドレスを検証できません ({:p})",
                          navigate);
                return false;
            }
            using NavigateFn = void(__fastcall*)(void*, void*);
            reinterpret_cast<NavigateFn>(navigate)(
                controller,
                static_cast<std::uint8_t*>(controller) + 0xD80);
            log::info("CodeBuilder: WebViewリトライ navigate再実行"
                      "完了 ({})。WebViewインスタンス生成とURL"
                      "読み込みが進むはずです",
                      why);
            return true;
        }

        // Driven from onTick (game thread, also while OFF).
        // Attempts at roughly +2/+10/+30/+90 ticks after the
        // failed navigate; a validation failure (screen closed)
        // or exhaustion stops the schedule.
        void tickWebViewRetry() {
            if (g_retryAttemptsLeft.load(std::memory_order_relaxed) <= 0)
                return;
            if (g_retryTicksLeft.fetch_sub(
                    1, std::memory_order_relaxed) > 1)
                return;
            void* controller =
                g_retryController.load(std::memory_order_relaxed);
            const int attemptsLeft = g_retryAttemptsLeft.fetch_sub(
                1, std::memory_order_relaxed) - 1;
            // Backoff before the next attempt.
            g_retryTicksLeft.store(attemptsLeft >= 3   ? 8
                                   : attemptsLeft == 2 ? 20
                                                       : 60,
                                   std::memory_order_relaxed);
            if (retryWebViewNow(controller, "tick")) {
                clearWebViewRetry();
                return;
            }
            if (attemptsLeft <= 0) {
                log::warn("CodeBuilder: WebViewリトライを4回試して"
                          "もWebviewSystemを生成できませんでした。"
                          "上のholder lock診断ログ (stage=...) が"
                          "原因特定の手がかりです");
                clearWebViewRetry();
            }
        }

    } // namespace

    CodeBuilder::CodeBuilder()
        : IModule("CodeBuilder", Category::World,
                  "通常ワールドでEducation/Code Builderのゲートを通し、"
                  "/agent・/codebuilderを使えるようにします。"
                  "/agent・/codebuilderの登録にはワールド入場前のONが"
                  "必要です(入場中にONにした場合は再入場で登録)。"
                  "permission=1の判定は残ります。"
                  "設定のOpen Code Builderで画面を直接開け、"
                  "Spawn Agentでagentを生成できます。"
                  "画面のUI定義パックはON時に自動配置されます"
                  "(初回のみゲーム再起動が必要)。"
                  "WebViewゲート有効化とWebviewSystem生成も"
                  "ON時/Open時に行います(OFFでゲート復元)。"
                  "通常版では自前WebView2ウィンドウでMakeCodeを"
                  "表示します(Escで閉じる)。"
                  "MultiAgentで1体制限を解除できますが、"
                  "操作対象は最新1体のみです。OFFで元に戻ります。") {
        // The Action buttons (and MultiAgent patch sync) must work
        // while the module itself is OFF, so onTick runs either way;
        // the gate hooks still only arm while enabled.
        setDispatchWhenDisabled(true);
        addAction("Open Code Builder",
                  [this] { pendingOpenMs_.store(nowMs()); },
                  "Code Builder画面を直接開きます "
                  "(ワールド内のみ、/codebuilderコマンド不要)");
        addAction("Spawn Agent",
                  [this] { pendingSpawnMs_.store(nowMs()); },
                  "agentを1体生成します (EntityListと同じ生成経路。"
                  "MultiAgent ON時はMaxAgentsまで)");
        addBool("SelfHostedWebView", &selfHostedWebView_,
                "通常版で自前WebView2ウィンドウにMakeCodeを表示します "
                "(既定ON。OFFで従来の空白画面)");
        addBool("CaptureDelegateExperimental", &captureDelegate_,
                "実験 (通常版では無効): delegate捕捉はholder生成"
                "経路でクラッシュしたため (2026-12-20 02:17)、"
                "通常版ではONでも何もしません (既定OFF)");
        addBool("CompanionProbe", &companionProbe_,
                "診断用: companion origin の owner 候補をログ出力し、"
                "最初のワールドでCode Builder画面を自動で開きます "
                "(既定OFF、通常運用では不要)");
        addBool("MultiAgent", &multiAgent_,
                "agentの1体制限を解除します (モジュールON時のみ有効)。"
                "操作対象は最新1体のみです");
        addInt("MaxAgents", &maxAgents_, 1, 64,
               "MultiAgent時のagent生成上限 "
               "(このワールドで生成した数のセッション内カウント。"
               "/agent createや既存のagentは数えません)");
        // MaxAgents enforcement inside commands::spawnNow, so the
        // EntityList agent click is capped too, not just the button
        // above. Only while this module and MultiAgent are ON --
        // otherwise the vanilla reuse branch already limits to one
        // and EntityList behaviour stays as shipped.
        commands::setAgentCapCheck(
            [this](std::string& refusal) {
                if (!enabled() || !multiAgent_) return true;
                const int n = spawnedAgents_.load();
                if (n < maxAgents_) return true;
                refusal = std::format(
                    "§e[Moonlit] agent の上限 ({}) に達しています "
                    "(MaxAgents設定)",
                    maxAgents_);
                log::warn("CodeBuilder: MaxAgents上限 ({}/{}) のため"
                          "agent生成を拒否しました",
                          n, maxAgents_);
                return false;
            },
            [this] {
                const int n = spawnedAgents_.fetch_add(1) + 1;
                if (enabled() && multiAgent_)
                    log::info("CodeBuilder: agent生成カウント {}/{} "
                              "(操作対象は最新1体のみ)",
                              n, maxAgents_);
            });
    }

    CodeBuilder::~CodeBuilder() {
        commands::setAgentCapCheck(nullptr, nullptr);
        removeHooks();
        restoreMultiAgent();
        if (flagsPatched_ && patchFlagsClear(false))
            log::info("CodeBuilder: 終了時にflagsクリアゲートを復元しました");
        if (screenControl_) {
            releaseSharedWeak(screenControl_);
            screenControl_ = nullptr;
        }
        // Eject must not leave the registration je NOPed behind.
        if (regPatched_ && patchRegGate(false))
            log::info("CodeBuilder: 終了時にコマンド登録ゲートを復元しました");
        if (availPatched_ && patchAvailMask(false))
            log::info("CodeBuilder: 終了時にAvailableCommandsフィルタを復元しました");
        // Eject must not leave the WebView gate swapped behind,
        // nor the navigate hook installed.
        clearWebViewRetry();
        removeWebViewNavigateHook();
        restoreWebViewGate();
        removeCreateCapture();
        // Eject: detach the companion response target first (it
        // points into this DLL while running), then tear down the
        // host window's WndProc/STA thread. Both must be gone
        // before unload.
        mc::companion::shutdown();
        cbwebview::shutdown();
    }

    void CodeBuilder::onEnable() {
        warnedUnsupported_ = false;
        // Supply the UI definition pack now (menu / inject time), so
        // the restart it needs on first install is announced before
        // the user is inside a world pressing Open.
        ensureUiPack();
        // Patch the registration je NOW, before any world entry:
        // the command registry is rebuilt on entry and /codebuilder
        // is only registered if this branch falls through then.
        // Config restore at inject reaches here before entry too
        // (bootstrap loads config before a world is entered).
        if (game::P().codebuilderRegGate) {
            regPatched_ = patchRegGate(true);
            if (regPatched_) {
                if (inWorld())
                    log::warn("CodeBuilder: ON、コマンド登録ゲートを"
                              "無効化しました。ただし現在のワールドでは"
                              "登録済みコマンドは変わらないため、"
                              "/codebuilderを使うにはワールドへ再入場して"
                              "ください (再入場時に登録されます)");
                else
                    log::info("CodeBuilder: ON、コマンド登録ゲートを"
                              "無効化しました (ワールド入場時に"
                              "/codebuilder等が登録されます)");
            } else {
                log::warn("CodeBuilder: コマンド登録ゲートのパッチに"
                          "失敗しました (バイト列不一致または書き込み"
                          "失敗)。/codebuilderは登録されない可能性が"
                          "ありますが、実行時ゲートフックは通常どおり"
                          "有効化します");
            }
        } else {
            log::info("CodeBuilder: ON (ワールド入場後にゲートを有効化)");
        }
        // Registration alone is not enough: the AvailableCommands
        // serializer drops flags&0x14 commands (codebuilder=4,
        // agent=6) from the payload, so widen its mask before
        // world entry / player join sends the list.
        if (game::P().codebuilderAvailMask) {
            availPatched_ = patchAvailMask(true);
            if (availPatched_)
                log::info("CodeBuilder: AvailableCommandsフィルタを"
                          "緩めました (mask 0x14->0x10、/codebuilder・"
                          "/agentが補完に出ます。再入場で反映)");
            else
                log::warn("CodeBuilder: AvailableCommandsフィルタの"
                          "パッチに失敗しました (バイト列不一致または"
                          "書き込み失敗)。/codebuilderは補完に出ない"
                          "可能性があります");
        }
        // Registration flags: without this, /agent (flags=6) and
        // /codebuilder (flags=4) keep the bit2 origin-kind block and
        // player-issued commands fail the permission-level check
        // even when registered and visible. Applied before world
        // entry like the other two patches; permission=1 remains.
        if (game::P().codebuilderFlagsClearGate) {
            flagsPatched_ = patchFlagsClear(true);
            if (flagsPatched_)
                log::info("CodeBuilder: 登録flagsのbits1-3クリアを"
                          "常時有効にしました (/agent・/codebuilderの"
                          "権限エラー回避。再入場で反映、"
                          "permission=1判定は残ります)");
            else
                log::warn("CodeBuilder: flagsクリアゲートのパッチに"
                          "失敗しました (バイト列不一致または書き込み"
                          "失敗)。/agent・/codebuilderは権限エラーに"
                          "なる可能性があります");
        }
        // WebView gate now (menu / inject time is fine: the
        // singleton exists from startup), plus the navigate
        // hook permanently while ON so the /codebuilder
        // command path creates WebviewSystem too. The holder
        // itself is only reachable from the controller's root
        // control inside navigate, so creation happens there,
        // not here. onTick retries once per world entry if
        // either step failed here.
        ensureWebViewGate();
        installWebViewNavigateHook();
        webviewTickPending_ = true;
        onTick();
    }

    void CodeBuilder::onDisable() {
        bool restored = false;
        if (installed_) {
            removeHooks();
            installed_ = false;
            restored = true;
        }
        if (regPatched_) {
            if (patchRegGate(false)) {
                regPatched_ = false;
                restored = true;
                log::info("CodeBuilder: コマンド登録ゲートを復元しました"
                          " (登録済みの教育コマンドは再入場時に"
                          "消えます)");
            } else {
                log::warn("CodeBuilder: コマンド登録ゲートの復元に"
                          "失敗しました");
            }
        }
        if (availPatched_) {
            if (patchAvailMask(false)) {
                availPatched_ = false;
                restored = true;
                log::info("CodeBuilder: AvailableCommandsフィルタを"
                          "復元しました");
            } else {
                log::warn("CodeBuilder: AvailableCommandsフィルタの"
                          "復元に失敗しました");
            }
        }
        if (flagsPatched_) {
            if (patchFlagsClear(false)) {
                flagsPatched_ = false;
                restored = true;
                log::info("CodeBuilder: flagsクリアゲートを復元しました");
            } else {
                log::warn("CodeBuilder: flagsクリアゲートの復元に"
                          "失敗しました");
            }
        }
        if (navigateHookPermanent_) restored = true;
        clearWebViewRetry();
        removeWebViewNavigateHook();
        removeCreateCapture();
        cbwebview::hide();
        if (webviewGateSwapped_) restored = true;
        restoreWebViewGate();
        webviewTickPending_ = false;
        if (reusePatched_ || createReusePatched_) restored = true;
        restoreMultiAgent();
        if (restored)
            log::info("CodeBuilder: OFF (ゲートを元に戻しました)");
        else
            log::info("CodeBuilder: OFF");
    }

    void CodeBuilder::onTick() {
        // Settings sync first: the navigate detour (fired from
        // openScreenNow below) reads these atomics.
        g_selfHostedWebView.store(selfHostedWebView_,
                                  std::memory_order_relaxed);
        g_captureDelegate.store(captureDelegate_,
                                std::memory_order_relaxed);
        g_companionProbe.store(companionProbe_,
                               std::memory_order_relaxed);
        // Queued Action buttons first: they work while the module
        // is OFF too (dispatchWhenDisabled), on this game thread.
        if (consumePending(pendingOpenMs_, "Open Code Builder") ||
            consumePending(g_pendingOpenMs, "Open Code Builder (bind)"))
            openScreenNow();
        if (consumePending(pendingSpawnMs_, "Spawn Agent"))
            spawnAgentNow();
        if (companionProbe_ && !companionProbeOpened_ &&
            enabled() && inWorld()) {
            companionProbeOpened_ = true;
            log::info("CodeBuilder: CompanionProbe によりCode "
                      "Builder画面を自動で開きます");
            openScreenNow();
        }
        // Temporary end-to-end probe: submit through the companion
        // service after the screen/service are up. Exercises the same
        // payload handler the MakeCode commandRequest path uses.
        if (companionProbe_ && enabled() && inWorld() &&
            mc::companion::ready()) {
            const std::int64_t now =
                static_cast<std::int64_t>(GetTickCount64());
            if (companionDebugStage_ == 0) {
                companionDebugStage_ = 1;
                companionDebugNextMs_ = now + 5000;
            } else if (companionDebugStage_ == 1 &&
                       now >= companionDebugNextMs_) {
                // MakeCode protocol 2.X sends agent blocks as
                // header.messagePurpose="action:agent" with
                // body.commandLine. Exercise that exact envelope
                // against the purpose dispatcher without involving
                // the page, then keep the log for comparison with
                // the native response shape.
                const std::string actionPayload =
                    "{\"header\":{\"version\":1,"
                    "\"requestId\":\"action-probe-1\","
                    "\"messagePurpose\":\"action:agent\","
                    "\"messageType\":\"commandRequest\"},"
                    "\"body\":{\"commandLine\":"
                    "\"agent move forward\",\"version\":1}}";
                std::string err;
                const bool ok =
                    mc::companion::submitPayload(actionPayload, err);
                log::info("CodeBuilder: companion action:agent probe "
                          "'agent move forward' -> {} requestId="
                          "action-probe-1{}",
                          ok ? "submitted" : "FAILED",
                          ok ? std::string{}
                             : " (" + err + ")");
                companionDebugStage_ = 2;
                companionDebugNextMs_ = now + 3000;
            } else if (companionDebugStage_ == 2 &&
                       now >= companionDebugNextMs_) {
                // Valid argument forms for the two control commands
                // that previously failed only because our probe
                // omitted the direction argument.
                std::string err;
                const bool ok = mc::companion::submitCommandLine(
                    "companion-probe-2",
                    "/agent interact forward", err);
                log::info("CodeBuilder: companion probe command "
                          "'/agent interact forward' -> {} "
                          "requestId=companion-probe-2{}",
                          ok ? "submitted" : "FAILED",
                          ok ? std::string{}
                             : " (" + err + ")");
                companionDebugStage_ = 3;
                companionDebugNextMs_ = now + 1500;
            } else if (companionDebugStage_ == 3 &&
                       now >= companionDebugNextMs_) {
                std::string err;
                const bool ok = mc::companion::submitCommandLine(
                    "companion-probe-3",
                    "/agent destroy forward", err);
                log::info("CodeBuilder: companion probe command "
                          "'/agent destroy forward' -> {} "
                          "requestId=companion-probe-3{}",
                          ok ? "submitted" : "FAILED",
                          ok ? std::string{}
                             : " (" + err + ")");
                companionDebugStage_ = 4;
            }
        }
        // Post-push WebviewSystem retry owed by a failed ensure
        // inside navigate (also while OFF: the Open button and
        // its temporary hook work then, and the retry navigate
        // call needs no hook).
        tickWebViewRetry();
        // Self-hosted WebView: settings sync (the detour reads
        // the atomics), IPC queue drain on this game thread,
        // and hide when the game screen we opened is gone
        // (Esc in game, world change). The /codebuilder path
        // has no retained screen reference; Esc/dismiss in
        // the WebView window itself covers that case.
        if (!captureDelegate_) removeCreateCapture();
        cbwebview::tick();
        if (cbwebview::visible() && screenControl_ &&
            validControlBlock(screenControl_) &&
            refCountAt(screenControl_, 8).load() == 0) {
            log::info("CodeBuilder: 画面が閉じたため自前WebViewを"
                      "非表示にします");
            cbwebview::hide();
        }
        // MultiAgent patches follow (enabled && multiAgent_) every
        // tick, so toggling the setting applies the same frame.
        syncMultiAgent();

        // Resolved every tick (also while OFF) so lastGateObj_
        // always tracks the current world for the count reset
        // below; localPlayer() is a per-frame call by design.
        void* slots[3]{};
        void* obj = resolveGateObject(slots);
        // Session agent count is per world: a different (or gone)
        // gate object means the count no longer describes this
        // world. Agents already present are never counted -- there
        // is no owner-aware live enumeration to count from.
        if (obj != lastGateObj_) {
            const int n = spawnedAgents_.exchange(0);
            if (n > 0)
                log::info("CodeBuilder: ワールドが変わったためagent生成"
                          "カウントをリセットしました ({} -> 0)",
                          n);
            lastGateObj_ = obj;
            if (obj) webviewTickPending_ = true;
        }

        // WebView ensure owed since ON / world entry: gate +
        // navigate hook (both also attempted in onEnable; this
        // is the once-per-world retry). WebviewSystem creation
        // itself happens inside the navigate detour, from the
        // controller's root control -- there is no holder to
        // resolve from the game object here.
        if (enabled() && webviewTickPending_) {
            webviewTickPending_ = false;
            ensureWebViewGate();
            installWebViewNavigateHook();
        }

        if (!enabled()) return;
        // Only retail builds with pinned agent gates have the verified
        // Level+0x90 layout. Education needs no bypass; Preview is
        // unpinned. Stay inert there instead of guessing.
        if (!game::P().agentGate1 || !game::P().agentGate2) {
            if (!warnedUnsupported_) {
                warnedUnsupported_ = true;
                log::warn("CodeBuilder: このビルドは未対応のため無効です "
                          "(Educationは素で有効、Previewは未特定)");
            }
            return;
        }

        if (!obj) return;  // menu / loading: retry next tick

        if (installed_) {
            // Same slot functions (same class): just follow the new
            // world object. Different functions mean a different
            // class -- reinstall below.
            if (slots[0] == g_targets[0] && slots[1] == g_targets[1] &&
                slots[2] == g_targets[2]) {
                if (g_obj.load(std::memory_order_relaxed) != obj) {
                    g_obj.store(obj, std::memory_order_relaxed);
                    log::info("CodeBuilder: ゲート対象を新しいワールドへ"
                              "切り替えました (obj={:p})",
                              obj);
                }
                return;
            }
            removeHooks();
            installed_ = false;
        }

        if (!hook::initialize()) {
            if (!warnedUnsupported_) {
                warnedUnsupported_ = true;
                log::warn("CodeBuilder: MinHookを初期化できません");
            }
            return;
        }
        void* detours[3] = {
            reinterpret_cast<void*>(&detourGate<0>),
            reinterpret_cast<void*>(&detourGate<1>),
            reinterpret_cast<void*>(&detourGate<2>),
        };
        const char* names[3] = {"CodeBuilder::gate20",
                                "CodeBuilder::gate30",
                                "CodeBuilder::gate48"};
        // Capture the object BEFORE enabling so no call can slip
        // through with a stale/null target.
        g_obj.store(obj, std::memory_order_relaxed);
        for (int i = 0; i < 3; ++i) {
            // Two slots may share one leaf function; hook it once and
            // let both detour slots point at the same hook record is
            // not possible (the detour index differs), so a shared
            // target is hooked only under its first index and the
            // duplicate is skipped -- the first detour already
            // answers true for this object.
            bool duplicate = false;
            for (int j = 0; j < i; ++j)
                if (slots[j] == slots[i]) duplicate = true;
            if (duplicate) {
                g_targets[i] = slots[i];
                continue;
            }
            auto* h = hook::HookRegistry::get().add(names[i], slots[i],
                                                    detours[i]);
            if (!h || !h->enable()) {
                log::warn("CodeBuilder: ゲートフック{}を有効化できません",
                          names[i]);
                removeHooks();
                return;
            }
            g_hooks[i] = h;
            g_targets[i] = slots[i];
        }
        installed_ = true;
        log::info("CodeBuilder: ゲートを有効化しました "
                  "(obj={:p} slot20={:#x} slot30={:#x} slot48={:#x})",
                  obj, rvaOf(slots[0]), rvaOf(slots[1]), rvaOf(slots[2]));
    }

    void CodeBuilder::openScreenNow() {
        const std::uintptr_t openerVa = game::P().codebuilderOpenScreen;
        if (!openerVa) {
            log::warn("CodeBuilder: このビルド ({}) ではCode Builder画面の"
                      "直接オープンは未対応です",
                      game::P().id);
            return;
        }
        // Double-open guard: the retained weak reference tells us
        // whether the last screen is still alive. A press while it
        // is only warns; pressing again within 5s forces a fresh
        // open (in case the game keeps a closed screen alive).
        bool forcedOpen = false;
        if (screenControl_) {
            if (validControlBlock(screenControl_) &&
                refCountAt(screenControl_, 8).load() > 0) {
                const std::int64_t now = nowMs();
                if (now - screenWarnMs_ > 5000) {
                    screenWarnMs_ = now;
                    log::warn("CodeBuilder: Code Builder画面は既に開いて"
                              "いる可能性があります。もう一度押すと"
                              "強制的に開き直します");
                    return;
                }
                forcedOpen = true;
                log::warn("CodeBuilder: Code Builder画面を強制的に"
                          "開き直します");
            }
            releaseSharedWeak(screenControl_);
            screenControl_ = nullptr;
            screenWarnMs_ = 0;
        }

        // The button works while the module is OFF, so supply the UI
        // pack here too (no-op once installed). If it was just
        // written, the definition is not loaded yet and the null-root
        // guard below will warn that a restart is required.
        ensureUiPack();

        void* player = instance::localPlayer();
        if (!player) {
            log::warn("CodeBuilder: ワールド外のためCode Builder画面を"
                      "開けません (ワールド内で押してください)");
            return;
        }
        // game = vcall(*(LocalPlayer+0xdb0), vtable+0x648), exactly
        // as both exe call sites derive it (70/71 identical).
        void* obj = nullptr;
        void* vtable = nullptr;
        void* getGame = nullptr;
        if (!readAt(player, 0xDB0, obj) || !obj ||
            !readAt(obj, 0, vtable) || !vtable ||
            !mem::inMainModule(vtable) ||
            !readAt(vtable, 0x648, getGame) || !getGame ||
            !mem::inMainModule(getGame) || !mem::isExecutable(getGame)) {
            log::warn("CodeBuilder: ゲームオブジェクト取得経路を検証"
                      "できません (obj={:p})",
                      obj);
            return;
        }
        using GetGameFn = void*(__fastcall*)(void*);
        void* gameObj = reinterpret_cast<GetGameFn>(getGame)(obj);
        // The opener dereferences [game+0x150] and vcalls +0x40 on
        // it; prove that much before handing the pointer over.
        void* inner = nullptr;
        void* innerVtable = nullptr;
        void* innerFn = nullptr;
        if (!gameObj || !readAt(gameObj, 0x150, inner) || !inner ||
            !readAt(inner, 0, innerVtable) || !innerVtable ||
            !mem::inMainModule(innerVtable) ||
            !readAt(innerVtable, 0x40, innerFn) || !innerFn ||
            !mem::inMainModule(innerFn) || !mem::isExecutable(innerFn)) {
            log::warn("CodeBuilder: ゲームオブジェクトを検証できません "
                      "(game={:p})",
                      gameObj);
            return;
        }
        // Prologue pin (byte-identical on 70/71): a mismatch means
        // the profile address is wrong for this binary -- refuse.
        static constexpr std::uint8_t kPrologue[] = {
            0x55, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x68,
            0x48, 0x8D, 0x6C, 0x24, 0x60, 0x48, 0xC7, 0x45,
            0x00, 0xFE, 0xFF, 0xFF, 0xFF, 0x48, 0x89, 0xD6,
            0x48, 0x89, 0xCF, 0x44, 0x89, 0x45, 0xFC};
        void* opener = game::va(openerVa);
        std::uint8_t head[sizeof(kPrologue)]{};
        if (!opener || !mem::inMainModule(opener) ||
            !mem::isExecutable(opener) ||
            !mem::safeRead(opener, head, sizeof(head)) ||
            std::memcmp(head, kPrologue, sizeof(head)) != 0) {
            log::warn("CodeBuilder: 画面openerのプロローグ検証に失敗"
                      "しました ({:p})",
                      opener);
            return;
        }
        // WebView enablement BEFORE the opener: gate swap, and
        // the navigate hook so the controller ctor's navigate
        // creates WebviewSystem from its root control before
        // the original navigate runs (the renderer also checks
        // the singleton gate every frame). This runs even
        // while the module is OFF (the button works then),
        // installing the hook only around this open; a failure
        // only warns and the screen still opens as before. The
        // gate stays swapped until the module is toggled OFF
        // or the DLL ejects -- restoring it right after the
        // push would blank the renderer.
        ensureWebViewGate();
        g_capturedController.store(nullptr,
                                   std::memory_order_relaxed);
        g_lastEnsureOk.store(false, std::memory_order_relaxed);
        // ScreenController acquisition. The opener only *creates*
        // the screen; it does not push it onto the screen stack.
        // The exe's real display path (71 fn 0x35d4cc0 / 70 fn
        // 0x35af800, offsets identical) obtains a
        // Bedrock::NonOwnerPointer<ScreenController> from
        // vcall(*(LocalPlayer+0xdb0), vtable+0x660), checks
        // hasScreen("code_screen") via controller vtable+0x1f8,
        // calls the opener, then pushScreen via controller
        // vtable+0xc8(&screen, 0) -- ownership of the shared_ptr
        // moves into the stack, so the caller must not release it
        // afterwards. The /codebuilder execute caller (71
        // 0x1c48da0) skips the push and only creates/releases,
        // which is why mimicking it left the screen invisible
        // (real-hardware report 2026-12-20: screen created and
        // alive, never shown). The NonOwnerPointer ctrl is one
        // strong reference and is released after the push.
        void* getController = nullptr;
        if (!readAt(vtable, 0x660, getController) || !getController ||
            !mem::inMainModule(getController) ||
            !mem::isExecutable(getController)) {
            log::warn("CodeBuilder: ScreenController取得経路を検証"
                      "できません (obj={:p})",
                      obj);
            return;
        }
        struct NonOwnerPtr {
            const bool* alive;
            void*       ctrl;
            void*       ptr;
        };
        NonOwnerPtr controller{nullptr, nullptr, nullptr};
        using GetControllerFn = void*(__fastcall*)(void*, void*);
        reinterpret_cast<GetControllerFn>(getController)(obj,
                                                         &controller);
        auto releaseController = [&controller] {
            releaseSharedStrong(controller.ctrl);
            controller.ctrl = nullptr;
        };
        bool controllerAlive = false;
        if (controller.alive &&
            mem::isReadable(controller.alive, sizeof(bool)))
            controllerAlive = *controller.alive;
        void* controllerVtable = nullptr;
        void* hasScreenFn = nullptr;
        void* pushScreenFn = nullptr;
        if (!controllerAlive || !controller.ptr ||
            !readAt(controller.ptr, 0, controllerVtable) ||
            !controllerVtable ||
            !mem::inMainModule(controllerVtable) ||
            !readAt(controllerVtable, 0x1F8, hasScreenFn) ||
            !hasScreenFn || !mem::inMainModule(hasScreenFn) ||
            !mem::isExecutable(hasScreenFn) ||
            !readAt(controllerVtable, 0xC8, pushScreenFn) ||
            !pushScreenFn || !mem::inMainModule(pushScreenFn) ||
            !mem::isExecutable(pushScreenFn)) {
            log::warn("CodeBuilder: ScreenControllerを検証できません "
                      "(controller={:p} alive={})",
                      controller.ptr, controllerAlive);
            releaseController();
            return;
        }
        if (!forcedOpen) {
            struct StrView {
                const char* p;
                std::size_t n;
            };
            const StrView screenName{"code_screen", 11};
            using HasScreenFn = bool(__fastcall*)(void*, const void*);
            if (reinterpret_cast<HasScreenFn>(hasScreenFn)(
                    controller.ptr, &screenName)) {
                log::warn("CodeBuilder: Code Builder画面は既に表示中"
                          "のため開き直しません");
                releaseController();
                return;
            }
        }
        // Install the null-root guard before calling the opener;
        // without it a missing UI definition crashes the game, so
        // a guard failure refuses the open entirely.
        const std::uintptr_t layoutVa =
            game::P().codebuilderScreenLayout;
        static constexpr std::uint8_t kLayoutPrologue[] = {
            0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41,
            0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xD8,
            0x00, 0x00, 0x00, 0x48, 0x8D, 0xAC, 0x24, 0x80,
            0x00, 0x00, 0x00, 0x48, 0xC7};
        void* layout = layoutVa ? game::va(layoutVa) : nullptr;
        std::uint8_t layoutHead[sizeof(kLayoutPrologue)]{};
        if (!layout || !mem::inMainModule(layout) ||
            !mem::isExecutable(layout) ||
            !mem::safeRead(layout, layoutHead, sizeof(layoutHead)) ||
            std::memcmp(layoutHead, kLayoutPrologue,
                        sizeof(layoutHead)) != 0) {
            log::warn("CodeBuilder: 画面レイアウト関数の検証に失敗"
                      "したため開くのを中止しました ({:p})",
                      layout);
            releaseController();
            return;
        }
        g_layoutNullRoot.store(false, std::memory_order_relaxed);
        auto* guard = hook::HookRegistry::get().add(
            "CodeBuilder::screenLayoutGuard", layout,
            reinterpret_cast<void*>(&detourScreenLayout));
        if (!guard || !guard->enable()) {
            log::warn("CodeBuilder: nullガードを有効化できないため"
                      "開くのを中止しました");
            if (guard) guard->remove();
            releaseController();
            return;
        }
        g_layoutHook = guard;
        // Temporary navigate hook for the OFF case, installed
        // only around the opener call itself so no early
        // return above can leak it. While ON the permanent
        // hook from onEnable is already in place.
        const bool temporaryNavigateHook = !navigateHookPermanent_;
        if (temporaryNavigateHook && !installNavigateHook())
            log::warn("CodeBuilder: navigateフックを設置できないため"
                      "WebviewSystemが生成されず、画面の中身が"
                      "見えない可能性があります (既に生成済みなら"
                      "表示されます)");
        using OpenFn = void*(__fastcall*)(void*, void**, int);
        void* out[2] = {nullptr, nullptr};  // shared_ptr<Screen>
        reinterpret_cast<OpenFn>(opener)(gameObj, out, 2);
        g_layoutHook = nullptr;
        guard->remove();
        if (temporaryNavigateHook) removeNavigateHook();
        if (g_layoutNullRoot.load(std::memory_order_relaxed)) {
            if (cbpack::installedThisSession()) {
                log::warn("CodeBuilder: code.code_screen のUI定義が"
                          "まだ読み込まれていないため画面の中身を"
                          "生成できませんでした。UIパックは配置済み"
                          "ですが適用は次回起動時です。ゲームを"
                          "再起動してから開いてください。"
                          "クラッシュは回避しました");
                ui::toast("Code Builder UIパックは配置済みです。"
                          "ゲームを再起動してから開いてください",
                          9000);
            } else {
                log::warn("CodeBuilder: code.code_screen のUI定義が"
                          "無いため画面の中身を生成できませんでした "
                          "(UIパック配置済みのはずが未適用か、"
                          "パックが拒否されています。設定の"
                          "グローバルリソースパックを確認して"
                          "ください)。クラッシュは回避しました");
            }
        }
        void* screen = out[0];
        void* control = out[1];
        if (!screen || !control) {
            log::warn("CodeBuilder: Code Builder画面の生成が空を返し"
                      "ました (screen={:p} control={:p})",
                      screen, control);
            releaseSharedStrong(control);
            releaseController();
            return;
        }
        if (g_layoutNullRoot.load(std::memory_order_relaxed)) {
            // No UI definition: do not push the empty screen.
            releaseSharedStrong(control);
            releaseController();
            return;
        }
        // Retain a weak reference for the double-open guard. The
        // strong reference is NOT released here: pushScreen below
        // takes ownership of it (move), exactly like the exe's
        // display path.
        if (validControlBlock(control)) {
            refCountAt(control, 12).fetch_add(1);
            screenControl_ = control;
        }
        // Close our own UI first so it cannot sit above the Code
        // Builder screen (or swallow the Esc that closes it).
        if (auto* gui = ClickGui::instance(); gui && gui->isOpen())
            gui->setEnabled(false);
        if (SettingsWindow::instance().isOpen())
            SettingsWindow::instance().setOpen(false);
        using PushScreenFn = void(__fastcall*)(void*, void**, int);
        reinterpret_cast<PushScreenFn>(pushScreenFn)(controller.ptr,
                                                     out, 0);
        out[0] = nullptr;
        out[1] = nullptr;
        releaseController();
        log::info("CodeBuilder: Code Builder画面を開きました "
                  "(screen={:p} control={:p} controller={:p})",
                  screen, control, controller.ptr);
        // The ctor-time navigate may have failed to lock the
        // holder before the screen was pushed (2026-12-20
        // 01:11 real hardware). Retry once immediately now
        // that the push/activation has happened; the tick
        // schedule armed by the detour covers the rest.
        if (!g_lastEnsureOk.load(std::memory_order_relaxed)) {
            void* captured = g_capturedController.load(
                std::memory_order_relaxed);
            if (captured &&
                retryWebViewNow(captured, "push直後"))
                clearWebViewRetry();
        }
        logScreenDiagnostics(screen);
    }

    void CodeBuilder::spawnAgentNow() {
        if (!instance::localPlayer()) {
            log::warn("CodeBuilder: ワールド外のためagentを生成できません "
                      "(ワールド内で押してください)");
            return;
        }
        // Same path as the EntityList agent click: spawnNow NOPs the
        // two education gate branches for the call, so this works
        // with the module OFF as well. The MaxAgents cap is checked
        // inside spawnNow (setAgentCapCheck).
        log::info("CodeBuilder: agent生成をキューしました "
                  "(MultiAgent={} カウント={}/{})",
                  (enabled() && multiAgent_) ? "ON" : "OFF",
                  spawnedAgents_.load(), maxAgents_);
        commands::enqueueSummon("minecraft:agent");
    }


    bool CodeBuilder::ensureWebViewGate() {
        if (!game::P().webviewGateSingleton ||
            !game::P().webviewGateTrueStub) {
            log::warn("CodeBuilder: このビルド ({}) ではWebView有効化は"
                      "未対応です (画面は従来どおり開きます)",
                      game::P().id);
            return false;
        }
        void* obj = nullptr;
        void* slot = nullptr;
        void* currentFn = nullptr;
        if (!resolveGateSingleton(obj, slot, currentFn)) {
            log::warn("CodeBuilder: WebViewゲートの単一オブジェクトを"
                      "検証できませんでした (画面は従来どおり開きますが、"
                      "中身は見えない可能性があります)");
            return false;
        }
        void* trueStub = game::va(game::P().webviewGateTrueStub);
        static constexpr std::uint8_t kTrueStub[] = {0xB8, 0x01, 0x00,
                                                     0x00, 0x00, 0xC3};
        static constexpr std::uint8_t kFalseStub[] = {0x31, 0xC0, 0xC3};
        if (!trueStub || !mem::inMainModule(trueStub) ||
            !stubBytesMatch(trueStub, kTrueStub, sizeof(kTrueStub))) {
            log::warn("CodeBuilder: return-trueスタブを検証できません"
                      "でした ({:p})。WebViewゲートは変更しません",
                      trueStub);
            return false;
        }
        // Diagnostic + already-true check: call the current gate
        // exactly as the exe does. Already true (Education-like
        // build, or our own earlier swap) is left untouched.
        using GateFn = bool(__fastcall*)(void*);
        const bool before =
            reinterpret_cast<GateFn>(currentFn)(obj);
        log::info("CodeBuilder: WebView診断 ゲート現在値={} "
                  "(fn RVA {:#x} obj={:p} slot={:p})",
                  before, rvaOf(currentFn), obj, slot);
        if (before) return true;
        if (!stubBytesMatch(currentFn, kFalseStub,
                            sizeof(kFalseStub))) {
            log::warn("CodeBuilder: WebViewゲートがfalseですが既知の"
                      "falseスタブではないため差し替えません "
                      "(fn RVA {:#x})",
                      rvaOf(currentFn));
            return false;
        }
        // The vtable lives in .rdata; patchBytes makes it
        // writable for the 8-byte slot write and restores the
        // protection. The replacement is the exe's own
        // return-true stub (a CFG-valid indirect-call target),
        // never a DLL function.
        if (!hook::patchBytes(slot, &trueStub, sizeof(trueStub))) {
            log::warn("CodeBuilder: WebViewゲートスロットの書き換えに"
                      "失敗しました (slot={:p})",
                      slot);
            return false;
        }
        void* after = nullptr;
        if (!readAt(slot, 0, after) || after != trueStub ||
            !reinterpret_cast<GateFn>(after)(obj)) {
            log::warn("CodeBuilder: WebViewゲート差し替え後の検証に"
                      "失敗しました (slot={:p} after={:p})",
                      slot, after);
            // Best effort: put the original back.
            hook::patchBytes(slot, &currentFn, sizeof(currentFn));
            return false;
        }
        webviewGateSlot_ = slot;
        webviewGateOriginal_ = currentFn;
        webviewGateSwapped_ = true;
        log::info("CodeBuilder: WebViewゲートを有効化しました "
                  "(vtable+0x9b0: falseスタブ RVA {:#x} -> "
                  "return-trueスタブ RVA {:#x}。OFF/ejectで復元)",
                  rvaOf(currentFn), rvaOf(trueStub));
        return true;
    }

    void CodeBuilder::restoreWebViewGate() {
        if (!webviewGateSwapped_) return;
        void* slot = webviewGateSlot_;
        void* original = webviewGateOriginal_;
        webviewGateSwapped_ = false;
        webviewGateSlot_ = nullptr;
        webviewGateOriginal_ = nullptr;
        void* trueStub = game::va(game::P().webviewGateTrueStub);
        void* current = nullptr;
        if (!slot || !original || !mem::inMainModule(slot) ||
            !readAt(slot, 0, current)) {
            log::warn("CodeBuilder: WebViewゲートの復元先を検証できない"
                      "ため復元を諦めました (slot={:p})",
                      slot);
            return;
        }
        if (current != trueStub) {
            log::warn("CodeBuilder: WebViewゲートスロットが想定と異なる"
                      "ため復元しません (slot={:p} current={:p})",
                      slot, current);
            return;
        }
        if (!hook::patchBytes(slot, &original, sizeof(original))) {
            log::warn("CodeBuilder: WebViewゲートの復元に失敗しました "
                      "(slot={:p})",
                      slot);
            return;
        }
        log::info("CodeBuilder: WebViewゲートを復元しました "
                  "(vtable+0x9b0 -> falseスタブ RVA {:#x}。"
                  "生成済みWebviewSystemはゲーム所有のため残します)",
                  rvaOf(original));
    }

    bool CodeBuilder::installWebViewNavigateHook() {
        if (navigateHookPermanent_) return true;
        if (!installNavigateHook()) return false;
        navigateHookPermanent_ = true;
        return true;
    }

    void CodeBuilder::removeWebViewNavigateHook() {
        navigateHookPermanent_ = false;
        removeNavigateHook();
    }

    void CodeBuilder::logScreenDiagnostics(void* screen) {
        // The controller comes from the navigate detour's
        // capture, not from the screen object: screen+0x10
        // measured 0x100000001 on real hardware (2026-12-20),
        // a shared_ptr refcount pair (uses=1, weaks=1), not a
        // controller pointer. Validate every field before
        // logging (mode is the 2 we passed, state in range,
        // final URL a sane printable string, root present).
        void* controller =
            g_capturedController.load(std::memory_order_relaxed);
        void* root = nullptr;
        std::int32_t state = -1;
        std::int32_t mode = -1;
        std::uint8_t loading = 0xFF;
        std::string url;
        const bool ok =
            controller &&
            readAt(controller, 0xBF0, root) && root &&
            mem::isReadable(
                static_cast<std::uint8_t*>(controller) + 0xD80,
                0x58) &&
            readAt(controller, 0xDA8, state) && state >= 0 &&
            state <= 6 && readAt(controller, 0xDAC, mode) &&
            mode == 2 && readAt(controller, 0xDD1, loading) &&
            loading <= 1 &&
            readGameString(controller, 0xD80, url);
        if (!ok) {
            log::info("CodeBuilder: WebView診断 コントローラ状態を"
                      "取得できませんでした (screen={:p} "
                      "navigate捕捉controller={:p} root={:p} "
                      "の検証失敗)",
                      screen, controller, root);
            return;
        }
        log::info("CodeBuilder: WebView診断 controller={:p} "
                  "root={:p} 状態+0xda8={} ローディング+0xdd1={} "
                  "最終URL={} (#show_webviewは da8==0 && dd1==0 "
                  "でtrue)",
                  controller, root, state, loading, url);
        if (state == 2)
            log::warn("CodeBuilder: コントローラ状態 da8=2 "
                      "(メモリ警告モーダル) のためWebViewは隠れて"
                      "います。モーダルのOKで da8=0 に戻ります。"
                      "options code_screen_memory_warning_shown "
                      "未登録が原因の可能性があります");
    }

    void CodeBuilder::syncMultiAgent() {
        const bool desired = enabled() && multiAgent_;
        if (desired && reusePatched_ && createReusePatched_) return;
        if (!desired && !reusePatched_ && !createReusePatched_) return;
        // A failed sync is retried only after the desired state
        // flips, so a byte mismatch cannot spam every tick.
        if (multiSyncAttempted_ == (desired ? 1 : 0)) return;
        multiSyncAttempted_ = desired ? 1 : 0;

        if (desired) {
            if (!game::P().agentReuseGate ||
                !game::P().agentCreateReuseGate) {
                log::warn("CodeBuilder: このビルド ({}) ではMultiAgentは"
                          "未対応です",
                          game::P().id);
                return;
            }
            reusePatched_ = patchAgentReuse(true);
            createReusePatched_ = patchAgentCreateReuse(true);
            if (reusePatched_ && createReusePatched_) {
                log::info("CodeBuilder: MultiAgent有効化 "
                          "(既存agent再利用分岐を無効化、上限{}体。"
                          "操作対象は最新1体のみ)",
                          maxAgents_);
            } else {
                log::warn("CodeBuilder: MultiAgentパッチに一部失敗しました "
                          "(生成本体={} /agent create={})。"
                          "MultiAgentをOFF→ONで再試行します",
                          reusePatched_, createReusePatched_);
            }
        } else {
            restoreMultiAgent();
            // restoreMultiAgent resets the latch; record that this
            // desired state was handled so sync stays quiet.
            multiSyncAttempted_ = 0;
        }
    }

    void CodeBuilder::restoreMultiAgent() {
        bool restored = false;
        if (reusePatched_) {
            if (patchAgentReuse(false)) {
                reusePatched_ = false;
                restored = true;
            } else {
                log::warn("CodeBuilder: agent再利用分岐 (生成本体) の"
                          "復元に失敗しました");
            }
        }
        if (createReusePatched_) {
            if (patchAgentCreateReuse(false)) {
                createReusePatched_ = false;
                restored = true;
            } else {
                log::warn("CodeBuilder: agent再利用分岐 (/agent create) の"
                          "復元に失敗しました");
            }
        }
        if (restored)
            log::info("CodeBuilder: MultiAgent無効化 "
                      "(1体制限を復元しました)");
        multiSyncAttempted_ = -1;
    }

    void requestCodeBuilderOpen() {
        g_pendingOpenMs.store(nowMs());
    }

} // namespace mc::modules
