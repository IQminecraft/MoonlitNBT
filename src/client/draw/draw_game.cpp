//
// Moonlit Client - DrawUtils backend on the game's own UI renderer
// ---------------------------------------------------------------
// Derived from the PUBLIC MinecraftUIRenderContext class layout (LeviLamina
// headers, v26.x) and verified against 1.26.70.03:
//
//   MinecraftUIRenderContext
//     +0x00 vtable
//     +0x08 IClientInstance&
//     +0x10 ScreenContext&
//     +0x80 std::vector<TextItem> mTextToDraw   (+0x80 begin, +0x88 end,
//                                               +0x90 capacity, stride 0x68)
//     +0xE8 Font* (validity-checked by drawDebugText)
//     +0xF8 container of 16-byte font entries (element[0] = Font*)
//     +0x100 fallback font entry used when the index is out of range
//     +0x110 font index used by drawDebugText
//
// TextItem (0x68 bytes): +0x00 Font*, +0x08 RectangleArea(x0,x1,y0,y1),
// +0x18 MSVC std::string (32 bytes) with its variant byte at +0x38 (0 =
// std::string, i.e. OWNS and frees the buffer), +0x40 colour, +0x50 alignment,
// +0x54 TextMeasureData, +0x5C caret position, +0x60 flags.
//
// TWO FACTS THAT THE OLD VERSION GOT WRONG, both read off the disassembly of
// slot 4 (`MinecraftUIRenderContext::drawDebugText`, RVA 0x61F33A0):
//
//   1. THE GAME MOVES THE STRING IN. Words at 0x61F3492..0x61F34A3 copy our
//      std::string's 32 bytes into the queued TextItem and then RESET our
//      string to empty (capacity 15, size 0, SSO byte 0). So the queue takes
//      ownership of a heap buffer; it does not copy the characters. The
//      variant byte it writes is 0, which is `std::string` (owns + frees).
//      => a longer string MUST be allocated with the GAME's allocator, and the
//      capacity field must be `size` so the game's sized delete matches. That
//      is exactly what tagbuild::gameAllocate() exists for.
//   2. THE FONT COMES FROM ctx+0xF8[index] (or the ctx+0x100 fallback entry),
//      not from ctx+0xE8 -- 0xE8 is only dereferenced for a validity check.
//      Writing the real font into ctx+0x100 and an out-of-range index into
//      ctx+0x110 therefore selects it, which is what appendText does.
//
// RECTANGLES are filled through the ctx vtable slot 16
// (`fillRectangle`, RVA 0x61F9F20, unique signature):
//     fillRectangle(void* this, RectangleArea const* rdx, mce::Color const* r8,
//                   float alpha xmm3)
// The colour is read as 16 bytes {r,g,b,a} but the alpha it paints with is the
// xmm3 argument, so both are supplied. The tessellator primitive it calls
// (RVA 0x1C3E980) has no unique signature and is never called directly.
//
#include "draw.hpp"

#include "../../core/heap.hpp"
#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../../core/perf.hpp"
#include "../flags.hpp"
#include "../game.hpp"
#include "../gamechat.hpp"   // GuiData metrics
#include "../instance.hpp"   // menu GuiData (metrics only)
#include "../sig.hpp"        // item icon: drawItemWrapper / itemStackCtorItem
#include "../tagbuild.hpp"   // gameAllocate: the GAME's allocator
#include "text_fit.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <new>
#include <string>
#include <unordered_map>

namespace mc::draw::backend {
    namespace {

        struct RectArea {
            float x0;
            float x1;
            float y0;
            float y1;
        };
        static_assert(sizeof(RectArea) == 16);

        struct Color4 {
            float r;
            float g;
            float b;
            float a;
        };
        static_assert(sizeof(Color4) == 16);

        // Largest known TextItem (retail 0x68, Education 0x60). The actual
        // stride is read from the active profile at runtime.
        constexpr std::size_t kMaxTextItemSize = 0x68;

        // MSVC std::string (x64): 16-byte SSO buffer, size +0x10, capacity +0x18.
        struct MsvcString {
            char          buf[16];
            std::uint64_t size;
            std::uint64_t capacity;
        };
        static_assert(sizeof(MsvcString) == 32);

        struct TextMeasureData {
            float fontSize{9.0f};
            float linePadding{0.0f};
            bool  renderShadow{false};
            bool  showColorSymbol{false};
            bool  hideHyphen{false};
            int   alignment{0};
        };

        struct CaretMeasureData {
            int  position{0};
            bool shouldRender{false};
        };

        // A queued string is handed to the game, which MOVES it into its own
        // TextItem. Anything that does not fit in the SSO buffer must therefore
        // come from the game's allocator: the TextItem destructor frees it with
        // the game's sized delete, and a DLL-CRT pointer there would corrupt the
        // game heap.
        //
        // No truncation happens any more. A hard ceiling still exists so a
        // corrupt caller cannot ask for an unbounded allocation, and it is cut on
        // a UTF-8 boundary so a multi-byte character is never split.
        constexpr std::size_t kMaxTextBytes = 4096;

        [[nodiscard]] std::size_t utf8SafeLength(std::string_view s) {
            return detail::utf8ClampLength(s, kMaxTextBytes);
        }

        bool makeString(MsvcString& s, std::string_view value) {
            std::memset(&s, 0, sizeof(s));
            const std::size_t n = utf8SafeLength(value);
            if (n <= 15) {
                std::memcpy(s.buf, value.data(), n);
                s.size = n;
                s.capacity = 15;
                return true;
            }
            void* mem = tagbuild::gameAllocate(n + 1);
            if (!mem) {
                // Refusing is the only safe answer: falling back to the DLL CRT
                // would make the game free a foreign pointer.
                return false;
            }
            std::memcpy(mem, value.data(), n);
            static_cast<char*>(mem)[n] = '\0';
            std::memcpy(s.buf, &mem, sizeof(void*));
            s.size = n;
            // MSVC allocates capacity+1 and reports capacity, so the game's
            // sized delete matches the size we asked for.
            s.capacity = n;
            return true;
        }

        // MSVC std::string_view layout: {data, size}. libstdc++ (MinGW) stores
        // {size, data}, so a libstdc++ string_view must NEVER be passed to the
        // game. This exact mismatch crashed the game in Font::getLineLength:
        // the renderer read data=6 (our length) and size=stack address.
        struct GameStringView {
            const char*   data;
            std::uint64_t size;
        };
        static_assert(sizeof(GameStringView) == 16);

        using GetLineLengthFn = float (*)(void* font, const GameStringView* text,
                                          float fontSize, bool showColorSymbol);

        using DrawDebugTextFn = void (*)(void* self, const RectArea* rect, MsvcString* text,
                                         const Color4* color, float alpha, int alignment,
                                         const TextMeasureData* textData,
                                         const CaretMeasureData* caretData);

        // slot 5: drawText(this, Font*, RectangleArea const*, string_view const*,
        //                  Vec3 const* color, float alpha, int alignment,
        //                  TextMeasureData const*, int const* caret)
        //
        // Read off the disassembly of RVA 0x61F36D0:
        //   rcx=this  rdx=Font*   r8=RectArea   r9=16-byte string_view
        //   [rsp+0x20]=Color*  [rsp+0x28]=float alpha  [rsp+0x30]=int align
        //   [rsp+0x38]=TextMeasureData*  [rsp+0x40]=int const* caret
        // and it writes the quad's variant byte (+0x38) as **1**, i.e. a
        // string_view: the queue does NOT take ownership and does NOT copy the
        // characters. That is why the strings we hand it are kept alive in
        // `g_textStore` until the next flush.
        using DrawTextFn = void (*)(void* self, void* font, const RectArea* rect,
                                    const GameStringView* text, const float* color,
                                    float alpha, int alignment,
                                    const TextMeasureData* textData,
                                    const int* caret);

        // Strings handed to slot 5 as string_views. They must outlive the game's
        // flush of the same pass, so they are cleared at the START of the next
        // flush (previous pass has finished by then).
        std::deque<std::string> g_textStore;
        // Strings appended in the UI-context CONSTRUCTOR. They are queued before
        // this pass's flush, so they must outlive it (the game consumes the
        // queue AFTER our flush returns). The marker is the only writer and is
        // rate-limited to one per second, so a small bounded ring is enough;
        // clearing this store at flush time was the lifetime bug.
        std::deque<std::string> g_ctorTextStore;

        // slot 16: fillRectangle(this, RectangleArea const*, mce::Color const*, float)
        using FillRectangleFn = void (*)(void* self, const RectArea* rect,
                                         const Color4* color, float alpha);

        // Defined below; used by the item-icon path just after this point.
        [[nodiscard]] bool executableInModule(const void* p);

        // ------------------------------------------------------------ items
        //
        // The game's own HUD item renderer: it decides internally whether the
        // item is a block (drawn isometric) or flat, so the caller never
        // branches on the type.
        //
        //   RVA 0xe63c0e0 (1.26.70.3)
        //   drawItemWrapper(ctx, clientInstance, elem*, x, y, scaleY, unknown)
        //
        // The third argument is NOT a bare ItemStack: the game's caller
        // walks a vector of 0xc0-byte elements whose first 0x80 bytes are
        // the ItemStack, and the wrapper reads a flag at elem+0xbc after
        // the first draw (cmp byte [rdi+0xbc],1; Education crash
        // 2026-12-19 at wrapper+0x135, same instruction on 1.26.70.3).
        // Allocating only the 0x80 ItemStack left +0xbc out of bounds --
        // usually heap slack, an access violation at a page end. The
        // ItemStack part MUST come from the game's ItemStack constructor
        // (RVA 0x324a480) and be handed back to its destructor (vtable
        // slot 4) -- the destructor releases the tag pointer, and the
        // constructor bumps the item's WeakPtr reference count.
        using DrawItemFn = void (*)(void* ctx, void* clientInstance, void* stack,
                                    float x, float y, float scaleY, int unknown);
        using ItemStackCtorFn = void* (*)(void* self, const void* item, int count,
                                          int aux, const void* tagOrNull);
        // MEASURED (crash 0xc0000005 at exe+0x324f6d9): slot 4 does NOT take an
        // integer "delete" flag. Its second argument is dereferenced as
        //     [arg+0x20] == owns?   [arg+0x18] == capacity   [arg+0] == buffer
        // and `rsi` (the saved argument) is used ONLY in that trailing block, so
        // the game passes a by-value string-like temporary. An all-zero context
        // therefore makes the tail a no-op while the real destruction (tag,
        // WeakPtr, containers) still runs. Passing null crashed.
        using ItemStackDtorFn = void (*)(void* self, void* context);

        constexpr std::size_t kItemStackSize   = 0x80; // ItemStack proper
        constexpr std::size_t kDrawItemArgSize = 0xC0; // wrapper 3rd-arg element

        DrawItemFn      g_drawItem{};
        ItemStackCtorFn g_itemStackCtor{};
        bool            g_itemSigResolved{false};
        bool            g_itemSigOk{false};
        bool            g_itemCiFailLogged{false};
        // Icon-path counters (warnings only).
        int             g_iconRejects{};

        [[nodiscard]] bool resolveItemIcons() {
            if (g_itemSigResolved) return g_itemSigOk;
            g_itemSigResolved = true;
            void* drawRaw = sig::address("drawItemWrapper");
            void* ctorRaw = sig::address("itemStackCtorItem");
            g_drawItem = reinterpret_cast<DrawItemFn>(drawRaw);
            g_itemStackCtor = reinterpret_cast<ItemStackCtorFn>(ctorRaw);
            g_itemSigOk = g_drawItem != nullptr && g_itemStackCtor != nullptr;
            if (g_itemSigOk) {
                const auto& mod = mem::mainModule();
                const auto rva = [&](const void* p) {
                    return reinterpret_cast<std::uintptr_t>(p) -
                           reinterpret_cast<std::uintptr_t>(mod.base);
                };
                log::info("draw: アイコン描画を解決しました (drawItem={:#x} "
                          "itemStackCtor={:#x})", rva(drawRaw), rva(ctorRaw));
            } else {
                log::warn("draw: アイコン描画のシグネチャが未解決です "
                          "(drawItemWrapper={} itemStackCtorItem={}) - "
                          "セルは空のまま、名前と give は動作します",
                          g_drawItem ? "ok" : "dead", g_itemStackCtor ? "ok" : "dead");
            }
            return g_itemSigOk;
        }

        // ---------------------------------------------------- item stack cache
        //
        // ONE ItemStack per (Item*, aux), kept until the panel closes. The grid
        // only ever asks for the visible cells, and with 300-400 of them
        // constructing + destroying per frame was the "2000 icons" cost the live
        // test complained about. Bounded, and released by draw::itemCacheClear().
        //
        // The VALIDATION of the Item* is cached with the stack. Doing it per icon
        // per frame meant four `mem::isReadable` calls (each a VirtualQuery
        // syscall) for every visible cell -- ~1500 syscalls per frame, which is
        // exactly the "injected and the game got heavy" report. It is now paid
        // once per item.
        struct CachedItem {
            void* stack{};
            bool  valid{};
        };
        constexpr std::size_t kItemCacheMax = 4096;
        std::unordered_map<std::uint64_t, CachedItem> g_itemCache;
        int  g_iconCacheLogs{};

        [[nodiscard]] std::uint64_t itemKey(const void* item, std::uint16_t aux) noexcept {
            return (static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(item)) &
                    0x0000FFFFFFFFFFFFull) |
                   (static_cast<std::uint64_t>(aux) << 48);
        }

        // Is `item` really an Item*? Its first qword is the vtable, which lives in
        // the module's read-only data (so `inMainModule`, not `isExecutable`), and
        // the constructor reads up to +0x188 -- both are checked once, here.
        [[nodiscard]] bool looksLikeItem(const void* item) {
            if (!item || !mem::isReadable(item, 0x200)) return false;
            void* vt = nullptr;
            return mem::safeRead(item, &vt, sizeof(vt)) && vt && mem::inMainModule(vt) &&
                   mem::isReadable(vt, 0x20);
        }

        [[nodiscard]] const CachedItem* cachedItem(const void* item, std::uint16_t aux) {
            const std::uint64_t key = itemKey(item, aux);
            if (const auto it = g_itemCache.find(key); it != g_itemCache.end()) {
                return &it->second;
            }
            if (g_itemCache.size() >= kItemCacheMax) {
                if (g_iconCacheLogs < 3) {
                    ++g_iconCacheLogs;
                    log::warn("draw: アイコンキャッシュが上限 ({}) です", kItemCacheMax);
                }
                return nullptr;
            }
            CachedItem entry;
            entry.valid = looksLikeItem(item);
            if (entry.valid) {
                // Allocate the full 0xc0 draw element, zeroed: the tail
                // past the 0x80 ItemStack (incl. the +0xbc second-draw
                // flag, kept 0 = single draw, as the old heap-slack
                // behaviour effectively produced) must be readable.
                auto* mem = static_cast<std::uint8_t*>(
                    ::operator new(kDrawItemArgSize, std::align_val_t{16}));
                std::memset(mem, 0, kDrawItemArgSize);
                mem[0xBC] = 0;
                g_itemStackCtor(mem, item, 1, static_cast<int>(aux), nullptr);
                entry.stack = mem;
            }
            const auto [pos, inserted] = g_itemCache.emplace(key, entry);
            if (inserted && g_iconCacheLogs < 3) {
                ++g_iconCacheLogs;
                log::info("draw: ItemStack をキャッシュ (item={:p} aux={} valid={} 計 {})",
                          item, static_cast<int>(aux), entry.valid, g_itemCache.size());
            }
            return &pos->second;
        }

        // Can the game's own stack be drawn as-is? It lives in the creative list,
        // so it is only read here (never copied, never destroyed) and it is
        // re-validated on every use: an ItemStack starts with the game's vtable
        // and its item field must still reach an Item.
        [[nodiscard]] bool usableSourceStack(void* stack) {
            // The wrapper reads up to elem+0xbc, so the whole 0xc0 draw
            // element must be readable, not just the ItemStack part.
            if (!stack || !mem::isReadable(stack, kDrawItemArgSize)) {
                return false;
            }
            void* vt = nullptr;
            if (!mem::safeRead(stack, &vt, sizeof(vt)) || !vt || !mem::inMainModule(vt)) {
                return false;
            }
            void* holder = nullptr;
            if (!mem::safeRead(static_cast<std::uint8_t*>(stack) + 0x08, &holder,
                               sizeof(holder)) ||
                !holder) {
                return false;
            }
            void* item = nullptr;
            if (!mem::safeRead(holder, &item, sizeof(item)) || !item) return false;
            // The icon path reads Item+0x188 / +0x240. A pointer at the very
            // end of a mapped run has a readable vtable but its tail crosses
            // into an unmapped page, so require the whole Item-sized window
            // to be readable. (The drawItemWrapper+0x135 crash on Education
            // was elem+0xbc on the third argument, not Item+0xbc -- that is
            // the kDrawItemArgSize allocation above, not this check.)
            if (!mem::isReadable(item, 0x2c0)) return false;
            void* itemVt = nullptr;
            return mem::safeRead(item, &itemVt, sizeof(itemVt)) && itemVt &&
                   mem::inMainModule(itemVt);
        }

        // Draws one cached icon. STAGED LOGGING (A..D) on the first few icons: this
        // path killed the game twice, so the last line in the log is what
        // identifies the failing call:
        //     A  = arguments validated      B  = ItemStack cached/reused
        //     C  = about to call drawItemWrapper   D  = it returned
        bool drawItemIcon(void* ctx, const Command& cmd) {
            if (!cmd.item || !resolveItemIcons()) return false;
            // The ClientInstance is re-read only when the CONTEXT POINTER changes.
            // The UI context is rebuilt every frame but lands on the same stack
            // address, so in practice this is one read per session instead of one
            // per icon per frame.
            static void* s_ctx{};
            static void* s_ci{};
            if (ctx != s_ctx) {
                s_ctx = ctx;
                s_ci = nullptr;
                void* ci = nullptr;
                if (mem::safeRead(static_cast<std::uint8_t*>(ctx) + 0x08, &ci, sizeof(ci)) &&
                    ci && !mem::inMainModule(ci)) {
                    s_ci = ci;
                }
            }
            void* ci = s_ci;
            if (!ci) {
                if (!g_itemCiFailLogged) {
                    g_itemCiFailLogged = true;
                    log::warn("draw: ctx+0x08 から ClientInstance を取得できないため "
                              "アイコンを描きません");
                }
                return false;
            }


            // The Item* validation is part of the cache entry (see cachedItem), so
            // this is a hash lookup -- not four VirtualQuery calls -- per icon.
            const CachedItem* cached = cachedItem(cmd.item, cmd.aux);
            if (!cached || !cached->valid || !cached->stack) {
                if (g_iconRejects < 3) {
                    ++g_iconRejects;
                    log::warn("draw: item {:p} が Item として妥当でないため描きません",
                              cmd.item);
                }
                return false;
            }
            void* stack = cached->stack;

            // Prefer the creative list's OWN ItemStack when it still validates:
            // it is the exact variant the game holds, including any block state
            // our synthetic stack does not reproduce. It is only READ here (no
            // copy, no destructor), and re-validated above.

            // The 1.26.34 crash at drawItemWrapper+0x81 was exactly this: the
            // synthetic stack's WeakPtr held a null Item, and the wrapper read
            // [Item*] -> vtable. Skip the icon instead of entering the wrapper
            // with a stack it cannot draw.
            if (!usableSourceStack(stack)) {
                if (g_iconRejects < 6) {
                    ++g_iconRejects;
                    log::warn("draw: ItemStack {:p} の Item が無効なためアイコンを"
                              "描きません (build {})", stack, game::uiProfile().id);
                }
                return false;
            }
            g_drawItem(ctx, ci, stack, cmd.rect.x, cmd.rect.y, cmd.scale, 0);
            return true;
        }

        // First font captured from the game, used as the font for our text
        // (the "default font" at ctx+0x100 renders nothing).
        std::uint8_t g_textTemplate[kMaxTextItemSize]{};
        bool         g_haveTemplate{false};
        bool         g_textVisibleLogged{false};
        int          g_measureLogs{0};
        std::uint64_t g_flushCount{};
        std::uint64_t g_fillCount{};
        bool         g_fillLogged{false};
        bool         g_dumpNext{true};
        int          g_fillProbes{};
        int          g_fillDone{};
        int          g_textProbes{};
        int          g_textDone{};
        int          g_textFailLogs{};
        std::uint64_t g_lastMarkerTick{};
        std::uint64_t g_lastFlushMarkerTick{};
        int           g_captureLogs{};
        std::uint64_t g_itemFrames{};
        int           g_itemProbeLogs{};

        [[nodiscard]] bool readable(const void* p, std::size_t n) {
            return p && mem::isReadable(p, n);
        }

        [[nodiscard]] bool executableInModule(const void* p) {
            return p && mem::inMainModule(p) && mem::isExecutable(p);
        }

        [[nodiscard]] void** vtableOf(void* object) {
            void** vt = nullptr;
            if (!mem::safeRead(object, &vt, sizeof(vt))) return nullptr;
            if (!vt || !mem::inMainModule(vt)) return nullptr;
            return vt;
        }

        [[nodiscard]] bool contextUsable(void* ctx) {
            if (!ctx || mem::inMainModule(ctx)) return false;
            // Cache the answer per context pointer: this function is called on
            // EVERY detour invocation, and each `mem::isReadable` is a VirtualQuery.
            // When the detour turned out to be a per-image helper, repeating this
            // cost is what made the game feel heavy.
            static void*  cachedCtx = nullptr;
            static bool   cachedResult = false;
            if (ctx == cachedCtx) return cachedResult;
            bool ok = true;
            void** vt = vtableOf(ctx);
            if (!vt) {
                ok = false;
            } else {
                const auto& p = game::uiProfile();
                // getLineLength / drawDebugText / fillRectangle
                for (int slot : {p.ctxSlotGetLineLength, p.ctxSlotDrawDebugText,
                                 p.ctxSlotFillRectangle}) {
                    void* fn = nullptr;
                    if (!mem::safeRead(vt + slot, &fn, sizeof(fn)) ||
                        !executableInModule(fn)) {
                        ok = false;
                        break;
                    }
                }
                if (ok) {
                    void* screen = nullptr;
                    if (!mem::safeRead(static_cast<std::uint8_t*>(ctx) + 0x10, &screen,
                                       sizeof(screen)) ||
                        !screen || !readable(screen, 0x100)) {
                        ok = false;
                    }
                }
            }
            cachedCtx = ctx;
            cachedResult = ok;
            return ok;
        }

        void refreshMetrics() {
            // Called every frame. guiDataAddress()->ensureGuiData() validates
            // with VirtualQuery and (while scanning) used to re-open the cache
            // file; the metrics themselves change only on resize. Re-read at
            // most every 250 ms and read the floats directly from the already
            // validated GuiData instead of 5 safeRead (VQ+RPM) calls.
            static std::uint64_t s_lastMs = 0;
            static void* s_gui = nullptr;
            const std::uint64_t nowMs = GetTickCount64();
            if (s_gui && nowMs - s_lastMs < 250) return;
            s_lastMs = nowMs;
            void* gui = chat::guiDataAddress();
            // Main menu: chat's GuiData requires an in-world publication,
            // but the menu ClientInstance's GuiData already holds the REAL
            // GUI scale. Reading it (metrics only, P1-8 intact) is what
            // keeps the menu button's drawn rectangle and hit rectangle
            // the same: the client-area guess below assumed the auto GUI
            // scale, so any other GUI-scale setting scaled the drawing
            // (game units x real scale) differently from the hit test
            // (pixels / guessed scale) -- "当たり判定おかしい".
            const bool fromMenuCi = !gui;
            if (!gui) gui = instance::guiDataForMetrics();
            s_gui = gui;
            const auto& active = game::uiProfile();
            if (!gui || !readable(gui, 0x200)) {
                // Last resort (builds with no pinned CI/GuiData offsets):
                // derive the UI size from the client area and the auto
                // -scale rule (min 320x240, capped at 4). Drawing and
                // hit-testing share these metrics, but the game renders
                // at its own GUI scale, so on such a build the two can
                // still disagree when the setting is not "auto".
                HWND fg = GetForegroundWindow();
                RECT rc{};
                if (fg && GetClientRect(fg, &rc) && rc.right > 1 && rc.bottom > 1) {
                    const float w = static_cast<float>(rc.right);
                    const float h = static_cast<float>(rc.bottom);
                    int scale = static_cast<int>(std::floor(
                        std::min(w / 320.0f, h / 240.0f)));
                    scale = std::clamp(scale, 1, 4);
                    draw::setMetrics(w / static_cast<float>(scale),
                                     h / static_cast<float>(scale),
                                     static_cast<float>(scale));
                }
                return;
            }
            const auto& p = active;
            float sw = 0.0f, sh = 0.0f, sx = 0.0f, sy = 0.0f, scale = 1.0f;
            const auto* b = static_cast<const std::uint8_t*>(gui);
            // gui was just validated by guiDataAddress(); direct reads.
            std::memcpy(&sw, b + p.guiScreenSize, sizeof(sw));
            std::memcpy(&sh, b + p.guiScreenSize + 4, sizeof(sh));
            std::memcpy(&sx, b + p.guiScaledSize, sizeof(sx));
            std::memcpy(&sy, b + p.guiScaledSize + 4, sizeof(sy));
            std::memcpy(&scale, b + p.guiScale, sizeof(scale));
            if (sx <= 1.0f || sy <= 1.0f) {
                if (scale > 0.01f && sw > 1.0f) {
                    sx = sw / scale;
                    sy = sh / scale;
                }
            }
            if (sx > 1.0f && sy > 1.0f) {
                draw::setMetrics(sx, sy, scale);
                // One line per metrics change, so a hit-test report can be
                // checked against the scale the game really renders at.
                static float s_loggedScale = -1.0f;
                static float s_loggedW = -1.0f;
                static bool s_loggedMenu = false;
                if (scale != s_loggedScale || sx != s_loggedW ||
                    fromMenuCi != s_loggedMenu) {
                    s_loggedScale = scale;
                    s_loggedW = sx;
                    s_loggedMenu = fromMenuCi;
                    log::info("draw: UIメトリクス {:.0f}x{:.0f} guiScale={:.2f} "
                              "uiScale={:.3f} ({})",
                              sx, sy, scale, draw::uiScale(),
                              fromMenuCi ? "メニューCIのGuiData" : "ワールドGuiData");
                }
            }
        }

        [[nodiscard]] bool vectorPointers(void* ctx, std::uint8_t*& begin, std::uint8_t*& end,
                                          std::uint8_t*& cap) {
            void* b = nullptr;
            void* e = nullptr;
            void* c = nullptr;
            if (!mem::safeRead(static_cast<std::uint8_t*>(ctx) + 0x80, &b, sizeof(b)) ||
                !mem::safeRead(static_cast<std::uint8_t*>(ctx) + 0x88, &e, sizeof(e)) ||
                !mem::safeRead(static_cast<std::uint8_t*>(ctx) + 0x90, &c, sizeof(c))) {
                return false;
            }
            begin = static_cast<std::uint8_t*>(b);
            end = static_cast<std::uint8_t*>(e);
            cap = static_cast<std::uint8_t*>(c);
            return begin && end && cap && end >= begin;
        }

        // A usable font is a WRITABLE heap object whose first qword is a module
        // vtable. The writability check is not cosmetic:
        //
        //  2026-12-10 live crash, fault offset 0x61F3F2A
        //      movss dword ptr [rsi+0x25C], xmm0
        //  i.e. the text renderer WRITES its cached font size into the Font
        //  object. The font this code had picked was 0x7ff761ffe2c0, which lives
        //  in the module's .rdata -- a read-only fallback font. Writing to it took
        //  the game down. The real per-frame font is a heap object (the game's own
        //  queued items use one, e.g. 0x257610eaf10).
        [[nodiscard]] bool plausibleFont(void* font) {
            // Called per text command per frame; cache per font pointer
            // (each check is VirtualQuery-backed).
            static void* s_font = nullptr;
            static bool s_ok = false;
            if (font && font == s_font) return s_ok;
            const bool ok = font && readable(font, 0x30) &&
                            mem::isWritable(static_cast<std::uint8_t*>(font) + 0x25c, 4);
            s_font = font;
            s_ok = ok;
            return ok;
        }
        // Captures a usable Font* from the places the context keeps one.
        // ctx+0x100 is the element drawDebugText uses when its index is out of
        // range (the per-frame heap font); the container at +0xF8 may hold a
        bool captureTemplateFromContext(void* ctx) {
            // Once captured, never again: this runs for EVERY UI context
            // construction, and re-capturing meant several VirtualQuery calls plus
            // a log line per context per frame on the game's render thread. That
            // was pure load, and it is what the white-screen freeze investigation
            // has to rule out first.
            if (g_haveTemplate || !ctx) return g_haveTemplate;
            auto* base = static_cast<std::uint8_t*>(ctx);
            void* candidates[4]{};
            mem::safeRead(base + 0x100, &candidates[0], sizeof(void*));
            void* container = nullptr;
            if (mem::safeRead(base + 0xF8, &container, sizeof(void*)) && container) {
                // 16-byte elements: [0] = Font*
                void* first = nullptr;
                if (mem::safeRead(container, &first, sizeof(first))) candidates[1] = first;
            }
            mem::safeRead(base + 0xE8, &candidates[2], sizeof(void*));
            // Last resort: the font of the first item the game itself queued.
            std::uint8_t* begin = nullptr;
            std::uint8_t* end = nullptr;
            std::uint8_t* cap = nullptr;
            if (vectorPointers(ctx, begin, end, cap) && end > begin) {
                void* queued = nullptr;
                std::memcpy(&queued, begin, sizeof(queued));
                candidates[3] = queued;
            }
            int idx = 0;
            for (void* font : candidates) {
                const bool head = font && readable(font, 0x30);
                const bool w25c = font &&
                                  mem::isWritable(static_cast<std::uint8_t*>(font) + 0x25c, 4);
                bool vtOk = false;
                if (head) {
                    void* vt = nullptr;
                    vtOk = mem::safeRead(font, &vt, sizeof(vt)) && vt &&
                           mem::inMainModule(vt) && mem::isExecutable(vt);
                }
                if (g_captureLogs < 8) {
                    ++g_captureLogs;
                    log::info("draw: font候補[{}]={:p} readable={} writable+25c={} vt={}",
                              idx, font, head, w25c, vtOk);
                }
                if (head && w25c && vtOk) {
                    std::memset(g_textTemplate, 0, sizeof(g_textTemplate));
                    std::memcpy(g_textTemplate, &font, sizeof(font));
                    g_haveTemplate = true;
                    log::info("draw: ctx からフォントを取得しました (font={:p}, writable)",
                              font);
                    return true;
                }
                ++idx;
            }
            // Relaxed fallback: the object's first qword is not always a vtable
            // (some font objects embed their state), so accept "readable head and
            // writable cached-size field" and say so in the log.
            idx = 0;
            for (void* font : candidates) {
                if (font && readable(font, 0x30) &&
                    mem::isWritable(static_cast<std::uint8_t*>(font) + 0x25c, 4)) {
                    std::memset(g_textTemplate, 0, sizeof(g_textTemplate));
                    std::memcpy(g_textTemplate, &font, sizeof(font));
                    g_haveTemplate = true;
                    log::info("draw: ctx からフォントを取得しました (font={:p}, 緩和判定)",
                              font);
                    return true;
                }
                ++idx;
            }
            return false;
        }

        // Queues one text item through the game's own drawDebugText, with the
        // context's font slot temporarily pointed at the captured real font.
        // (Kept for A/B testing: `textapi=4` in MoonlitFlags.txt.)
        bool appendText(void* ctx, const RectArea& area, std::string_view text,
                        const Color4& color, float fontSize, int alignment, bool shadow,
                        DrawDebugTextFn textFn) {
            if (!g_haveTemplate) return false;
            void* font = nullptr;
            std::memcpy(&font, g_textTemplate, sizeof(font));
            // Never hand the renderer a font it cannot write to (see plausibleFont).
            if (!plausibleFont(font)) return false;

            std::uint8_t* ctxBytes = static_cast<std::uint8_t*>(ctx);
            void* savedFont = nullptr;
            std::uint64_t savedIndex = 0;
            std::uint64_t invalidIndex = ~static_cast<std::uint64_t>(0);
            mem::safeRead(ctxBytes + 0x100, &savedFont, sizeof(savedFont));
            mem::safeRead(ctxBytes + 0x110, &savedIndex, sizeof(savedIndex));
            mem::safeWrite(ctxBytes + 0x100, &font, sizeof(font));
            mem::safeWrite(ctxBytes + 0x110, &invalidIndex, sizeof(invalidIndex));

            MsvcString msvcText;
            const bool ok = makeString(msvcText, text);
            const std::size_t prepared = msvcText.size;
            if (ok) {
                TextMeasureData tm;
                tm.fontSize = fontSize;
                tm.linePadding = 0.0f;
            tm.renderShadow = false;
                // The game's own strings may contain § colour codes; telling the
                // layout code they are present keeps the measurement honest.
            tm.showColorSymbol = false;
                tm.hideHyphen = false;
                tm.alignment = alignment;
                CaretMeasureData caret{0, false};
                textFn(ctx, &area, &msvcText, &color, 1.0f, alignment, &tm, &caret);

                if (!g_textVisibleLogged) {
                    log::info("draw: 最初のテキストをキュー (font={:p}, {} バイト{})",
                              font, prepared,
                              msvcText.size == 0
                                  ? " - ゲームが文字列を move した (所有権はキュー側)"
                                  : "");
                    g_textVisibleLogged = true;
                }
            }

            mem::safeWrite(ctxBytes + 0x100, &savedFont, sizeof(savedFont));
            mem::safeWrite(ctxBytes + 0x110, &savedIndex, sizeof(savedIndex));
            return ok;
        }

        // Queues one text item through slot 5 (`drawText`) with the font passed
        // explicitly and the string as a string_view (variant 1). This is the path
        // the game itself uses for its own strings, and the ONLY one that has been
        // observed to render.
        bool appendTextSlot5(void* ctx, const RectArea& area, std::string_view text,
                             const Color4& color, float fontSize, int alignment, bool shadow,
                             DrawTextFn textFn, bool ctorPass = false) {
            if (!g_haveTemplate) {
                if (g_textFailLogs < 3) {
                    ++g_textFailLogs;
                    log::warn("draw: フォント未取得のため文字を積めません");
                }
                return false;
            }
            void* font = nullptr;
            std::memcpy(&font, g_textTemplate, sizeof(font));
            if (!plausibleFont(font)) {
                if (g_textFailLogs < 3) {
                    ++g_textFailLogs;
                    log::warn("draw: フォント {:p} が書き込み可能でないため文字を積めません",
                              font);
                }
                return false;
            }

            // Keep the characters alive until the game's flush of this pass has
            // consumed the string_view. Constructor-time strings outlive their
            // own pass's flush, so they go to a separate bounded store that the
            // flush does not clear (marker lifetime bug).
            constexpr std::size_t kCtorStoreLimit = 8;
            if (ctorPass && g_ctorTextStore.size() >= kCtorStoreLimit) {
                g_ctorTextStore.pop_front();
            }
            std::deque<std::string>& store = ctorPass ? g_ctorTextStore : g_textStore;
            store.emplace_back(text.substr(0, utf8SafeLength(text)));
            const std::string& stored = store.back();
            const GameStringView view{stored.data(), stored.size()};

            TextMeasureData tm;
            tm.fontSize = fontSize;
            tm.linePadding = 0.0f;
            tm.renderShadow = false;
            tm.showColorSymbol = false;
            tm.hideHyphen = false;
            tm.alignment = alignment;
            const float rgb[3]{color.r, color.g, color.b};
            const int caret = 0;
            textFn(ctx, font, &area, &view, rgb, color.a, alignment, &tm, &caret);
            return true;
        }

    } // namespace

    // Frees the cached ItemStacks (the cache itself lives next to the item path
    // above). `destroyGameObjects` must be true only while the Item objects are
    // still alive, i.e. on a normal panel close -- NOT on a world change or eject,
    // where the destructor would touch Items the game may already have freed.
    void releaseItems(bool destroyGameObjects) {
        if (g_itemCache.empty()) return;
        const std::uint64_t started = mc::perf::nowUs();
        const std::size_t n = g_itemCache.size();
        // The destructor is resolved ONCE, not per stack: every stack in this cache
        // was created by the same constructor, so they share one vtable. Reading it
        // per stack was a `safeRead` (VirtualQuery + ReadProcessMemory, ~1 ms here)
        // for each of up to 2400 entries -- that was the several-second freeze when
        // the item panel closed.
        ItemStackDtorFn dtor = nullptr;
        bool dtorChecked = false;
        for (auto& kv : g_itemCache) {
            auto* stack = static_cast<std::uint8_t*>(kv.second.stack);
            if (!stack) continue;
            if (destroyGameObjects) {
                if (!dtorChecked) {
                    dtorChecked = true;
                    void* vt = nullptr;
                    void* raw = nullptr;
                    if (mem::safeRead(stack, &vt, sizeof(vt)) &&
                        mem::safeRead(static_cast<void**>(vt) + 4, &raw, sizeof(raw)) &&
                        executableInModule(raw)) {
                        dtor = reinterpret_cast<ItemStackDtorFn>(raw);
                    }
                }
                if (dtor) {
                    alignas(8) std::uint8_t dtorContext[0x28]{};
                    dtor(stack, dtorContext);
                }
            }
            ::operator delete(stack, std::align_val_t{16});
        }
        g_itemCache.clear();
        log::info("draw: アイコンキャッシュを解放しました ({} 件, 破棄={}, {} ms)", n,
                  destroyGameObjects && dtor != nullptr,
                  (mc::perf::nowUs() - started) / 1000);
    }

    void observeContext(void* uiContext) {
        // Called for every UI context construction, INCLUDING the ones built for
        // menus, so the font is captured even on a frame where the game itself
        // queues no text at all.
        if (!uiContext || mem::inMainModule(uiContext)) return;
        if (!contextUsable(uiContext)) return;
        (void)captureTemplateFromContext(uiContext);

        // MARKER: appended HERE, in the context constructor, because text queued
        // now is consumed by the flush of the same pass. At most once per second,
        // so a diagnostic can never flood the game's queue again.
        const auto& flags = mc::flags::get();
        if (!flags.marker) return;
        const std::uint64_t now = GetTickCount64();
        if (g_lastMarkerTick != 0 && now - g_lastMarkerTick < 1000) return;
        g_lastMarkerTick = now;

        void** vt = vtableOf(uiContext);
        void* textFnRaw = nullptr;
        void* fillFnRaw = nullptr;
        const auto& p = game::uiProfile();
        if (!vt || !mem::safeRead(vt + p.ctxSlotDrawDebugText, &textFnRaw,
                                  sizeof(textFnRaw)) ||
            !executableInModule(textFnRaw) ||
            !mem::safeRead(vt + p.ctxSlotFillRectangle, &fillFnRaw,
                           sizeof(fillFnRaw)) ||
            !executableInModule(fillFnRaw)) {
            return;
        }
        const auto sc = draw::screen();
        const float cx = sc.w * 0.5f;
        const float cy = sc.h * 0.5f;
        const RectArea mark{cx - 140.0f, cx + 240.0f, cy - 34.0f, cy + 6.0f};
        // Pure magenta: a colour the game's own UI never uses, so a pixel count
        // answers "did our text render" unambiguously.
        const Color4 magenta{1.0f, 0.0f, 1.0f, 1.0f};
        void* slot5 = nullptr;
        const bool haveSlot5 = mem::safeRead(vt + p.ctxSlotDrawText, &slot5,
                                             sizeof(slot5)) &&
                               executableInModule(slot5);
        const int textApi = p.textApi == 4 ? 4 : flags.textApi;
        if (textApi == 5 && haveSlot5) {
            (void)appendTextSlot5(uiContext, mark, "MARKER-OK", magenta, 1.0f, 0, false,
                                  reinterpret_cast<DrawTextFn>(slot5), /*ctorPass=*/true);
        } else {
            (void)appendText(uiContext, mark, "MARKER-OK", magenta, 1.0f, 0, false,
                             reinterpret_cast<DrawDebugTextFn>(textFnRaw));
        }
        if (flags.markerFill) {
            const RectArea bar{cx - 140.0f, cx + 140.0f, cy - 12.0f, cy + 12.0f};
            const Color4 green{0.0f, 1.0f, 0.0f, 1.0f};
            reinterpret_cast<FillRectangleFn>(fillFnRaw)(uiContext, &bar, &green, 1.0f);
        }
        log::info("draw: marker を ctor で描きました (center={:.0f},{:.0f}, screen={:.0f}x{:.0f})",
                  cx, cy, sc.w, sc.h);
    }

    bool flush(void* uiContext, const std::vector<Command>& commands, Phase phase) {
        const bool perfOn = mc::perf::enabled();
        mc::perf::flushCall();
        std::uint64_t perfT = mc::perf::nowUs();
        const std::uint64_t flushStartUs = perfT;
        std::uint64_t sectionUs[4]{};
        const std::uint64_t fillsBefore = g_fillCount;
        std::size_t textCount = 0;
        if (!contextUsable(uiContext)) return false;
        const std::uint64_t perfCtx = perfOn ? mc::perf::nowUs() : 0;
        const auto& flags = mc::flags::get();
        const auto& p = game::uiProfile();
        void** vt = vtableOf(uiContext);
        const std::uint64_t perfVtable = perfOn ? mc::perf::nowUs() : 0;
        // The context's vtable is a module CONSTANT, so its slot functions are
        // resolved ONCE per vtable pointer. Re-validating the three pointers on
        // every frame cost 7.2-9.1 ms per frame (measured: `flush-vt: slotReads=`),
        // because each `safeRead` is a VirtualQuery + ReadProcessMemory pair and
        // each `executableInModule` adds another page walk. The validation itself
        // is unchanged -- it just is not repeated for an answer that cannot change.
        struct SlotFns {
            void**          vt{};
            bool            valid{};
            DrawDebugTextFn textFn{};
            FillRectangleFn fillFn{};
            DrawTextFn      text5Fn{};
        };
        static SlotFns s_slots;
        if (s_slots.vt != vt || !s_slots.valid) {
            SlotFns resolved;
            resolved.vt = vt;
            void* textFnRaw = nullptr;
            void* fillFnRaw = nullptr;
            DrawTextFn text5Raw = nullptr;
            resolved.valid =
                vt != nullptr &&
                mem::safeRead(vt + p.ctxSlotDrawDebugText, &textFnRaw,
                              sizeof(textFnRaw)) &&
                executableInModule(textFnRaw) &&
                mem::safeRead(vt + p.ctxSlotFillRectangle, &fillFnRaw,
                              sizeof(fillFnRaw)) &&
                executableInModule(fillFnRaw);
            if (resolved.valid) {
                resolved.textFn = reinterpret_cast<DrawDebugTextFn>(textFnRaw);
                resolved.fillFn = reinterpret_cast<FillRectangleFn>(fillFnRaw);
                void* raw = nullptr;
                if (mem::safeRead(vt + p.ctxSlotDrawText, &raw, sizeof(raw)) &&
                    executableInModule(raw)) {
                    text5Raw = reinterpret_cast<DrawTextFn>(raw);
                }
                resolved.text5Fn = text5Raw;
            }
            s_slots = resolved;
            if (perfOn) log::info("draw: context vtable のスロット関数を解決しました (vt={:p} ok={})",
                                  static_cast<void*>(vt), resolved.valid);
        }
        if (!s_slots.valid) return false;
        auto textFn = s_slots.textFn;
        auto fillFn = s_slots.fillFn;
        DrawTextFn text5Fn = s_slots.text5Fn;
        if (perfOn) {
            static int probes = 0;
            if (probes < 4) {
                ++probes;
                log::info("flush-vt: vtableOf={}us slotReads={}us (cached)",
                          perfVtable - perfCtx,
                          (mc::perf::nowUs() - perfVtable) / 1);
            }
        }
        // The string_views handed to slot 5 by THIS flush belonged to the
        // previous pass, whose flush has completed by now. Constructor-time
        // strings live in g_ctorTextStore and are deliberately NOT cleared here:
        // they are still in this pass's game queue.
        g_textStore.clear();
        // Diagnostics: log every step of the first few operations so a crash can
        // be pinned to one call. This is what turns "the game vanished" into
        // "it vanished in fill #3" the next time.
        constexpr int kProbeLimit = 8;

        // How often is this detour called? If it is a per-image/per-frame helper
        // rather than the once-per-frame text flush, running work here is what made
        // the game feel heavy. Log the rate once every ~5 s.
        static std::uint64_t s_calls = 0;
        static std::uint64_t s_lastTick = 0;
        static std::uint64_t s_lastCalls = 0;
        const std::uint64_t nowTick = GetTickCount64();
        ++s_calls;
        if (s_lastTick == 0) s_lastTick = nowTick;
        if (nowTick - s_lastTick >= 5000) {
            const double perSec = static_cast<double>(s_calls - s_lastCalls) * 1000.0 /
                                  static_cast<double>(nowTick - s_lastTick);
            log::info("draw: detour rate {:.1f} 回/秒 (累計 {})", perSec, s_calls);
            s_lastTick = nowTick;
            s_lastCalls = s_calls;
        }

        // MARKER is drawn from observeContext()/drawMarker() once per second, never
        // here: appending on every detour call grew the game's text queue without
        // bound and crashed the game on 2026-12-11.


        if (!g_haveTemplate) {
            // Prefer a font captured from the context; fall back to cloning the
            // first item the game has already queued (its Font* is the real UI
            // font by construction).
            if (!captureTemplateFromContext(uiContext)) {
                std::uint8_t* begin = nullptr;
                std::uint8_t* end = nullptr;
                std::uint8_t* cap = nullptr;
                const std::size_t itemSize = std::min(p.textItemStride,
                                                      sizeof(g_textTemplate));
                if (vectorPointers(uiContext, begin, end, cap) &&
                    static_cast<std::size_t>(end - begin) >= itemSize) {
                    (void)cap;
                    void* font = nullptr;
                    std::memcpy(&font, begin, sizeof(font));
                    if (plausibleFont(font)) {
                        std::memcpy(g_textTemplate, begin, itemSize);
                        g_haveTemplate = true;
                        log::info("draw: ゲーム自身のテキスト項目からテンプレートを取得 "
                                  "(font={:p})", font);
                    }
                }
            }
        }

        // RECTANGLES FIRST, TEXT SECOND.
        //
        // fillRectangle paints immediately into the game's tessellator, while a
        // text item is only queued and rendered by the game's flushText AFTER
        // this function returns (the detour calls us before the original). Every
        // fill therefore lands underneath every string recorded in the same
        // frame, which is exactly the panel-background-then-text order the UI
        // needs. Text commands keep their relative order among themselves.
        const bool doFill = (phase == Phase::Both || phase == Phase::FillOnly) &&
                            flags.fill;
        const bool doText = (phase == Phase::Both || phase == Phase::TextOnly) &&
                            flags.text;
        // Items are executed by the FLUSH (never by the fill-only phase): the
        // wrapper needs the same live context the strings are queued on.
        const bool doItem = (phase == Phase::Both || phase == Phase::TextOnly) &&
                            flags.itemIcon != 0;
        {
            const std::uint64_t nowUs = mc::perf::nowUs();
            sectionUs[0] = nowUs - perfT;
            if (perfOn) mc::perf::flushSection(0, sectionUs[0]);
            perfT = nowUs;
        }
        if (doFill) {
            for (const auto& cmd : commands) {
                if (cmd.kind != Command::Kind::Fill) continue;
                // Overlay fills are painted in the text phase, above the icons.
                if (cmd.overlay) continue;
                const RectArea area{cmd.rect.x, cmd.rect.right(), cmd.rect.y,
                                    cmd.rect.bottom()};
                if (!(area.x1 > area.x0) || !(area.y1 > area.y0)) continue;
                const Color4 color{cmd.color.r, cmd.color.g, cmd.color.b, cmd.color.a};
                if (flags.probe && g_fillProbes < kProbeLimit) {
                    ++g_fillProbes;
                    log::info("draw: fill[{}] pre ({:.1f},{:.1f})-({:.1f},{:.1f}) alpha={:.2f}",
                              g_fillProbes, area.x0, area.y0, area.x1, area.y1,
                              static_cast<double>(cmd.color.a));
                }
                fillFn(uiContext, &area, &color, cmd.color.a);
                if (flags.probe && g_fillProbes <= kProbeLimit && g_fillProbes > 0 &&
                    g_fillProbes == g_fillDone + 1) {
                    ++g_fillDone;
                    log::info("draw: fill[{}] ok", g_fillDone);
                }
                ++g_fillCount;
            }
        }
        {
            const std::uint64_t nowUs = mc::perf::nowUs();
            sectionUs[1] = nowUs - perfT;
            if (perfOn) mc::perf::flushSection(1, sectionUs[1]);
            perfT = nowUs;
        }
        // ICONS between the panels and the text: `drawItemWrapper` paints
        // immediately (like fillRectangle), so an icon recorded in the same frame
        // lands above the cell background and below every queued string.
        if (doItem) {
            int drawn = 0;
            for (const auto& cmd : commands) {
                if (cmd.kind != Command::Kind::Item) continue;
                if (drawItemIcon(uiContext, cmd)) ++drawn;
            }
            if (drawn > 0) ++g_itemFrames;
            if (flags.probe && g_itemProbeLogs < 3 && drawn > 0) {
                ++g_itemProbeLogs;
                log::info("draw: アイコン {} 件を描画 (ctx={:p}, 位置は仮想座標->実座標)",
                          drawn, uiContext);
            }
        }
        {
            const std::uint64_t nowUs = mc::perf::nowUs();
            sectionUs[2] = nowUs - perfT;
            if (perfOn) mc::perf::flushSection(2, sectionUs[2]);
            perfT = nowUs;
        }
        if (doText) {
            // OVERLAY fills first: they must cover the item icons (a tooltip
            // plate over a cell), so they are painted immediately before the
            // strings, i.e. after the icon batch above.
            for (const auto& cmd : commands) {
                if (cmd.kind != Command::Kind::Fill || !cmd.overlay) continue;
                const RectArea area{cmd.rect.x, cmd.rect.right(), cmd.rect.y,
                                    cmd.rect.bottom()};
                if (!(area.x1 > area.x0) || !(area.y1 > area.y0)) continue;
                const Color4 color{cmd.color.r, cmd.color.g, cmd.color.b, cmd.color.a};
                fillFn(uiContext, &area, &color, cmd.color.a);
                ++g_fillCount;
            }
            // Second marker, drawn from the FLUSH path (the same context the
            // game's own flusher walks). Comparing it with the constructor marker
            // tells us whether the constructor's context is the one that renders.
            if (flags.marker && (p.textApi == 4 || text5Fn) &&
                nowTick - g_lastFlushMarkerTick >= 1000) {
                g_lastFlushMarkerTick = nowTick;
                const auto sc = draw::screen();
                const float cx = sc.w * 0.5f;
                const float cy = sc.h * 0.5f;
                const RectArea mark{cx - 140.0f, cx + 240.0f, cy + 40.0f, cy + 70.0f};
                const Color4 cyan{0.0f, 1.0f, 1.0f, 1.0f};
                // Education's slot 5 takes a std::string*, not a string_view.
                // The marker must obey the same profile rule as normal text.
                const bool ok =
                    (p.textApi == 4 || flags.textApi == 4 || !text5Fn)
                        ? appendText(uiContext, mark, "FLUSH-OK", cyan, 1.0f, 0,
                                     false, textFn)
                        : appendTextSlot5(uiContext, mark, "FLUSH-OK", cyan, 1.0f, 0,
                                          false, text5Fn);
                log::info("draw: flush マーカー append={}", ok);
            }
            for (const auto& cmd : commands) {
                if (cmd.kind != Command::Kind::Text) continue;
                ++textCount;
                const RectArea area{cmd.rect.x, cmd.rect.right(), cmd.rect.y,
                                    cmd.rect.bottom()};
                const Color4 color{cmd.color.r, cmd.color.g, cmd.color.b, cmd.color.a};
                if (flags.probe && g_textProbes < kProbeLimit) {
                    ++g_textProbes;
                    log::info("draw: text[{}] pre '{}' ({} bytes, size {:.1f}, align {})",
                              g_textProbes, cmd.text, cmd.text.size(),
                              static_cast<double>(cmd.size), static_cast<int>(cmd.align));
                }
                // slot 5 is the game's own path and the only one observed to
                // render; slot 4 stays available through `textapi=4`.
                //
                // `cmd.size` is a pixel size (9 = the standard UI line); the game
                // stores a SCALE in TextMeasureData (its own items carry 1.0), so
                // convert instead of passing pixels -- passing 10/22 made the
                // glyphs enormous and pushed them off screen.
                const float scale = cmd.size / 9.0f;
                // Game TextAlignment is Left=0 / Right=1 / Center=2,
                // while draw::Align is Left/Center/Right (0/1/2).
                // Passing ours through made centred text right-aligned
                // (pill/badge labels shifted off their buttons).
                const int gameAlign =
                    cmd.align == draw::Align::Center ? 2
                    : cmd.align == draw::Align::Right ? 1 : 0;
                if (p.textApi == 4 || flags.textApi == 4 || !text5Fn) {
                    (void)appendText(uiContext, area, cmd.text, color, scale,
                                     gameAlign, cmd.shadow, textFn);
                } else {
                    (void)appendTextSlot5(uiContext, area, cmd.text, color, scale,
                                          gameAlign, cmd.shadow, text5Fn);
                }
                if (flags.probe && g_textProbes <= kProbeLimit && g_textProbes > 0 &&
                    g_textProbes == g_textDone + 1) {
                    ++g_textDone;
                    log::info("draw: text[{}] ok", g_textDone);
                }
            }
        }
        sectionUs[3] = mc::perf::nowUs() - perfT;
        if (perfOn) mc::perf::flushSection(3, sectionUs[3]);
        // Always-on slow-flush breakdown (throttled): the menu panel
        // replay measured 33-134 ms per flush with no way to tell
        // fills from text from context validation in the log.
        {
            const std::uint64_t totalUs = mc::perf::nowUs() - flushStartUs;
            static std::uint64_t s_lastSlowMs = 0;
            const std::uint64_t nowMs = GetTickCount64();
            if (totalUs > 20000 && nowMs - s_lastSlowMs >= 1000) {
                s_lastSlowMs = nowMs;
                log::info("flush内訳: total={:.1f}ms ctx={:.1f} fill={:.1f}({}件) "
                          "item={:.1f} text={:.1f}({}件) commands={}",
                          totalUs / 1000.0, sectionUs[0] / 1000.0,
                          sectionUs[1] / 1000.0, g_fillCount - fillsBefore,
                          sectionUs[2] / 1000.0, sectionUs[3] / 1000.0,
                          textCount, commands.size());
            }
        }
        if (g_dumpNext) {
            g_dumpNext = false;
            log::info("draw: flush 完了 (phase={}, commands={}, fills={})",
                      phase == Phase::FillOnly ? "fill"
                                               : (phase == Phase::TextOnly ? "text" : "both"),
                      commands.size(), g_fillCount);
        }
        if (!g_fillLogged && g_fillCount > 0) {
            g_fillLogged = true;
            log::info("draw: 矩形塗りを初めて実行しました (fillCount={})", g_fillCount);
        }
        ++g_flushCount;
        return true;
    }

    float measure(std::string_view text, float size) {
        if (text.empty()) return 0.0f;
        if (!g_haveTemplate) return -1.0f;  // caller estimates, uncached
        void* font = nullptr;
        std::memcpy(&font, g_textTemplate, sizeof(font));
        if (!font) return -1.0f;
        // Resolve GetLineLength ONCE per font pointer. The old code ran
        // vtableOf + safeRead(vt+6) + executableInModule on EVERY call --
        // each a VirtualQuery(+ReadProcessMemory) pair -- on top of the
        // game measure call itself (~1 ms measured). The UIs measure the
        // same strings every frame (draw::measureText now caches the
        // results too), so this validation must not repeat for an answer
        // that cannot change while the font pointer is the same. Same
        // caching rule as plausibleFont()/contextUsable() above.
        static void* s_font = nullptr;
        static GetLineLengthFn s_fn = nullptr;
        if (font != s_font) {
            s_font = font;
            s_fn = nullptr;
            void** vt = vtableOf(font);
            void* fn = nullptr;
            if (vt && mem::safeRead(vt + 6, &fn, sizeof(fn)) &&
                executableInModule(fn)) {
                s_fn = reinterpret_cast<GetLineLengthFn>(fn);
            }
        }
        if (!s_fn) return -1.0f;
        const GameStringView view{text.data(), text.size()};
        // showColorSymbol=true: the string may contain § codes, whose
        // width must not be counted (same flag the draw path uses).
        const float len = s_fn(font, &view, size / 9.0f, true);
        if (g_measureLogs < 10) {
            ++g_measureLogs;
            log::info("draw: measure '{}' -> {:.2f}", text,
                      static_cast<double>(len));
        }
        if (len > 0.0f && len < 100000.0f) return len;
        return -1.0f;
    }

    float lineHeight(float size) { return size + 3.0f; }

    void refresh() { refreshMetrics(); }

} // namespace mc::draw::backend





