//
// Moonlit Client - Education 1.26.34.0 direct "Play" overlay
//
#include "education.hpp"

#include "education_logic.hpp"
#include "education_pack.hpp"
#include "game.hpp"
#include "game_profile.hpp"
#include "sig.hpp"

#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "overlay.hpp"
#include "draw/draw.hpp"
#include "draw/input.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>

namespace mc::edu {
    namespace {
        // ---- verified Education 1.26.34.0 identifiers -------------------
        // `game::va()` takes preferred-base FILE VAs, not RVAs.
        constexpr std::uintptr_t kPreferredBase     = 0x140000000ull;
        constexpr std::uintptr_t kUiSceneRenderRva  = 0x7AC00D0;
        constexpr std::uintptr_t kUiContextCtorRva  = 0x30B8C40;
        constexpr std::uintptr_t kCiVtableRva       = 0xCC6C210;
        constexpr std::uintptr_t kSceneStackVtableRva = 0xCC2A8E0;
        constexpr std::uintptr_t kSceneStackEmptyRva  = 0x7A79F50;
        constexpr std::uintptr_t kSceneStackSizeRva   = 0x7A79F60;
        constexpr std::uintptr_t kSceneStackPopRva    = 0x7A7B000;
        constexpr std::uintptr_t kCiVtable          = kPreferredBase + kCiVtableRva;
        constexpr std::uintptr_t kSceneStackVtable  = kPreferredBase + kSceneStackVtableRva;
        constexpr std::uintptr_t kSceneStackEmpty   = kPreferredBase + kSceneStackEmptyRva;
        constexpr std::uintptr_t kSceneStackSize    = kPreferredBase + kSceneStackSizeRva;
        constexpr std::uintptr_t kSceneStackPop     = kPreferredBase + kSceneStackPopRva;
        constexpr std::ptrdiff_t kCiSceneStack      = 0x5C8;

        // First bytes of the close function (push rbp; push r15; push r14;
        // push r13; push r12; push rsi; push rdi; push rbx; sub rsp,0x198;
        // lea rbp,[rsp+0x80]). A match proves this is still the function whose
        // body was decoded, not an arbitrary neighbouring address.
        constexpr std::uint8_t kPopPrologue[] = {
            0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56,
            0x57, 0x53, 0x48, 0x81, 0xEC, 0x98, 0x01, 0x00, 0x00,
            0x48, 0x8D, 0xAC, 0x24, 0x80,
        };

        constexpr std::uint8_t kEmptyBytes[] = {
            0x48, 0x8B, 0x41, 0x18, 0x48, 0x3B, 0x41, 0x20, 0x0F, 0x94, 0xC0, 0xC3,
        };
        constexpr std::uint8_t kSizeBytes[] = {
            0x48, 0x63, 0x81, 0x88, 0x00, 0x00, 0x00, 0xC3,
        };

        bool          g_initialized{false};
        bool          g_build{false};
        void*         g_ci{};
        bool          g_ciValidated{false};
        void*         g_sceneStack{};
        std::string   g_rejectReason;
        std::string   g_detectDetail;

        bool          g_shouldShow{false};
        bool          g_hovered{false};
        bool          g_pendingClose{false};
        logic::ClickLatch g_latch;
        std::uint64_t g_lastClickMs{0};
        std::string   g_lastResult{"not pressed"};

        [[nodiscard]] std::uintptr_t rvaOf(const void* p) {
            const auto& mod = mem::mainModule();
            if (!mod.valid() || !p) return 0;
            return reinterpret_cast<std::uintptr_t>(p) -
                   reinterpret_cast<std::uintptr_t>(mod.base);
        }

        [[nodiscard]] bool bytesAre(const void* p, const std::uint8_t* expected,
                                    std::size_t n) {
            if (!p || !mem::isReadable(p, n)) return false;
            return std::memcmp(p, expected, n) == 0;
        }

        template <typename T>
        [[nodiscard]] bool readAt(const void* p, T& out) {
            const auto v = mem::tryRead<T>(p);
            if (!v) return false;
            out = *v;
            return true;
        }

        // ------------------------------------------------- resource pack files
        std::wstring widen(const char* s) {
            if (!s || !*s) return {};
            const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
            if (n <= 0) return {};
            std::wstring out(static_cast<std::size_t>(n - 1), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s, -1, out.data(), n);
            return out;
        }

        bool fileExists(const std::wstring& path) {
            const DWORD attr = GetFileAttributesW(path.c_str());
            return attr != INVALID_FILE_ATTRIBUTES;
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

        bool writeAll(const std::wstring& path, const void* data, std::size_t size) {
            HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) return false;
            const auto* p = static_cast<const std::uint8_t*>(data);
            std::size_t left = size;
            bool ok = true;
            while (left != 0) {
                DWORD wrote = 0;
                const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(left, 1u << 20));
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

        // The package full name is
        //   <Name>_<Version>_<Arch>__<PublisherId>
        // and the package family name is <Name>_<PublisherId>. The install
        // directory is a stable way to derive it without linking appmodel.
        std::wstring packageFamily() {
            wchar_t exe[MAX_PATH]{};
            if (GetModuleFileNameW(nullptr, exe, MAX_PATH) != 0) {
                std::wstring dir(exe);
                const auto slash = dir.find_last_of(L"\\/");
                if (slash != std::wstring::npos) dir.resize(slash);
                const auto leaf = dir.find_last_of(L"\\/");
                const std::wstring folder =
                    leaf == std::wstring::npos ? dir : dir.substr(leaf + 1);
                const auto first = folder.find(L'_');
                const auto last = folder.rfind(L'_');
                if (first != std::wstring::npos && last != std::wstring::npos &&
                    last > first) {
                    return folder.substr(0, first) + L"_" + folder.substr(last + 1);
                }
            }
            return L"Microsoft.MinecraftEducationEdition_8wekyb3d8bbwe";
        }

        std::wstring comMojangDir() {
            wchar_t local[MAX_PATH]{};
            const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
            if (n == 0 || n >= MAX_PATH) return {};
            std::wstring path(local);
            path += L"\\Packages\\";
            path += packageFamily();
            path += L"\\LocalState\\games\\com.mojang";
            if (fileExists(path)) return path;
            // The hard-coded family is only a fallback for an unusual install.
            path = std::wstring(local) +
                   L"\\Packages\\Microsoft.MinecraftEducationEdition_8wekyb3d8bbwe"
                   L"\\LocalState\\games\\com.mojang";
            return fileExists(path) ? path : std::wstring{};
        }

        std::wstring packRoot() {
            const auto root = comMojangDir();
            if (root.empty()) return {};
            return root + L"\\resource_packs\\" + widen(pack::kPackFolder);
        }

        std::wstring globalPacksPath() {
            const auto root = comMojangDir();
            if (root.empty()) return {};
            return root + L"\\minecraftpe\\global_resource_packs.json";
        }

        bool globalHasPack() {
            const auto path = globalPacksPath();
            if (path.empty()) return false;
            return readText(path).find(pack::kPackId) != std::string::npos;
        }

        bool packInstalled() {
            const auto root = packRoot();
            if (root.empty()) return false;
            if (!fileExists(root + L"\\manifest.json")) return false;
            return globalHasPack();
        }

        bool installGlobalEntry() {
            const auto path = globalPacksPath();
            if (path.empty()) return false;
            if (!ensureDirectory(path.substr(0, path.find_last_of(L"\\/")))) return false;

            std::string text = readText(path);
            if (text.find(pack::kPackId) != std::string::npos) return true;

            const std::string entry =
                "  {\n"
                "    \"pack_id\": \"" + std::string(pack::kPackId) + "\",\n"
                "    \"version\": [ 1, 0, 0 ]\n"
                "  }";

            const auto close = text.rfind(']');
            if (close == std::string::npos) {
                text = "[\n" + entry + "\n]\n";
            } else {
                std::size_t p = close;
                while (p > 0 && (text[p - 1] == ' ' || text[p - 1] == '\t' ||
                                 text[p - 1] == '\r' || text[p - 1] == '\n')) {
                    --p;
                }
                const bool emptyArray = p > 0 && text[p - 1] == '[';
                text.insert(close, (emptyArray ? "\n" : ",\n") + entry + "\n");
            }
            return writeAll(path, text.data(), text.size());
        }

        bool installPackFiles() {
            const auto root = packRoot();
            if (root.empty() || !ensureDirectory(root)) return false;
            for (std::size_t i = 0; i < pack::kFileCount; ++i) {
                const auto& f = pack::kFiles[i];
                std::wstring rel = widen(f.path);
                std::replace(rel.begin(), rel.end(), L'/', L'\\');
                const auto slash = rel.find_last_of(L'\\');
                if (slash != std::wstring::npos) {
                    if (!ensureDirectory(root + L"\\" + rel.substr(0, slash))) return false;
                }
                if (!writeAll(root + L"\\" + rel, f.data, f.size)) return false;
            }
            return true;
        }

        // File checks are cached for two seconds: the render detour asks every
        // frame, and a file read per frame is unnecessary.
        bool packInstalledCached() {
            static bool cached = false;
            static std::uint64_t checkedAt = 0;
            const std::uint64_t now = GetTickCount64();
            if (checkedAt != 0 && now - checkedAt < 2000) return cached;
            cached = packInstalled();
            checkedAt = now;
            return cached;
        }

        bool installPack() {
            if (!installPackFiles()) {
                log::warn("edu: リソースパック本体を書き込めませんでした");
                return false;
            }
            if (!installGlobalEntry()) {
                log::warn("edu: global_resource_packs.json を更新できませんでした");
                return false;
            }
            return packInstalled();
        }

        // Every signature the overlay itself uses. A version alone is not
        // enough: a patched / repacked executable could keep the version string
        // and move the renderer.
        void detect() {
            g_build = logic::isEducationVersion(game::moduleVersion());
            if (!g_build) {
                g_detectDetail = std::format("version '{}' is not Education 1.26.34.0",
                                             game::moduleVersion());
                return;
            }

            const auto* ui = sig::address("UIScene::render");
            const auto* ctor = sig::address("MinecraftUIRenderContext::ctor");
            const std::uintptr_t uiRva = rvaOf(ui);
            const std::uintptr_t ctorRva = rvaOf(ctor);
            if (!ui || uiRva != kUiSceneRenderRva) {
                g_detectDetail = std::format("UIScene::render RVA {:#x} != {:#x}",
                                             uiRva, kUiSceneRenderRva);
                g_build = false;
                return;
            }
            if (!ctor || ctorRva != kUiContextCtorRva) {
                g_detectDetail = std::format("UI context ctor RVA {:#x} != {:#x}",
                                             ctorRva, kUiContextCtorRva);
                g_build = false;
                return;
            }
            if (game::uiProfile().id != "1.26.34.00") {
                g_detectDetail = "UI profile is not Education 1.26.34.00";
                g_build = false;
                return;
            }

            g_detectDetail = "Education 1.26.34.0 UI signatures verified";
        }

        // Reads and validates the live SceneStack member. This is read-only;
        // no game function is called here.
        bool validateSceneStack(void* ci, std::string* why) {
            const auto reject = [&](std::string reason) {
                if (why) *why = std::move(reason);
                return false;
            };
            if (!ci || mem::inMainModule(ci)) return reject("ClientInstance is null/module");

            void* vt = nullptr;
            if (!readAt(ci, vt) || !vt) {
                return reject("ClientInstance vtable unreadable");
            }
            void* expectedCi = game::va(kCiVtable);
            if (!expectedCi || vt != expectedCi) {
                return reject(std::format("ClientInstance vtable {:#x} != {:#x}",
                                          rvaOf(vt), kCiVtableRva));
            }

            void* stack = nullptr;
            if (!readAt(static_cast<std::uint8_t*>(ci) + kCiSceneStack, stack) ||
                !stack || mem::inMainModule(stack)) {
                return reject("SceneStack pointer missing");
            }
            void* svt = nullptr;
            if (!readAt(stack, svt) || !svt) {
                return reject("SceneStack vtable unreadable");
            }
            void* expectedStack = game::va(kSceneStackVtable);
            if (!expectedStack || svt != expectedStack) {
                return reject(std::format("SceneStack vtable {:#x} != {:#x}",
                                          rvaOf(svt), kSceneStackVtableRva));
            }

            void** table = static_cast<void**>(svt);
            void* empty = nullptr;
            void* size = nullptr;
            if (!readAt(table + 32, empty) || !readAt(table + 33, size) ||
                empty != game::va(kSceneStackEmpty) ||
                size != game::va(kSceneStackSize)) {
                return reject("SceneStack empty/size slots moved");
            }
            if (!bytesAre(game::va(kSceneStackEmpty), kEmptyBytes, sizeof(kEmptyBytes)) ||
                !bytesAre(game::va(kSceneStackSize), kSizeBytes, sizeof(kSizeBytes))) {
                return reject("SceneStack empty/size bytes changed");
            }
            if (!bytesAre(game::va(kSceneStackPop), kPopPrologue,
                          sizeof(kPopPrologue))) {
                return reject("SceneStack close function bytes changed");
            }

            // The scene vector must be internally consistent. The close call is
            // refused when the vector is empty, so no policy is guessed.
            void* begin = nullptr;
            void* end = nullptr;
            void* cap = nullptr;
            if (!readAt(static_cast<std::uint8_t*>(stack) + 0x18, begin) ||
                !readAt(static_cast<std::uint8_t*>(stack) + 0x20, end) ||
                !readAt(static_cast<std::uint8_t*>(stack) + 0x28, cap)) {
                return reject("SceneStack vector unreadable");
            }
            if (!begin && !end && !cap) {
                // A default-constructed/empty SceneStack is represented by three
                // null pointers. That is a valid state on the start screen.
                return true;
            }
            if (!begin || !end || !cap || begin > end || end > cap) {
                return reject("SceneStack vector is inconsistent");
            }
            const auto bytes = static_cast<std::uintptr_t>(
                static_cast<std::uint8_t*>(end) - static_cast<std::uint8_t*>(begin));
            if (bytes % 0x20 != 0) return reject("SceneStack element stride changed");
            if (bytes > 0x4000) return reject("SceneStack vector is implausibly large");
            return true;
        }

        [[nodiscard]] HWND gameWindow() {
            static HWND cached = nullptr;
            static std::uint64_t cachedAt = 0;
            const std::uint64_t now = GetTickCount64();
            if (cached && IsWindow(cached) && now - cachedAt < 2000) return cached;
            cached = nullptr;
            cachedAt = now;

            struct Ctx {
                DWORD pid;
                HWND  best;
                LONG  area;
            } ctx{GetCurrentProcessId(), nullptr, 0};
            EnumWindows(
                [](HWND hwnd, LPARAM lp) -> BOOL {
                    auto* c = reinterpret_cast<Ctx*>(lp);
                    DWORD pid = 0;
                    GetWindowThreadProcessId(hwnd, &pid);
                    if (pid != c->pid || !IsWindowVisible(hwnd)) return TRUE;
                    RECT rc{};
                    if (!GetClientRect(hwnd, &rc)) return TRUE;
                    const LONG area = (rc.right - rc.left) * (rc.bottom - rc.top);
                    if (area > c->area) {
                        c->area = area;
                        c->best = hwnd;
                    }
                    return TRUE;
                },
                reinterpret_cast<LPARAM>(&ctx));
            cached = ctx.best ? ctx.best : GetForegroundWindow();
            return cached;
        }

        [[nodiscard]] logic::Rect currentButtonRect() {
            const auto screen = draw::virtualScreen();
            return logic::buttonRect(screen.w, screen.h);
        }

        void release() {
            g_ci = nullptr;
            g_sceneStack = nullptr;
            g_ciValidated = false;
            g_pendingClose = false;
            g_latch.reset();
            g_shouldShow = false;
            g_hovered = false;
        }
    } // namespace

    void initialize() {
        if (g_initialized) return;
        g_initialized = true;
        detect();
        if (g_build) {
            log::info("edu: {} (UIScene::render={:#x}, ctor={:#x})",
                      g_detectDetail, kUiSceneRenderRva, kUiContextCtorRva);
        } else {
            log::info("edu: Play ボタンは無効です ({})", g_detectDetail);
        }
    }

    bool observeClientInstance(void* ci) {
        if (!g_build || !ci) return false;
        if (g_ciValidated && ci == g_ci) return true;

        std::string why;
        if (!validateSceneStack(ci, &why)) {
            if (why != g_rejectReason) {
                g_rejectReason = why;
                log::warn("edu: ClientInstance/SceneStack を検証できません: {}", why);
            }
            return false;
        }
        void* stack = nullptr;
        (void)readAt(static_cast<std::uint8_t*>(ci) + kCiSceneStack, stack);
        g_ci = ci;
        g_sceneStack = stack;
        g_ciValidated = true;
        g_rejectReason.clear();
        log::info("edu: ClientInstance={:p} SceneStack={:p} (vtable {:#x}) を検証しました",
                  ci, stack, kSceneStackVtableRva);
        return true;
    }

    bool detected() { return g_build; }

    bool ready() { return g_build; }

    void noteWorldFrame() {
        // The install button is independent of the world state. Kept as a
        // no-op because the render bridge calls it from the scene detour.
    }

    void beginUiFrame(void* screenContext) {
        (void)screenContext;
        if (!ready()) return;

        g_shouldShow = !packInstalledCached();
        if (!g_shouldShow) {
            g_hovered = false;
            static bool s_installedLogged = false;
            if (!s_installedLogged) {
                s_installedLogged = true;
                log::info("edu: アドオンは既に導入済みのため Play ボタンは非表示です");
            }
            return;
        }

        draw::refreshMetrics();
        static bool s_firstFrameLogged = false;
        if (!s_firstFrameLogged) {
            s_firstFrameLogged = true;
            const auto vs = draw::virtualScreen();
            const auto r = logic::buttonRect(vs.w, vs.h);
            log::info("edu: 初回描画 frame: screen={:.0f}x{:.0f} design={:.0f}x{:.0f} "
                      "button=({:.0f},{:.0f},{:.0f},{:.0f}) guiScale={:.2f} uiScale={:.2f}",
                      draw::screen().w, draw::screen().h, vs.w, vs.h, r.x, r.y, r.w, r.h,
                      draw::guiScale(), draw::uiScale());
        }
        gameinput::setScaleFactors(draw::guiScale(), draw::uiScale());
        if (HWND hwnd = gameWindow()) {
            POINT pt{};
            if (GetCursorPos(&pt) && ScreenToClient(hwnd, &pt)) {
                gameinput::setMousePixels(pt.x, pt.y);
            }
        }
        const bool down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        gameinput::setLeftButton(down);
        gameinput::beginFrame();

        const auto& in = gameinput::state();
        const auto rect = currentButtonRect();
        g_hovered = in.valid && rect.contains(in.mouseX, in.mouseY);
        if (g_hovered && in.leftPressed) {
            const std::uint64_t now = GetTickCount64();
            if (g_latch.beginPress(now)) {
                g_pendingClose = true;
                g_lastClickMs = now;
                log::info("edu: Play ボタン押下 (mouse {:.1f},{:.1f})",
                          in.mouseX, in.mouseY);
            }
        }
    }

    void draw() {
        if (!g_shouldShow || !ready()) return;
        const auto r = currentButtonRect();
        const draw::Rect rect{r.x, r.y, r.w, r.h};
        const auto a = draw::Color::rgba(0xF2F5FAFF);
        const auto bg = draw::Color::rgba(g_pendingClose ? 0x2E7D32F2 : (g_hovered ? 0x1E88E5F2
                                                                                   : 0x1F2937F2));
        const auto border = draw::Color::rgba(g_hovered ? 0x90CAF9FF : 0x5B6777FF);
        draw::fillRect(rect, bg);
        draw::strokeRect(rect, border, 1.0f);
        draw::text(draw::Rect{rect.x, rect.y + 3.0f, rect.w, rect.h - 6.0f}, "Play",
                   a, 10.0f, draw::Align::Center);
        draw::text(draw::Rect{rect.x - 92.0f, rect.y + 4.0f, 86.0f, rect.h - 8.0f},
                   "Education", draw::Color::rgba(0xB8C4D4FF), 8.0f,
                   draw::Align::Right);
    }

    void endUiFrame() {
        if (!g_pendingClose) return;
        g_pendingClose = false;
        const std::uint64_t now = GetTickCount64();
        const bool ok = installPack();
        g_latch.finish(now, ok);
        g_lastResult = ok ? "addon installed; restart required"
                          : "addon install failed";
        if (ok) {
            g_shouldShow = false;
            ui::ok("Education アドオンを追加しました。ゲームを再起動してください。");
            log::info("edu: アドオン本体と global_resource_packs.json を書き込みました "
                      "(次回起動で適用)");
        } else {
            ui::fail("Education アドオンの追加に失敗しました (ログ参照)");
        }
    }

    bool closeCurrentScreen() {
        if (!g_build) {
            log::warn("edu: Play は無効です (Education 1.26.34.0 ではない)");
            return false;
        }
        if (!g_ci || !g_ciValidated) {
            log::warn("edu: Play を実行できません (ClientInstance 未検証)");
            return false;
        }

        std::string why;
        if (!validateSceneStack(g_ci, &why)) {
            log::warn("edu: Play 直前に SceneStack 検証が失敗しました: {}", why);
            g_ciValidated = false;
            return false;
        }
        void* stack = nullptr;
        (void)readAt(static_cast<std::uint8_t*>(g_ci) + kCiSceneStack, stack);
        g_sceneStack = stack;
        if (!stack) return false;

        void* begin = nullptr;
        void* end = nullptr;
        if (!readAt(static_cast<std::uint8_t*>(stack) + 0x18, begin) ||
            !readAt(static_cast<std::uint8_t*>(stack) + 0x20, end)) {
            log::warn("edu: SceneStack の scene vector を読めません");
            return false;
        }
        if (!begin && !end) {
            log::info("edu: SceneStack が空のため Play は何もしません");
            return false;
        }
        if (!begin || !end || begin > end) {
            log::warn("edu: SceneStack の scene vector を読めません");
            return false;
        }
        const auto scenes = static_cast<std::size_t>(
            static_cast<std::uint8_t*>(end) - static_cast<std::uint8_t*>(begin)) / 0x20;
        if (scenes == 0) {
            log::info("edu: SceneStack が空のため Play は何もしません");
            return false;
        }

        using PopFn = bool (*)(void*, int*, bool, void*);
        auto* fn = reinterpret_cast<PopFn>(game::va(kSceneStackPop));
        if (!fn) return false;
        int count = 1;
        // The fourth argument is only inspected when its byte at +0x28 is 1;
        // zeroed storage keeps the call free of any C++ object ABI assumptions.
        alignas(16) std::uint8_t result[0x40]{};
        log::info("edu: SceneStack::close 呼び出し (stack={:p}, scenes={}, count=1, "
                  "force=false, fn RVA {:#x})", stack, scenes, kSceneStackPopRva);
        const bool ok = fn(stack, &count, false, result);
        log::info("edu: SceneStack::close 結果 = {} (残り count={})", ok, count);
        return ok;
    }

    std::string status() {
        if (!g_build) return std::format("Education addon button: off ({})", g_detectDetail);
        return packInstalledCached()
                   ? "Education addon button: installed (hidden)"
                   : "Education addon button: ready to install";
    }

    void shutdown() {
        release();
        g_initialized = false;
        g_build = false;
        g_detectDetail.clear();
        g_rejectReason.clear();
    }

} // namespace mc::edu
