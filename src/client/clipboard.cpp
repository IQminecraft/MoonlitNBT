//
// Moonlit NBT Client - clipboard text (see clipboard.hpp)
//
#include "clipboard.hpp"

#include <windows.h>

#include <cstring>

namespace mc::clipboard {
    namespace {

        std::wstring widen(const std::string& utf8) {
            if (utf8.empty()) return {};
            const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                              static_cast<int>(utf8.size()), nullptr, 0);
            if (n <= 0) return {};
            std::wstring out(static_cast<std::size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                out.data(), n);
            return out;
        }

        std::string narrow(const std::wstring& w) {
            if (w.empty()) return {};
            const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(),
                                              static_cast<int>(w.size()), nullptr, 0,
                                              nullptr, nullptr);
            if (n <= 0) return {};
            std::string out(static_cast<std::size_t>(n), '\0');
            WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                out.data(), n, nullptr, nullptr);
            return out;
        }

        // The clipboard is a shared, single-owner resource: OpenClipboard fails
        // whenever another process is using it, which is routine. Retry briefly
        // instead of reporting a failure the user would see as a bug.
        bool openWithRetry() {
            for (int i = 0; i < 10; ++i) {
                if (OpenClipboard(nullptr)) return true;
                Sleep(20);
            }
            return false;
        }

    } // namespace

    bool setText(const std::string& utf8) {
        if (utf8.empty()) return false;

        const std::wstring w = widen(utf8);
        if (w.empty()) return false;

        if (!openWithRetry()) return false;

        bool ok = false;
        if (EmptyClipboard()) {
            const std::size_t bytes = (w.size() + 1) * sizeof(wchar_t);
            HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
            if (h) {
                void* dst = GlobalLock(h);
                if (dst) {
                    std::memcpy(dst, w.c_str(), bytes);
                    GlobalUnlock(h);
                    // On success the clipboard owns the block; do not free it.
                    if (SetClipboardData(CF_UNICODETEXT, h)) {
                        ok = true;
                    } else {
                        GlobalFree(h);
                    }
                } else {
                    GlobalFree(h);
                }
            }
        }
        CloseClipboard();
        return ok;
    }

    std::string getText() {
        if (!openWithRetry()) return {};

        std::string out;
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (h) {
            const auto* p = static_cast<const wchar_t*>(GlobalLock(h));
            if (p) {
                out = narrow(std::wstring(p));
                GlobalUnlock(h);
            }
        }
        CloseClipboard();
        return out;
    }

} // namespace mc::clipboard
