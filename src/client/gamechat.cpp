//
// Moonlit NBT Client - client-only chat output (see gamechat.hpp)
//
#include "gamechat.hpp"

#include "../core/heap.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "../core/msvc_string.hpp"
#include "../core/perf.hpp"
#include "game.hpp"
#include "instance.hpp"
#include "item_finder.hpp"
#include "tagbuild.hpp"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <vector>

namespace mc::chat {
    namespace {

        // Every address and offset used here comes from the active version
        // profile (game_profile.hpp):
        //   addMessage / msgCopyCtor / msgDtor
        //   guiScreenSize / guiScaledSize / guiScale / guiMultiplier / guiMessages
        //   msgSize and msgText / msgTts / msgAuthor / msgFull / msgXuid /
        //   msgOpt1(+Has) / msgOpt2(+Has)
        //
        // 1.26.63.01 was measured with a hardware write watchpoint on
        // GuiData+0x158 (offline analysis notes). 1.26.70.03 moved the message vector
        // to +0x178 and grew sizeof(GuiMessage) to 0x118 (measured in
        // _addMessage and in GuiMessage's copy constructor).
        //
        // Education 1.26.34.0 keeps the vector at +0x150 with stride 0x110;
        // +0x168 is a second (usually empty) client-message vector. The old
        // profile pointed at +0x168 and required it to be non-empty, which is
        // why the scan never accepted a real GuiData.
        //
        // GuiMessage's string fields are at the same offsets in both builds:
        //   +0x08 msg, +0x28 optional, +0x50 ttsMsg, +0x70 author,
        //   +0x90 fullMsg (the one that is RENDERED), +0xB0 optional,
        //   +0xD8 xuid, +0xF8 tail.
        // Writing only +0x08 is not enough: the line stays as the template's
        // text. That was observed live with three injected banners.

        // Client-only lines are attributed to the client, never to the player,
        // so a screenshot cannot be mistaken for something the server said.
        constexpr const char* kAuthor = "§bMoonlit§r";

        // The flag the game itself passes: at 0x140E8BB11 the call is
        // `mov r8d, 4` immediately before `call _addMessage`.
        constexpr int kAddFlags = 4;

        using AddMessageFn = void (*)(void* guiData, void* msg, int flags);
        using CopyCtorFn   = void (*)(void* dst, const void* src);
        using DtorFn       = void (*)(void* msg);

        // The MSVC std::string layout is shared with chatinput through
        // core/msvc_string.hpp (C-07); tagbuild builds the same layout for NBT
        // keys.
        using MsvcString = mc::msvc::String;

        std::atomic<void*> g_guiData{nullptr};
        // Bumped by invalidate(): a scan started before it must not publish a
        // GuiData pointer from the old instance.
        std::atomic<std::uint64_t> g_generation{0};
        std::mutex         g_postMutex;
        // Lines posted before GuiData was located (the scan is incremental now).
        std::vector<std::string> g_pending;

        // ------------------------------------------------------- GUI validation
        //
        // On builds with a pinned GuiData vtable the check is exact: the first
        // qword must be the module's GuiData vtable (plus the two secondary
        // tables at +0x08/+0x28 when they are known). That identifies GuiData
        // even while the chat log is empty, and it cannot be satisfied by the
        // screen-sized structs that used to match the float relation.
        //
        // The float relation (ScreenSizeScaled * GuiScale == ScreenSize) is
        // still used for builds without a pinned vtable. Its exact partner is
        // the SNAP size at +0x48, not the screen size at +0x40, so the two can
        // differ by up to one GUI scale; the tolerance therefore grows with
        // the scale instead of staying at a flat 1.5.
        bool looksLikeGuiData(const void* p);

        bool usesClientInstance() {
            return game::P().ciGuiData > 0 && game::P().guiVtable != 0;
        }

        void* guiDataFromClientInstance() {
            void* fromCi = instance::guiData();
            if (!fromCi || !looksLikeGuiData(fromCi)) return nullptr;
            static std::atomic<void*> logged{nullptr};
            void* previous = logged.load(std::memory_order_relaxed);
            if (previous != fromCi &&
                logged.compare_exchange_strong(previous, fromCi)) {
                log::info("chat: ClientInstance 経由で GuiData={:p} を特定しました",
                          fromCi);
            }
            return fromCi;
        }

        bool looksLikeGuiData(const void* p) {
            if (!p || !mem::isReadable(p, 0x200)) return false;
            const auto& prof = game::P();
            const auto* b = static_cast<const std::uint8_t*>(p);
            const bool education = game::isEducationVersion();

            if (prof.guiVtable) {
                const auto primary =
                    *reinterpret_cast<const std::uintptr_t*>(b);
                if (primary != reinterpret_cast<std::uintptr_t>(
                                   game::va(prof.guiVtable))) {
                    return false;
                }
                if (prof.guiVtableAlt1 &&
                    *reinterpret_cast<const std::uintptr_t*>(b + 0x08) !=
                        reinterpret_cast<std::uintptr_t>(
                            game::va(prof.guiVtableAlt1))) {
                    return false;
                }
                if (prof.guiVtableAlt2 &&
                    *reinterpret_cast<const std::uintptr_t*>(b + 0x28) !=
                        reinterpret_cast<std::uintptr_t>(
                            game::va(prof.guiVtableAlt2))) {
                    return false;
                }
            } else if (!education) {
                float w{}, h{}, sx{}, sy{}, gs{}, sm{};
                std::memcpy(&w, b + prof.guiScreenSize, 4);
                std::memcpy(&h, b + prof.guiScreenSize + 4, 4);
                std::memcpy(&sx, b + prof.guiScaledSize, 4);
                std::memcpy(&sy, b + prof.guiScaledSize + 4, 4);
                std::memcpy(&gs, b + prof.guiScale, 4);
                std::memcpy(&sm, b + prof.guiMultiplier, 4);
                if (!(w >= 320.f && w <= 16384.f && h >= 200.f && h <= 16384.f)) return false;
                if (!(gs >= 0.4f && gs <= 16.f && sm >= 0.1f && sm <= 16.f)) return false;
                if (sx <= 0.f || sy <= 0.f) return false;
                const float tolerance = gs + 1.5f;
                const float dw = sx * gs - w;
                const float dh = sy * gs - h;
                if (dw > tolerance || dw < -tolerance ||
                    dh > tolerance || dh < -tolerance) return false;
            }

            // The message vector must be self-consistent too. It may be empty:
            // a fresh session has no chat lines, which is exactly the case the
            // old "must be non-empty" check rejected on Education.
            const auto* first = *reinterpret_cast<std::uint8_t* const*>(
                b + prof.guiMessages);
            const auto* last = *reinterpret_cast<std::uint8_t* const*>(
                b + prof.guiMessages + 8);
            const auto* end = *reinterpret_cast<std::uint8_t* const*>(
                b + prof.guiMessages + 0x10);
            if (!first && !last && !end) {
                // An empty vector is valid; still check the second one below.
            } else {
                if (!first || !last || !end || first > last || last > end) return false;
                const auto bytes = static_cast<std::size_t>(last - first);
                if (prof.msgSize == 0 || bytes % prof.msgSize != 0) return false;
                if (bytes / prof.msgSize >= 1000) return false;
            }

            // The second vector at +0x168 is the client-message log and is
            // normally empty. It is deliberately NOT part of the identity
            // check: the vtable above already identifies GuiData, and a stale
            // or unusual value there must not reject it.
            return true;
        }

        // ------------------------------------------------------- window size
        //
        // The needle for the scan is the exact framebuffer size, which for this
        // game equals the client area of its window. UWP hosts the surface in a
        // window that belongs to our own process, so enumerating by PID works.
        struct WindowSearch {
            DWORD pid{};
            int   bestW{};
            int   bestH{};
        };

        BOOL CALLBACK findWindowProc(HWND hwnd, LPARAM param) {
            auto* s = reinterpret_cast<WindowSearch*>(param);
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid != s->pid) return TRUE;
            if (!IsWindowVisible(hwnd)) return TRUE;
            RECT rc{};
            if (!GetClientRect(hwnd, &rc)) return TRUE;
            const int w = rc.right - rc.left;
            const int h = rc.bottom - rc.top;
            if (static_cast<long long>(w) * h > static_cast<long long>(s->bestW) * s->bestH) {
                s->bestW = w;
                s->bestH = h;
            }
            return TRUE;
        }

        bool clientSize(int* w, int* h) {
            WindowSearch s{GetCurrentProcessId(), 0, 0};
            EnumWindows(&findWindowProc, reinterpret_cast<LPARAM>(&s));
            if (s.bestW <= 0 || s.bestH <= 0) return false;
            *w = s.bestW;
            *h = s.bestH;
            return true;
        }

        // ------------------------------------------------------------- scan
        //
        // Walks committed private memory looking for the 8-byte float pair
        // (width, height). The pair sits at GuiData+0x40, which is 8-byte
        // aligned, so a qword walk is enough and runs at memcpy speed.
        //
        // The walk is INCREMENTAL: it used to run as one ~10 s call on the worker
        // thread, which is the thread that also services chat commands, so every
        // command issued right after injecting waited for it. `beginScan` only
        // takes the snapshot and `scanStep` advances it within a time budget.
        constexpr std::size_t kScanChunk = 4ull * 1024 * 1024;

        struct Scan {
            bool                     active{};
            std::vector<mem::HeapRegion> regions;
            std::size_t              regionIdx{};
            std::size_t              offset{};
            std::uint64_t            needle{};
            std::vector<std::uint8_t> buf;
        };
        Scan g_scan;

        // Checks one already-read chunk. Returns the GuiData candidate or null.
        void* scanChunk(const mem::HeapRegion& r, std::size_t off, std::size_t n) {
            // Compare as qwords directly: `memcpy` per 8 bytes is not optimised
            // away and made this scan take ~12 s over 2.4 GB. The chunk base is
            // page-aligned, so the cast is aligned.
            const auto* q = reinterpret_cast<const std::uint64_t*>(g_scan.buf.data());
            const std::size_t qn = n / 8;
            for (std::size_t i = 0; i < qn; ++i) {
                auto* at = r.base + off + i * 8 - game::P().guiScreenSize;

                // Fast path: the exact framebuffer size.
                //
                // Fallback: the client area and the render target are NOT always
                // the same size (measured: a 2542x1351 client with a 2560x1369
                // target), so a hit that merely looks like a screen-size float
                // pair is accepted when the GuiData relation holds:
                //     scaled(at+0x10) * scale(at+0x1C) == screen(at)
                // This is the same relation tools/probe_live.py used to find
                // GuiData from outside the process.
                if (q[i] == g_scan.needle) {
                    if (!looksLikeGuiData(at)) continue;
                    return at;
                }
                float fw = 0.f, fh = 0.f;
                std::memcpy(&fw, &q[i], 4);
                std::memcpy(&fh, reinterpret_cast<const std::uint8_t*>(&q[i]) + 4, 4);
                if (!(fw >= 320.f && fw <= 16384.f && fh >= 200.f && fh <= 16384.f)) {
                    continue;
                }
                const auto* b = reinterpret_cast<const std::uint8_t*>(&q[i]);
                float sx = 0.f, sy = 0.f, gs = 0.f, mult = 0.f;
                if (!mem::isReadable(b + 0x24, 0x24)) continue;
                std::memcpy(&sx, b + 0x10, 4);
                std::memcpy(&sy, b + 0x14, 4);
                std::memcpy(&gs, b + 0x1C, 4);
                std::memcpy(&mult, b + 0x20, 4);
                if (!(sx > 0.f && sy > 0.f && gs >= 0.4f && gs <= 16.f && mult >= 0.1f &&
                      mult <= 16.f)) {
                    continue;
                }
                if (std::abs(sx * gs - fw) > 1.5f || std::abs(sy * gs - fh) > 1.5f) {
                    continue;
                }
                if (!looksLikeGuiData(at)) continue;
                log::info("chat: GuiData をサイズ関係から特定 ({:.0f}x{:.0f})", fw, fh);
                return at;
            }
            return nullptr;
        }

        // Snapshot for the incremental walk (no scanning here).
        bool beginScan() {
            if (g_scan.active) return true;
            int w = 0, h = 0;
            if (!clientSize(&w, &h)) {
                log::warn("chat: 描画サイズを取得できません (窓が見つからない)");
                return false;
            }
            float fw = static_cast<float>(w);
            float fh = static_cast<float>(h);
            std::uint32_t wb = 0, hb = 0;
            std::memcpy(&wb, &fw, 4);
            std::memcpy(&hb, &fh, 4);
            g_scan.needle = (static_cast<std::uint64_t>(hb) << 32) |
                            static_cast<std::uint64_t>(wb);
            g_scan.regions = mem::heapRegions(0x1000);
            g_scan.regionIdx = 0;
            g_scan.offset = 0;
            if (g_scan.buf.size() < kScanChunk) g_scan.buf.resize(kScanChunk);
            g_scan.active = true;
            log::info("chat: GuiData の走査を分割実行で開始します (画面 {}x{}, 領域 {} 件)",
                      w, h, g_scan.regions.size());
            return true;
        }

        // ------------------------------------------------------------- cache
        //
        // The full scan is a one-time cost, but that cost is paid on EVERY
        // inject, and injection is the moment the player is waiting for the
        // "injected" line. The address is therefore remembered in a small file
        // beside this DLL. It is only ever a hint: `looksLikeGuiData` still
        // validates it, so a stale (or hostile) value cannot make us write
        // anywhere.
        std::wstring cachePath() {
            HMODULE self = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCWSTR>(&cachePath), &self)) {
                return {};
            }
            wchar_t path[MAX_PATH]{};
            const DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
            if (n == 0 || n >= MAX_PATH) return {};
            std::wstring s(path, n);
            const auto slash = s.find_last_of(L"\\/");
            if (slash == std::wstring::npos) return {};
            return s.substr(0, slash + 1) + L"MoonlitGuiData.txt";
        }

        void* loadCached() {
            const std::wstring path = cachePath();
            if (path.empty()) return nullptr;
            HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (f == INVALID_HANDLE_VALUE) return nullptr;
            char buf[32]{};
            DWORD got = 0;
            const BOOL ok = ReadFile(f, buf, sizeof(buf) - 1, &got, nullptr);
            CloseHandle(f);
            if (!ok || got == 0) return nullptr;
            char* end = nullptr;
            const unsigned long long v = std::strtoull(buf, &end, 16);
            if (v == 0) return nullptr;
            return reinterpret_cast<void*>(static_cast<std::uintptr_t>(v));
        }

        void saveCached(void* p) {
            const std::wstring path = cachePath();
            if (path.empty()) return;
            HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (f == INVALID_HANDLE_VALUE) return;
            char buf[32]{};
            const int n = std::snprintf(buf, sizeof(buf), "%llx",
                                        static_cast<unsigned long long>(
                                            reinterpret_cast<std::uintptr_t>(p)));
            DWORD written = 0;
            if (n > 0) WriteFile(f, buf, static_cast<DWORD>(n), &written, nullptr);
            CloseHandle(f);
        }

        bool ensureGuiData() {
            // Preferred path: the ClientInstance captured from the UI context
            // owns GuiData. Resolve it BEFORE trusting the cache, because a
            // world switch rebuilds the instance and must not leave a stale
            // GuiData behind. No heap walk, no cache file.
            if (usesClientInstance()) {
                if (void* fromCi = guiDataFromClientInstance()) {
                    g_guiData.store(fromCi);
                    return true;
                }
                g_guiData.store(nullptr);
                return false;
            }

            void* g = g_guiData.load();
            if (g && looksLikeGuiData(g)) return true;
            g_guiData.store(nullptr);

            // A full heap scan costs several seconds, and GuiData lives for the
            // lifetime of the process, so the address found last time is tried
            // first. It is only a HINT: validation still runs above, and a stale
            // address simply falls through to a fresh scan.
            if (void* cached = loadCached(); cached && looksLikeGuiData(cached)) {
                g_guiData.store(cached);
                log::info("chat: 前回の GuiData={:p} を再利用します", cached);
                return true;
            }

            // Start (or keep advancing) the incremental scan. It is driven by the
            // worker loop with a small time budget, so a chat command issued right
            // after injecting is not stuck behind a ~10 s walk.
            if (!g_scan.active) beginScan();
            return false;
        }

        // ------------------------------------------------------------ string
        //
        // Builds an MSVC string inside `s`. Short values stay inline (capacity
        // 15). Longer ones MUST come from the game's allocator: the game frees
        // them with its own sized delete, and mixing the DLL's CRT heap into it
        // would corrupt the process -- the same trap `tagbuild` documents.
        bool setString(MsvcString& s, const std::string& value) {
            const bool ok = mc::msvc::write(
                &s, value,
                [](std::size_t n) { return tagbuild::gameAllocate(n); });
            if (!ok) {
                log::error("chat: 文字列用メモリを確保できません ({} バイト)", value.size());
            }
            return ok;
        }

        // Builds a GuiMessage from nothing, for when the log is empty.
        //
        // Refusing to post without a template meant a fresh session could never show a
        // single client line -- the first thing a player sees on injecting was silence,
        // because the injection banner is posted before any server has said anything.
        // The layout above is measured from the copy constructor, so an all-zero
        // message with the five strings filled in is a valid empty message rather than
        // an invention: every field the constructor reads has a defined empty value.
        //
        // The optionals stay ABSENT (flag 0) because nothing needs them, and the two
        // anonymous regions (+0x00, +0xF8, +0x108) stay zero, which is the value the
        // game itself writes for a plain system line (the constructor copies them from
        // the source, and a zero-filled source is the neutral case).
        bool buildFreshMessage(std::uint8_t* msg, const std::string& text) {
            std::memset(msg, 0, game::P().msgSize);
            bool ok = true;
            ok = setString(*reinterpret_cast<MsvcString*>(msg + game::P().msgText), text) && ok;
            ok = setString(*reinterpret_cast<MsvcString*>(msg + game::P().msgFull), text) && ok;
            ok = setString(*reinterpret_cast<MsvcString*>(msg + game::P().msgAuthor), kAuthor) && ok;
            ok = setString(*reinterpret_cast<MsvcString*>(msg + game::P().msgTts), "") && ok;
            ok = setString(*reinterpret_cast<MsvcString*>(msg + game::P().msgXuid), "") && ok;
            msg[game::P().msgOpt1Has] = 0;
            msg[game::P().msgOpt2Has] = 0;
            return ok;
        }

        // ------------------------------------------------------------- post
        struct PostCtx {
            const std::string* text{};
            bool               ok{false};
        };

        // Runs ON THE GAME THREAD (see item::runOnGameThread).
        void postOnGameThread(void* param) {
            auto* ctx = static_cast<PostCtx*>(param);
            ctx->ok = false;

            void* gui = g_guiData.load();
            if (!gui || !looksLikeGuiData(gui)) return;

            const auto* b = static_cast<const std::uint8_t*>(gui);
            auto* first = *reinterpret_cast<std::uint8_t* const*>(b + game::P().guiMessages);
            auto* last = *reinterpret_cast<std::uint8_t* const*>(b + game::P().guiMessages + 8);
            const bool haveTemplate = first && last && last > first;

            // Prefer the template: it carries the game's own colour and timing fields,
            // so a client line looks like every other line. Fall back to a from-scratch
            // message when the log is empty (a fresh session), which is the case that
            // used to make every client message impossible.
            //
            // A fixed buffer, NOT `msg[game::P().msgSize]`: that was a VLA (a GNU
            // extension) whose stack size came from a profile field. A wrong value
            // would smash the stack; a profile that does not fit is refused.
            constexpr std::size_t kMaxMsgSize = 512;
            const std::size_t msgSize = game::P().msgSize;
            if (msgSize == 0 || msgSize > kMaxMsgSize) {
                log::error("chat: GuiMessage サイズ {} が不正です (上限 {})", msgSize,
                           kMaxMsgSize);
                return;
            }
            alignas(16) std::uint8_t msg[kMaxMsgSize]{};
            if (haveTemplate) {
                const void* tpl = last - msgSize;
                std::memset(msg, 0, msgSize);
                auto copyCtor = reinterpret_cast<CopyCtorFn>(game::va(game::P().msgCopyCtor));
                copyCtor(msg, tpl);

                // Replace the text fields the game will use. Every other field keeps
                // the value the copy constructor produced from the template, which is
                // what keeps colours and timings valid.
                if (!setString(*reinterpret_cast<MsvcString*>(msg + game::P().msgText),
                               *ctx->text) ||
                    // fullMsg is what is actually drawn; the author prefix is part of it
                    !setString(*reinterpret_cast<MsvcString*>(msg + game::P().msgFull),
                               *ctx->text) ||
                    !setString(*reinterpret_cast<MsvcString*>(msg + game::P().msgAuthor), kAuthor)) {
                    reinterpret_cast<DtorFn>(game::va(game::P().msgDtor))(msg);
                    return;
                }
                // Silence TTS and drop the template's xuid: a client-only line must
                // not speak, and must not claim to come from a real player.
                setString(*reinterpret_cast<MsvcString*>(msg + game::P().msgTts), "");
                setString(*reinterpret_cast<MsvcString*>(msg + game::P().msgXuid), "");
            } else {
                if (!buildFreshMessage(msg, *ctx->text)) {
                    reinterpret_cast<DtorFn>(game::va(game::P().msgDtor))(msg);
                    return;
                }
            }

            auto add = reinterpret_cast<AddMessageFn>(game::va(game::P().addMessage));
            add(gui, msg, kAddFlags);

            // `_addMessage` normally MOVES the argument, leaving the text empty, so
            // destroying it here is a no-op. On Education it does NOT empty the
            // source: the vector ends up sharing our string pointers, and calling
            // the destructor freed what the stored message still referenced. The
            // NEXT post then copied a freed GuiMessage and died in the game's copy
            // constructor (its std::string "capacity" was garbage, the allocation
            // failed and the game asserts on a null operator new).
            //
            // Only destroy the message when the move really emptied it.
            const auto* textAfter =
                reinterpret_cast<const MsvcString*>(msg + game::P().msgText);
            if (textAfter->size == 0) {
                reinterpret_cast<DtorFn>(game::va(game::P().msgDtor))(msg);
            } else {
                static bool s_logged = false;
                if (!s_logged) {
                    s_logged = true;
                    log::info("chat: _addMessage が引数を move しないため、送信後の"
                              "破棄を省略します ({} バイト残存)", textAfter->size);
                }
            }
            ctx->ok = true;
        }

    } // namespace

    bool init() {
        if (!mc::mem::mainModule().valid()) return false;

        if (usesClientInstance()) {
            // No heap walk on this build: wait for the UI-context constructor
            // to publish the ClientInstance, then read its GuiData member.
            log::info("chat: ClientInstance 経由で GuiData を解決します "
                      "(ヒープ走査とキャッシュは使いません)");
            (void)ensureGuiData();
            if (available()) {
                log::info("chat: クライアント専用チャット出力を利用できます ({})",
                          status());
                return true;
            }
            log::info("chat: ClientInstance の捕捉を待っています "
                      "(ワールド読込後に解決します)");
            return false;
        }

        const bool ok = ensureGuiData();
        if (ok) {
            log::info("chat: クライアント専用チャット出力を利用できます ({})", status());
        } else {
            log::warn("chat: GuiData を特定できませんでした。表示はオーバーレイを使います");
        }
        return ok;
    }

    bool available() {
        void* g = g_guiData.load();
        return g && looksLikeGuiData(g);
    }

    void invalidate() {
        // Bump the generation so a walk that is already in flight cannot publish
        // the GuiData of the instance that just went away.
        g_generation.fetch_add(1, std::memory_order_acq_rel);
        g_guiData.store(nullptr);
    }

    void* guiDataAddress() {
        if (!ensureGuiData()) return nullptr;
        return g_guiData.load();
    }

    bool post(const std::string& text) {
        if (text.empty()) return false;
        std::scoped_lock lock(g_postMutex);
        if (!ensureGuiData()) {
            // GuiData is still being located (incremental scan). Queue the line so
            // nothing is lost and nothing blocks: it is flushed the moment the
            // address is known.
            if (g_pending.size() >= 32) g_pending.erase(g_pending.begin());
            g_pending.push_back(text);
            return true;
        }
        PostCtx ctx{&text, false};
        // 3 s was too short to be useful. The job can only run when one of the
        // ItemStack hooks fires on the game thread, and a player standing still can
        // go many seconds without the game creating an ItemStack -- so a 3-second
        // budget failed routinely and each failure used to latch the queue shut (see
        // runOnGameThread). 8 s covers the usual idle gaps while still bounding how
        // long the worker thread can be held.
        if (!item::runOnGameThread(&postOnGameThread, &ctx, 8000)) {
            // Say the line was DROPPED, with the text, because "nothing appeared" is
            // otherwise indistinguishable from "the post was never attempted".
            log::warn("chat: ゲームスレッドに渡せず破棄: '{}'", text);
            return false;
        }
        return ctx.ok;
    }

    std::string status() {
        void* g = g_guiData.load();
        if (!g) return "GuiData 未特定";
        const auto* b = static_cast<const std::uint8_t*>(g);
        auto* first = *reinterpret_cast<std::uint8_t* const*>(b + game::P().guiMessages);
        auto* last = *reinterpret_cast<std::uint8_t* const*>(b + game::P().guiMessages + 8);
        const auto count = (last && first && last > first)
                               ? static_cast<std::size_t>(last - first) / game::P().msgSize
                               : 0;
        return std::format("GuiData={:p} メッセージ {} 件", g, count);
    }

    bool scanPending() {
        if (g_scan.active) return true;
        if (!usesClientInstance()) return false;
        // Flush pending lines only once GuiData is known. Resolution itself
        // happens on the game thread (refreshMetrics -> guiDataAddress), so
        // there is no reason to wake this worker every 4 ms while waiting.
        std::scoped_lock lock(g_postMutex);
        return !g_pending.empty() && g_guiData.load() != nullptr;
    }

    bool scanStep(std::uint64_t budgetUs) {
        if (usesClientInstance()) {
            (void)budgetUs;
            if (!ensureGuiData()) return false;
            std::vector<std::string> pending;
            {
                std::scoped_lock lock(g_postMutex);
                pending.swap(g_pending);
            }
            for (const auto& line : pending) post(line);
            return true;
        }
        if (!g_scan.active) return false;
        const std::uint64_t generation = g_generation.load(std::memory_order_acquire);
        const std::uint64_t started = mc::perf::nowUs();
        while (g_scan.regionIdx < g_scan.regions.size()) {
            const auto& region = g_scan.regions[g_scan.regionIdx];
            if (g_scan.offset >= region.size) {
                ++g_scan.regionIdx;
                g_scan.offset = 0;
                continue;
            }
            const std::size_t n = (region.size - g_scan.offset < kScanChunk)
                                      ? (region.size - g_scan.offset)
                                      : kScanChunk;
            void* hit = nullptr;
            if (mem::safeRead(region.base + g_scan.offset, g_scan.buf.data(), n)) {
                hit = scanChunk(region, g_scan.offset, n);
            }
            g_scan.offset += n;
            if (hit) {
                if (generation != g_generation.load(std::memory_order_acquire)) {
                    // The instance was invalidated while this chunk was being
                    // scanned; this hit belongs to the previous one.
                    g_scan.active = false;
                    g_scan.regions.clear();
                    log::info("chat: 走査中に GuiData キャッシュが無効化されたため"
                              "結果を破棄します");
                    return false;
                }
                g_scan.active = false;
                g_scan.regions.clear();
                g_guiData.store(hit);
                saveCached(hit);
                log::info("chat: GuiData={:p} を特定しました (分割走査)", hit);
                // Flush everything that was posted while the scan was running.
                std::vector<std::string> pending;
                {
                    std::scoped_lock lock(g_postMutex);
                    pending.swap(g_pending);
                }
                for (const auto& line : pending) post(line);
                return true;
            }
            if (mc::perf::nowUs() - started >= budgetUs) return false;
        }
        g_scan.active = false;
        g_scan.regions.clear();
        log::warn("chat: GuiData を特定できませんでした (分割走査が終了)");
        return false;
    }

} // namespace mc::chat
