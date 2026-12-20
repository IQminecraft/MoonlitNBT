//
// Moonlit Client - Code Builder UI pack supply (retail)
//
#include "codebuilder_pack_install.hpp"

#include "codebuilder_pack.hpp"

#include "../core/log.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <vector>

namespace mc::cbpack {
    namespace {

        std::mutex        g_mutex;
        std::atomic<bool> g_installedThisSession{false};
        // Cached success: after one healthy check (already installed or
        // just written) later calls return without touching the disk.
        // Failures are not cached, so fixing the cause and pressing
        // Open again retries.
        bool              g_done{false};
        InstallResult     g_doneResult{};

        // ---------------------------------------------------------- files
        // Same helpers as education.cpp's pack code, kept separate so
        // the Education gate/UUID/package-family assumptions cannot
        // leak into the retail path (and vice versa).

        std::wstring widen(const char* s) {
            if (!s || !*s) return {};
            const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
            if (n <= 0) return {};
            std::wstring out(static_cast<std::size_t>(n - 1), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s, -1, out.data(), n);
            return out;
        }

        std::string narrow(const std::wstring& s) {
            if (s.empty()) return {};
            const int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1,
                                              nullptr, 0, nullptr, nullptr);
            if (n <= 0) return {};
            std::string out(static_cast<std::size_t>(n - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, out.data(), n,
                                nullptr, nullptr);
            return out;
        }

        bool fileExists(const std::wstring& path) {
            return GetFileAttributesW(path.c_str()) !=
                   INVALID_FILE_ATTRIBUTES;
        }

        bool isDirectory(const std::wstring& path) {
            const DWORD attr = GetFileAttributesW(path.c_str());
            return attr != INVALID_FILE_ATTRIBUTES &&
                   (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
        }

        bool ensureDirectory(const std::wstring& path) {
            if (path.empty()) return false;
            const DWORD attr = GetFileAttributesW(path.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES) {
                return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
            }
            const auto slash = path.find_last_of(L"\\/");
            if (slash != std::wstring::npos && slash > 2) {
                if (!ensureDirectory(path.substr(0, slash))) return false;
            }
            if (CreateDirectoryW(path.c_str(), nullptr)) return true;
            return GetLastError() == ERROR_ALREADY_EXISTS;
        }

        bool writeAll(const std::wstring& path, const void* data,
                      std::size_t size) {
            HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                   nullptr);
            if (h == INVALID_HANDLE_VALUE) return false;
            const auto* p = static_cast<const std::uint8_t*>(data);
            std::size_t left = size;
            bool ok = true;
            while (left != 0) {
                DWORD wrote = 0;
                const DWORD chunk = static_cast<DWORD>(
                    std::min<std::size_t>(left, 1u << 20));
                if (!WriteFile(h, p, chunk, &wrote, nullptr) || wrote == 0) {
                    ok = false;
                    break;
                }
                p += wrote;
                left -= wrote;
            }
            CloseHandle(h);
            return ok;
        }

        std::string readText(const std::wstring& path) {
            FILE* f = _wfopen(path.c_str(), L"rb");
            if (!f) return {};
            std::string out;
            char buf[4096];
            for (;;) {
                const std::size_t n = std::fread(buf, 1, sizeof(buf), f);
                if (n == 0) break;
                out.append(buf, n);
            }
            std::fclose(f);
            return out;
        }

        std::wstring envDir(const wchar_t* name) {
            wchar_t buf[MAX_PATH]{};
            const DWORD n = GetEnvironmentVariableW(name, buf, MAX_PATH);
            if (n == 0 || n >= MAX_PATH) return {};
            return buf;
        }

        std::wstring exeDirectory() {
            wchar_t exe[MAX_PATH]{};
            if (GetModuleFileNameW(nullptr, exe, MAX_PATH) == 0) return {};
            std::wstring dir(exe);
            const auto slash = dir.find_last_of(L"\\/");
            if (slash == std::wstring::npos) return {};
            dir.resize(slash);
            return dir;
        }

        // ------------------------------------------------- layout resolve
        struct Layout {
            std::wstring              packRoot;    // ...\resource_packs\<folder>
            std::vector<std::wstring> globalPaths; // global_resource_packs.json(s)
            const char*               kind{""};
        };

        // GDK layout under a "Minecraft Bedrock" data root: pack under
        // Users\Shared, one global file per signed-in user folder.
        bool gdkLayout(const std::wstring& dataRoot, const char* kind,
                       Layout& out) {
            const std::wstring users = dataRoot + L"\\Users";
            if (!isDirectory(users)) return false;
            out.packRoot = users +
                           L"\\Shared\\games\\com.mojang\\resource_packs\\" +
                           widen(kPackFolder);
            out.kind = kind;
            WIN32_FIND_DATAW fd{};
            HANDLE search =
                FindFirstFileW((users + L"\\*").c_str(), &fd);
            if (search != INVALID_HANDLE_VALUE) {
                do {
                    const std::wstring name = fd.cFileName;
                    if (name == L"." || name == L".." || name == L"Shared")
                        continue;
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
                        continue;
                    const std::wstring minecraftpe =
                        users + L"\\" + name +
                        L"\\games\\com.mojang\\minecraftpe";
                    // Only folders the game has actually used for a
                    // user (options.txt etc. live there); never invent
                    // a user folder.
                    if (!isDirectory(minecraftpe)) continue;
                    out.globalPaths.push_back(
                        minecraftpe + L"\\global_resource_packs.json");
                } while (FindNextFileW(search, &fd) != 0);
                FindClose(search);
            }
            return true;
        }

        bool resolveLayout(Layout& out, std::string& why) {
            // 1. LeviLauncher instance: data root next to the exe.
            // Retail uses "Minecraft Bedrock", Preview uses
            // "Minecraft Bedrock Preview" (verified 2026-12-20 on the
            // 1.27.0.22 instance; the retail name alone left Preview
            // with no pack and no global entry). Only the running
            // instance's own root exists next to its exe, so trying
            // both cannot cross-install.
            const std::wstring exeDir = exeDirectory();
            if (!exeDir.empty()) {
                if (gdkLayout(exeDir + L"\\Minecraft Bedrock Preview",
                              "LeviLauncher Preview", out)) {
                    return true;
                }
                if (gdkLayout(exeDir + L"\\Minecraft Bedrock",
                              "LeviLauncher", out)) {
                    return true;
                }
            }
            // 2. Standard GDK install (same two root names).
            const std::wstring appData = envDir(L"APPDATA");
            if (!appData.empty()) {
                if (gdkLayout(appData + L"\\Minecraft Bedrock Preview",
                              "%APPDATA% Minecraft Bedrock Preview", out)) {
                    return true;
                }
                if (gdkLayout(appData + L"\\Minecraft Bedrock",
                              "%APPDATA% Minecraft Bedrock", out)) {
                    return true;
                }
            }
            // 3. Legacy UWP package.
            const std::wstring local = envDir(L"LOCALAPPDATA");
            if (!local.empty()) {
                const std::wstring comMojang =
                    local +
                    L"\\Packages\\Microsoft.MinecraftUWP_8wekyb3d8bbwe"
                    L"\\LocalState\\games\\com.mojang";
                if (isDirectory(comMojang)) {
                    out.packRoot = comMojang + L"\\resource_packs\\" +
                                   widen(kPackFolder);
                    out.globalPaths = {
                        comMojang +
                        L"\\minecraftpe\\global_resource_packs.json"};
                    out.kind = "UWPパッケージ";
                    return true;
                }
            }
            why = "通常版のデータフォルダ (Minecraft Bedrock\\Users / "
                  "UWP com.mojang) が見つかりません";
            return false;
        }

        // ---------------------------------------------- pack verification
        // Same strictness as education.cpp: the folder must contain
        // exactly the embedded files (contents.json generated to match),
        // because a contents.json that disagrees with the folder gets
        // the pack rejected.
        std::string expectedContentsJson() {
            std::string out = "{\n  \"content\": [\n";
            bool first = true;
            for (std::size_t i = 0; i < kFileCount; ++i) {
                if (!first) out += ",\n";
                first = false;
                out += "    { \"path\": \"";
                out += kFiles[i].path;
                out += "\" }";
            }
            out += "\n  ],\n  \"version\": 1\n}\n";
            return out;
        }

        bool embeddedFileMatches(const std::wstring& path, const File& f) {
            const std::string installed = readText(path);
            return installed.size() == f.size &&
                   std::memcmp(installed.data(), f.data, f.size) == 0;
        }

        std::wstring relativePath(const File& f) {
            std::wstring relative = widen(f.path);
            std::replace(relative.begin(), relative.end(), L'/', L'\\');
            return relative;
        }

        bool isEmbeddedPath(const std::wstring& relative) {
            if (relative == L"contents.json") return true;
            for (std::size_t i = 0; i < kFileCount; ++i) {
                if (relativePath(kFiles[i]) == relative) return true;
            }
            return false;
        }

        void collectStrayFiles(const std::wstring& root,
                               const std::wstring& relative,
                               std::vector<std::wstring>& out) {
            WIN32_FIND_DATAW fd{};
            const std::wstring pattern =
                root + L"\\" +
                (relative.empty() ? std::wstring{} : relative + L"\\") + L"*";
            HANDLE search = FindFirstFileW(pattern.c_str(), &fd);
            if (search == INVALID_HANDLE_VALUE) return;
            do {
                const std::wstring name = fd.cFileName;
                if (name == L"." || name == L"..") continue;
                const std::wstring child =
                    relative.empty() ? name : relative + L"\\" + name;
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    collectStrayFiles(root, child, out);
                } else if (!isEmbeddedPath(child)) {
                    out.push_back(root + L"\\" + child);
                }
            } while (FindNextFileW(search, &fd) != 0);
            FindClose(search);
        }

        bool packUpToDate(const std::wstring& root) {
            if (!fileExists(root + L"\\manifest.json")) return false;
            for (std::size_t i = 0; i < kFileCount; ++i) {
                if (!embeddedFileMatches(root + L"\\" + relativePath(kFiles[i]),
                                         kFiles[i]))
                    return false;
            }
            if (readText(root + L"\\contents.json") != expectedContentsJson())
                return false;
            std::vector<std::wstring> strays;
            collectStrayFiles(root, {}, strays);
            return strays.empty();
        }

        struct PackWrite {
            bool        ok{false};
            int         written{0};
            int         removed{0};
            std::string why;
        };

        // Writes the embedded pack, leaving the folder containing
        // exactly it. Only files that differ are rewritten.
        PackWrite materializePack(const std::wstring& root) {
            PackWrite r;
            if (!ensureDirectory(root)) {
                r.why = "パックフォルダーを作成できません: " + narrow(root);
                return r;
            }
            for (std::size_t i = 0; i < kFileCount; ++i) {
                const File& f = kFiles[i];
                const std::wstring relative = relativePath(f);
                const auto slash = relative.find_last_of(L'\\');
                if (slash != std::wstring::npos &&
                    !ensureDirectory(root + L"\\" +
                                     relative.substr(0, slash))) {
                    r.why = std::format("{} のフォルダーを作成できません",
                                        f.path);
                    return r;
                }
                const std::wstring path = root + L"\\" + relative;
                if (embeddedFileMatches(path, f)) continue;
                if (!writeAll(path, f.data, f.size)) {
                    r.why = std::format("{} を書き込めません", f.path);
                    return r;
                }
                ++r.written;
            }
            const std::wstring contentsPath = root + L"\\contents.json";
            const std::string contents = expectedContentsJson();
            if (readText(contentsPath) != contents) {
                if (!writeAll(contentsPath, contents.data(), contents.size())) {
                    r.why = "contents.json を書き込めません";
                    return r;
                }
                ++r.written;
            }
            std::vector<std::wstring> strays;
            collectStrayFiles(root, {}, strays);
            for (const auto& stray : strays) {
                if (DeleteFileW(stray.c_str())) {
                    ++r.removed;
                    log::info("CodeBuilder UIパック: 含まれないファイルを"
                              "削除しました: {}",
                              narrow(stray));
                } else {
                    log::warn("CodeBuilder UIパック: 含まれないファイルを"
                              "削除できません: {} (error {})",
                              narrow(stray), GetLastError());
                }
            }
            r.ok = true;
            return r;
        }

        // ------------------------------------------------ global entry
        bool globalHasPack(const std::wstring& path) {
            return readText(path).find(kPackId) != std::string::npos;
        }

        // Appends our entry, preserving every existing entry byte for
        // byte (same insertion as education.cpp). A file that exists
        // but does not look like a JSON array is NOT overwritten.
        bool installGlobalEntry(const std::wstring& path, bool& wrote,
                                std::string& why) {
            wrote = false;
            if (!ensureDirectory(path.substr(0, path.find_last_of(L"\\/")))) {
                why = "minecraftpe フォルダーを作成できません: " +
                      narrow(path);
                return false;
            }
            std::string text = readText(path);
            if (text.find(kPackId) != std::string::npos) return true;

            const std::string entry =
                "  {\n"
                "    \"pack_id\": \"" + std::string(kPackId) + "\",\n"
                "    \"version\": [ " +
                std::to_string(kPackVersion[0]) + ", " +
                std::to_string(kPackVersion[1]) + ", " +
                std::to_string(kPackVersion[2]) + " ]\n"
                "  }";

            const auto close = text.rfind(']');
            if (close == std::string::npos) {
                // Missing/empty file: create a fresh array. Non-empty
                // content without a closing bracket is not ours to
                // destroy.
                const bool onlySpace =
                    text.find_first_not_of(" \t\r\n") == std::string::npos;
                if (!onlySpace) {
                    why = "global_resource_packs.json がJSON配列の形で"
                          "ないため書き換えませんでした: " +
                          narrow(path);
                    return false;
                }
                text = "[\n" + entry + "\n]\n";
            } else {
                if (text.find('[') == std::string::npos) {
                    why = "global_resource_packs.json がJSON配列の形で"
                          "ないため書き換えませんでした: " +
                          narrow(path);
                    return false;
                }
                std::size_t p = close;
                while (p > 0 && (text[p - 1] == ' ' || text[p - 1] == '\t' ||
                                 text[p - 1] == '\r' || text[p - 1] == '\n')) {
                    --p;
                }
                const bool emptyArray = p > 0 && text[p - 1] == '[';
                text.insert(close,
                            (emptyArray ? "\n" : ",\n") + entry + "\n");
            }
            if (!writeAll(path, text.data(), text.size())) {
                why = "global_resource_packs.json を書き込めません: " +
                      narrow(path);
                return false;
            }
            wrote = true;
            return true;
        }

    } // namespace

    bool installedThisSession() {
        return g_installedThisSession.load(std::memory_order_relaxed);
    }

    InstallResult ensureInstalled() {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_done) return g_doneResult;

        InstallResult r;
        Layout layout;
        std::string why;
        if (!resolveLayout(layout, why)) {
            r.detail = why;
            log::warn("CodeBuilder UIパック: {}", why);
            return r;
        }
        if (layout.globalPaths.empty()) {
            r.detail = "ユーザーフォルダー (Users\\<id>\\games\\com.mojang"
                       "\\minecraftpe) が無いため global_resource_packs.json "
                       "を登録できません。一度サインインしてから再試行"
                       "してください";
            log::warn("CodeBuilder UIパック: {}", r.detail);
            return r;
        }

        const bool packOk = packUpToDate(layout.packRoot);
        bool globalsOk = true;
        for (const auto& path : layout.globalPaths) {
            if (!globalHasPack(path)) globalsOk = false;
        }
        if (packOk && globalsOk) {
            r.state = InstallState::AlreadyInstalled;
            r.detail = narrow(layout.packRoot);
            log::info("CodeBuilder UIパック: 配置済みです ({}, {})",
                      layout.kind, r.detail);
            g_done = true;
            g_doneResult = r;
            return r;
        }

        const bool existedBefore =
            fileExists(layout.packRoot + L"\\manifest.json") || globalsOk;
        if (!packOk) {
            const PackWrite w = materializePack(layout.packRoot);
            if (!w.ok) {
                r.detail = w.why;
                log::warn("CodeBuilder UIパック: {}", w.why);
                return r;
            }
            r.wrote = r.wrote || w.written > 0 || w.removed > 0;
            log::info("CodeBuilder UIパック: パックを書き込みました "
                      "({} ファイル, 余分なファイル {} 件削除, {})",
                      w.written, w.removed, narrow(layout.packRoot));
        }
        for (const auto& path : layout.globalPaths) {
            bool wrote = false;
            if (!installGlobalEntry(path, wrote, why)) {
                r.detail = why;
                log::warn("CodeBuilder UIパック: {}", why);
                return r;
            }
            if (wrote) {
                r.wrote = true;
                log::info("CodeBuilder UIパック: global_resource_packs.json "
                          "へ登録しました: {}",
                          narrow(path));
            }
        }
        if (!packUpToDate(layout.packRoot)) {
            r.detail = "書き込み後の検証に失敗しました: " +
                       narrow(layout.packRoot);
            log::warn("CodeBuilder UIパック: {}", r.detail);
            return r;
        }

        r.state = InstallState::InstalledNeedsRestart;
        r.detail = narrow(layout.packRoot);
        g_installedThisSession.store(true, std::memory_order_relaxed);
        log::warn("CodeBuilder UIパック: {}しました ({}, {})。"
                  "パックの適用は次回起動時です。Code Builder画面を"
                  "開くにはゲームを再起動してください",
                  existedBefore ? "修復" : "配置", layout.kind, r.detail);
        g_done = true;
        g_doneResult = r;
        return r;
    }

} // namespace mc::cbpack
