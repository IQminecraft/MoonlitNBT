//
// Moonlit Client - game input bridge implementation
//
#include "input.hpp"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <deque>
#include <mutex>

namespace mc::gameinput {
    namespace {
        std::atomic<float>    g_mouseX{0.0f};
        std::atomic<float>    g_mouseY{0.0f};
        std::atomic<bool>     g_left{false};
        std::atomic<bool>     g_right{false};
        std::atomic<bool>     g_valid{false};
        std::atomic<std::uint64_t> g_leftPresses{0};
        std::atomic<std::uint64_t> g_rightPresses{0};
        std::atomic<std::uint64_t> g_keyEvents{0};
        std::atomic<std::uint64_t> g_mouseEvents{0};
        std::atomic<float>    g_wheel{0.0f};
        std::atomic<const char*> g_source{"unavailable"};

        std::mutex       g_keyMutex;
        std::deque<std::pair<int, bool>> g_keys;
        std::deque<std::uint32_t>        g_chars;

        // True while one of our windows is open: cursor and left button then come
        // from the mouse hook (which also swallows the click), not from the game's
        // globals -- those are only written by the game's captured-mouse path, and
        // a UI click must not punch the world.
        std::atomic<bool> g_hookInput{false};
        std::atomic<bool> g_textInput{false};
        std::atomic<bool> g_gameScreen{false};
        // Conversion factors for `setMousePixels`, fed by the game input source.
        std::atomic<float> g_guiScale{1.0f};
        std::atomic<float> g_uiScale{1.0f};
        // Published panel rectangle (design units) for the click-through
        // guard; see input.hpp. Written by the render thread, read by the
        // hook threads.
        std::atomic<bool>  g_blockActive{false};
        std::atomic<float> g_blockX{0.0f};
        std::atomic<float> g_blockY{0.0f};
        std::atomic<float> g_blockW{0.0f};
        std::atomic<float> g_blockH{0.0f};

        State    g_state;
        std::uint64_t g_seenLeft{0};
        std::uint64_t g_seenRight{0};
        bool     g_leftConsumed{false};
        bool     g_rightConsumed{false};
        bool     g_wheelConsumed{false};

        constexpr std::size_t kMaxQueue = 128;
    } // namespace

    void beginFrame() {
        g_state.mouseX = g_mouseX.load(std::memory_order_relaxed);
        g_state.mouseY = g_mouseY.load(std::memory_order_relaxed);
        g_state.leftDown = g_left.load(std::memory_order_relaxed);
        g_state.rightDown = g_right.load(std::memory_order_relaxed);

        const auto lp = g_leftPresses.load(std::memory_order_relaxed);
        const auto rp = g_rightPresses.load(std::memory_order_relaxed);
        g_state.leftPressed = lp > g_seenLeft;
        g_state.rightPressed = rp > g_seenRight;
        if (g_state.leftPressed) g_seenLeft = lp;
        if (g_state.rightPressed) g_seenRight = rp;

        g_state.wheel = g_wheel.exchange(0.0f, std::memory_order_relaxed);
        g_state.valid = g_valid.load(std::memory_order_relaxed);
        g_leftConsumed = false;
        g_rightConsumed = false;
        g_wheelConsumed = false;
    }

    const State& state() { return g_state; }

    bool leftClickAvailable() { return g_state.leftPressed && !g_leftConsumed; }
    void consumeLeftClick() { g_leftConsumed = true; }
    bool rightClickAvailable() { return g_state.rightPressed && !g_rightConsumed; }
    void consumeRightClick() { g_rightConsumed = true; }

    float wheelAvailable() { return g_wheelConsumed ? 0.0f : g_state.wheel; }
    void consumeWheel() { g_wheelConsumed = true; }

    void setMouse(float guiX, float guiY) {
        g_mouseX.store(guiX, std::memory_order_relaxed);
        g_mouseY.store(guiY, std::memory_order_relaxed);
        g_mouseEvents.fetch_add(1, std::memory_order_relaxed);
    }

    void setButtons(bool left, bool right) {
        const bool prevLeft = g_left.exchange(left, std::memory_order_relaxed);
        const bool prevRight = g_right.exchange(right, std::memory_order_relaxed);
        if (left && !prevLeft) g_leftPresses.fetch_add(1, std::memory_order_relaxed);
        if (right && !prevRight) g_rightPresses.fetch_add(1, std::memory_order_relaxed);
        g_mouseEvents.fetch_add(1, std::memory_order_relaxed);
    }

    void setLeftButton(bool down) {
        const bool prev = g_left.exchange(down, std::memory_order_relaxed);
        if (down && !prev) g_leftPresses.fetch_add(1, std::memory_order_relaxed);
        g_mouseEvents.fetch_add(1, std::memory_order_relaxed);
    }

    void setRightButton(bool down) {
        const bool prev = g_right.exchange(down, std::memory_order_relaxed);
        if (down && !prev) g_rightPresses.fetch_add(1, std::memory_order_relaxed);
        g_mouseEvents.fetch_add(1, std::memory_order_relaxed);
    }

    void syncButtons(bool left, bool right) {
        g_left.store(left, std::memory_order_relaxed);
        g_right.store(right, std::memory_order_relaxed);
    }

    void addWheel(float delta) {
        g_wheel.fetch_add(delta, std::memory_order_relaxed);
    }

    void setValid(bool v) { g_valid.store(v, std::memory_order_relaxed); }

    void useHookInput(bool on) {
        const bool was = g_hookInput.exchange(on, std::memory_order_relaxed);
        if (on && !was) {
            // Start from "up": the hook only reports transitions, so a stale
            // "down" would look like a press forever.
            setLeftButton(false);
        }
    }

    bool hookInputActive() { return g_hookInput.load(std::memory_order_relaxed); }

    void setScaleFactors(float guiScale, float uiScale) {
        g_guiScale.store(guiScale > 0.01f ? guiScale : 1.0f, std::memory_order_relaxed);
        g_uiScale.store(uiScale > 0.01f ? uiScale : 1.0f, std::memory_order_relaxed);
    }

    void setMousePixels(int clientX, int clientY) {
        // CLIENT pixels -> game GUI units -> DESIGN units. The draw layer applies
        // exactly the inverse for its own coordinates, which is what keeps a
        // click on the cell it was drawn over.
        const float gs = g_guiScale.load(std::memory_order_relaxed);
        const float ui = g_uiScale.load(std::memory_order_relaxed);
        setMouse(static_cast<float>(clientX) / gs / ui,
                 static_cast<float>(clientY) / gs / ui);
    }

    void setBlockedRect(float x, float y, float w, float h) {
        g_blockX.store(x, std::memory_order_relaxed);
        g_blockY.store(y, std::memory_order_relaxed);
        g_blockW.store(w, std::memory_order_relaxed);
        g_blockH.store(h, std::memory_order_relaxed);
        g_blockActive.store(true, std::memory_order_relaxed);
    }

    void clearBlockedRect() {
        g_blockActive.store(false, std::memory_order_relaxed);
    }

    bool blockedRectActive() {
        return g_blockActive.load(std::memory_order_relaxed);
    }

    bool pointInBlockedRect(float designX, float designY) {
        if (!blockedRectActive()) return false;
        const float x = g_blockX.load(std::memory_order_relaxed);
        const float y = g_blockY.load(std::memory_order_relaxed);
        const float w = g_blockW.load(std::memory_order_relaxed);
        const float h = g_blockH.load(std::memory_order_relaxed);
        return designX >= x && designX < x + w && designY >= y &&
               designY < y + h;
    }

    bool pointInBlockedRectClient(int clientX, int clientY) {
        const float gs = g_guiScale.load(std::memory_order_relaxed);
        const float ui = g_uiScale.load(std::memory_order_relaxed);
        return pointInBlockedRect(static_cast<float>(clientX) / gs / ui,
                                  static_cast<float>(clientY) / gs / ui);
    }

    void setTextInputActive(bool on) {
        g_textInput.store(on, std::memory_order_relaxed);
    }

    bool textInputActive() {
        return g_textInput.load(std::memory_order_relaxed);
    }

    void setGameScreenActive(bool on) {
        g_gameScreen.store(on, std::memory_order_relaxed);
    }

    bool gameScreenActive() {
        return g_gameScreen.load(std::memory_order_relaxed);
    }

    void pushKey(int vk, bool down) {
        {
            std::scoped_lock lock(g_keyMutex);
            if (g_keys.size() >= kMaxQueue) g_keys.pop_front();
            g_keys.emplace_back(vk, down);
        }
        g_keyEvents.fetch_add(1, std::memory_order_relaxed);
    }

    bool popKey(int& vk, bool& down) {
        std::scoped_lock lock(g_keyMutex);
        if (g_keys.empty()) return false;
        vk = g_keys.front().first;
        down = g_keys.front().second;
        g_keys.pop_front();
        return true;
    }

    void pushChar(std::uint32_t codepoint) {
        std::scoped_lock lock(g_keyMutex);
        if (g_chars.size() >= kMaxQueue) g_chars.pop_front();
        g_chars.push_back(codepoint);
    }

    bool popChar(std::uint32_t& codepoint) {
        std::scoped_lock lock(g_keyMutex);
        if (g_chars.empty()) return false;
        codepoint = g_chars.front();
        g_chars.pop_front();
        return true;
    }

    const char* sourceName() { return g_source.load(std::memory_order_relaxed); }
    void setSourceName(const char* name) { g_source.store(name, std::memory_order_relaxed); }

    std::uint64_t keyEventCount() { return g_keyEvents.load(std::memory_order_relaxed); }
    std::uint64_t mouseEventCount() { return g_mouseEvents.load(std::memory_order_relaxed); }
    std::uint64_t leftPressTotal() { return g_leftPresses.load(std::memory_order_relaxed); }
    std::uint64_t rightPressTotal() { return g_rightPresses.load(std::memory_order_relaxed); }

    std::string keyName(int vk) {
        if (vk == 0) return "none";
        switch (vk) {
            case VK_INSERT: return "Insert";
            case VK_DELETE: return "Delete";
            case VK_HOME: return "Home";
            case VK_END: return "End";
            case VK_PRIOR: return "PageUp";
            case VK_NEXT: return "PageDown";
            case VK_LBUTTON: return "MouseLeft";
            case VK_RBUTTON: return "MouseRight";
            case VK_SHIFT: return "Shift";
            case VK_CONTROL: return "Ctrl";
            case VK_MENU: return "Alt";
            case VK_SPACE: return "Space";
            case VK_TAB: return "Tab";
            case VK_RETURN: return "Enter";
            case VK_BACK: return "Backspace";
            case VK_ESCAPE: return "Escape";
            case VK_UP: return "Up";
            case VK_DOWN: return "Down";
            case VK_LEFT: return "Left";
            case VK_RIGHT: return "Right";
            default: break;
        }
        if (vk >= '0' && vk <= '9') return std::string(1, static_cast<char>(vk));
        if (vk >= 'A' && vk <= 'Z') return std::string(1, static_cast<char>(vk));
        if (vk >= VK_F1 && vk <= VK_F24) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "F%d", vk - VK_F1 + 1);
            return buf;
        }
        char buf[16];
        std::snprintf(buf, sizeof(buf), "0x%02X", vk);
        return buf;
    }

} // namespace mc::gameinput
