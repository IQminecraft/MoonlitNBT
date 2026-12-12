//
// Moonlit Client - game-owned input source
// ---------------------------------------
// Resolved by signature (see sig.cpp / offline analysis notes):
//
//   keys   : uint32_t[256] @ game .data, 1 = down
//   cursor : int16 x, int16 y @ game .data (CLIENT PIXELS)
//   lmb    : uint8 @ game .data, 1 = left button down
//
// The WndProc handlers write these on the game's main thread, and the render
// detour runs on that same thread, so reading them here is synchronous and
// safe. No OS polling API is used.
//
#include "input.hpp"

#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../sig.hpp"
#include "draw.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>

namespace mc::gameinput {
    namespace {
        std::uint32_t g_previousKeys[256]{};
        bool          g_active = false;
    } // namespace

    bool initializeGameSource() {
        g_active = sig::inputKeyState() != nullptr && sig::inputCursor() != nullptr &&
                   sig::inputLeftButton() != nullptr;
        if (g_active) {
            setSourceName("game .data (keys/cursor/lmb)");
            setValid(true);
            log::info("input: ゲーム内部の入力グローバルを解決しました");
        } else {
            setSourceName("unavailable");
            log::warn("input: ゲーム入力グローバルが未解決のため UI 入力は無効です");
        }
        return g_active;
    }

    void pollGameSource() {
        if (!g_active) return;
        // The pixel -> design-unit conversion lives in the input bridge, so this
        // source only has to hand it the two factors once per frame.
        gameinput::setScaleFactors(draw::guiScale(), draw::uiScale());

        // ---- keys (edge detection on the game's own per-VK state)
        // While one of our windows is open the KEYBOARD HOOK owns the keys (it
        // swallows them so the game cannot react to search typing, and pushes them
        // into our queue). Reading the game's array here as well would deliver
        // every key twice.
        if (!hookInputActive()) {
            const auto* keys = static_cast<const std::uint32_t*>(sig::inputKeyState());
            for (int vk = 0; vk < 256; ++vk) {
                std::uint32_t raw = 0;
                std::memcpy(&raw, keys + vk, sizeof(raw));
                const bool down = raw != 0;
                const bool was = g_previousKeys[vk] != 0;
                if (down != was) {
                    g_previousKeys[vk] = down ? 1u : 0u;
                    pushKey(vk, down);
                }
            }
        }

        // ---- cursor (one dword read keeps x/y coherent)
        // While one of our windows is open the MOUSE HOOK feeds the cursor (client
        // pixels, same space as this global) and owns the left button; the game's
        // globals are only written by its captured-mouse path, so reading them
        // here would freeze the UI cursor.
        if (!hookInputActive()) {
            std::int32_t packed = 0;
            std::memcpy(&packed, sig::inputCursor(), sizeof(packed));
            const auto x = static_cast<std::int16_t>(packed & 0xFFFF);
            const auto y = static_cast<std::int16_t>((packed >> 16) & 0xFFFF);
            setMousePixels(x, y);
        } else {
            // While a UI is open, poll the OS cursor once per rendered frame.
            // The old path used the WH_MOUSE_LL callback for every WM_MOUSEMOVE
            // (1000 Hz mice => 1000 ScreenToClient calls/s on the hook thread),
            // which made the ClickGui feel heavy even at 150 fps. Buttons and
            // the wheel still come from the hook, so clicks stay immediate.
            POINT pt{};
            HWND fg = GetForegroundWindow();
            if (fg && GetCursorPos(&pt) && ScreenToClient(fg, &pt)) {
                setMousePixels(pt.x, pt.y);
            }
        }

        // ---- left button
        // While one of our windows is open the hook owns this: it swallows the
        // click (so the world is not punched) and feeds setLeftButton itself.
        if (!hookInputActive()) {
            std::uint8_t lmb = 0;
            std::memcpy(&lmb, sig::inputLeftButton(), sizeof(lmb));
            // Only the LEFT button lives in this global. The right button is fed
            // by the mouse hook (inputhook.cpp); passing `false` for it here (as
            // the old code did with setButtons) would clear it every frame.
            setLeftButton(lmb != 0);
        } else if (void* global = sig::inputLeftButton(); global && mem::isWritable(global, 1)) {
            // Defensive: keep the game's own copy at "up" for the whole time a
            // window is open. Whatever wrote it (a queued message, a path we have
            // not found), the game's next tick must not see a press.
            const std::uint8_t up = 0;
            mem::safeWrite(global, &up, sizeof(up));
        }
    }

    bool gameSourceActive() { return g_active; }

} // namespace mc::gameinput
