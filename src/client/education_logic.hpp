#pragma once
//
// Moonlit Client - pure logic for the Education "Play" overlay
// ------------------------------------------------------------
// Kept separate from education.cpp so the tests can exercise the version gate
// and the one-shot click latch without linking the game/UI layer.
//
#include <cstdint>
#include <string>
#include <string_view>

namespace mc::edu::logic {

    // Parses the first four numeric components of a version string. The game's
    // FileVersion for Education is "1.26.34.0"; the store package is
    // "1.26.3400.0" and must NOT be accepted as the same build.
    struct Version {
        int parts[4]{};
        int count{0};
    };

    [[nodiscard]] inline Version parseVersion(std::string_view s) noexcept {
        Version v{};
        std::size_t i = 0;
        while (i < s.size() && v.count < 4) {
            while (i < s.size() && (s[i] < '0' || s[i] > '9')) ++i;
            if (i >= s.size()) break;
            int n = 0;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
                if (n < 1000000) n = n * 10 + (s[i] - '0');
                ++i;
            }
            v.parts[v.count++] = n;
        }
        return v;
    }

    // True only for the executable's FileVersion 1.26.34.0. The package
    // version 1.26.3400.0 parses as {1,26,3400,0} and is explicitly rejected.
    [[nodiscard]] inline bool isEducationVersion(std::string_view s) noexcept {
        const Version v = parseVersion(s);
        return v.count >= 4 && v.parts[0] == 1 && v.parts[1] == 26 &&
               v.parts[2] == 34 && v.parts[3] == 0;
    }

    // A press is accepted only once until finish() is called. After a
    // successful action the button stays locked for `cooldownMs`; a failed
    // action also gets a short lock so a held mouse button cannot retry every
    // frame.
    class ClickLatch {
    public:
        enum class State { Idle, Busy, Cooldown };

        [[nodiscard]] bool beginPress(std::uint64_t nowMs) noexcept {
            if (state_ == State::Cooldown) {
                if (nowMs < untilMs_) return false;
                state_ = State::Idle;
            }
            if (state_ != State::Idle) return false;
            state_ = State::Busy;
            return true;
        }

        void finish(std::uint64_t nowMs, bool success) noexcept {
            if (state_ != State::Busy) return;
            state_ = State::Cooldown;
            untilMs_ = nowMs + (success ? 700u : 300u);
        }

        [[nodiscard]] State state() const noexcept { return state_; }
        [[nodiscard]] bool busy() const noexcept { return state_ == State::Busy; }
        [[nodiscard]] bool cooling(std::uint64_t nowMs) const noexcept {
            return state_ == State::Cooldown && nowMs < untilMs_;
        }

        void reset() noexcept {
            state_ = State::Idle;
            untilMs_ = 0;
        }

    private:
        State         state_{State::Idle};
        std::uint64_t untilMs_{0};
    };

    // Normalizes a pack-relative path for comparison: '/' separators and
    // lower-case. The embedded file table uses '/', a Win32 directory walk
    // returns '\', and Windows file names compare case-insensitively -- the
    // three are the same file to the game, so they must be the same here too.
    [[nodiscard]] inline std::string normalizeRelativePath(std::string s) noexcept {
        for (auto& c : s) {
            if (c == '\\') {
                c = '/';
            } else if (c >= 'A' && c <= 'Z') {
                c = static_cast<char>(c + ('a' - 'A'));
            }
        }
        return s;
    }

    struct Rect {
        float x{}, y{}, w{}, h{};
        [[nodiscard]] bool contains(float px, float py) const noexcept {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };

    // The button sits in the bottom-right corner, away from the addon's
    // debug-screen Play button (top-right, 40x25) so one click cannot hit both.
    [[nodiscard]] inline Rect buttonRect(float screenW, float screenH) noexcept {
        constexpr float kWidth = 104.0f;
        constexpr float kHeight = 26.0f;
        constexpr float kMargin = 18.0f;
        const float w = screenW > 220.0f ? screenW : 854.0f;
        const float h = screenH > 120.0f ? screenH : 480.0f;
        return Rect{w - kWidth - kMargin, h - kHeight - kMargin, kWidth, kHeight};
    }

} // namespace mc::edu::logic
