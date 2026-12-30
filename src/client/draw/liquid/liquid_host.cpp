//
// Moonlit Client - Liquid GUI host integration (see header)
//
#include "liquid_host.hpp"

#include "../../../core/funchook.hpp"
#include "../../../core/log.hpp"
#include "../../binds.hpp"
#include "../../draw/input.hpp"
#include "../../draw/render_bridge.hpp"
#include "../../modules/clickgui.hpp"
#include "../../modules/flatlayers_module.hpp"
#include "../../modules/hud.hpp"
#include "../../modules/module.hpp"
#include "../../version.hpp"
#include "../draw.hpp"
#include "liquid_glue.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace mc::liquidhost {
    namespace {

        struct SettingEntry {
            int settingIndex{-1};  // into module->settings()
            std::wstring label;
            std::wstring description;
            liquid::UiSetting ui{};
            bool boolMirror{false};
            bool boolLast{false};
            float floatMirror{0.0f};
            float floatLast{0.0f};
        };

        struct Entry {
            modules::IModule* module{};
            // Mirror of the module's enabled state. The Present
            // thread flips this through UiItem::toggle_value; frame()
            // on the game thread applies it to the module. `last`
            // is the value frame() last reconciled, which is how a
            // Liquid-side flip is told apart from an external change
            // (keybind / .bind / config), which flows the other way.
            bool mirror{false};
            bool last{false};
            // Pseudo-row: "ArrayList" in Visual, toggling the HUD
            // module's Show ArrayList setting (it is not a module of
            // its own, so without this row it vanished from the list
            // when the old detail page went away).
            bool arrayListRow{false};
            std::string  id;
            std::wstring label;
            std::wstring description;
            std::wstring actionLabel;
            std::vector<std::unique_ptr<SettingEntry>> settings;
            std::vector<liquid::UiSetting> uiSettings;  // stable after build
        };

        liquid::LiquidGlue g_glue;
        bool g_installTried{false};
        bool g_tableBuilt{false};
        bool g_fallbackLogged{false};
        // Which shell the panel currently belongs to. The Present
        // callback tags queued clicks with it so a click made
        // in-world is never applied with menu semantics (or the
        // reverse) if the scene changes before the game thread
        // consumes it.
        std::atomic<bool> g_panelMenu{false};
        std::atomic<bool> g_pendingMenu{false};
        std::atomic<bool> g_pendingRight{false};
        std::atomic<int> g_pendingAction{-1};   // flat index, -2 = close
        std::atomic<int> g_pendingSetting{-1};
        bool g_menuCloseRequest{false};
        // Keybind capture (game thread): module + setting being bound.
        modules::IModule* g_captureModule{nullptr};
        int g_captureSetting{-1};
        bool g_hudVisible{false};
        std::uint64_t g_hudSignature{0};
        bool g_hudSignatureValid{false};
        std::uint64_t g_lastSliderApplyMs{0};

        std::vector<std::unique_ptr<Entry>> g_entries;
        std::vector<std::vector<liquid::UiItem>> g_chunks;
        std::vector<std::wstring> g_categoryLabels;
        std::vector<liquid::UiCategory> g_categories;
        std::vector<Entry*> g_flat;

        std::wstring widen(const std::string& utf8) {
            if (utf8.empty()) return {};
            const int n = MultiByteToWideChar(
                CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                nullptr, 0);
            if (n <= 0) return {};
            std::wstring out(static_cast<std::size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                static_cast<int>(utf8.size()), out.data(), n);
            return out;
        }

        void buildSettings(Entry& entry) {
            modules::IModule* m = entry.module;
            if (!m) return;
            auto& settings = m->settings();
            for (int i = 0; i < static_cast<int>(settings.size()); ++i) {
                const modules::Setting& s = settings[static_cast<std::size_t>(i)];
                // The ArrayList pseudo-row shows only the ArrayList
                // settings of the HUD module.
                if (entry.arrayListRow &&
                    s.name.rfind("ArrayList", 0) != 0 &&
                    s.name != "Show ArrayList")
                    continue;
                auto se = std::make_unique<SettingEntry>();
                se->settingIndex = i;
                se->label = widen(s.name);
                se->description = widen(s.description);
                se->ui.label = se->label.c_str();
                se->ui.description = se->description.c_str();
                if (!s.bindName.empty() || s.isKeybind) {
                    se->ui.kind = liquid::UiSetting::Keybind;
                } else {
                    switch (s.type) {
                        case modules::SettingType::Bool:
                            se->ui.kind = liquid::UiSetting::Bool;
                            se->boolMirror = se->boolLast = s.asBool();
                            se->ui.bool_value = &se->boolMirror;
                            break;
                        case modules::SettingType::Int:
                        case modules::SettingType::Float:
                            se->ui.kind = liquid::UiSetting::Slider;
                            se->floatMirror = se->floatLast =
                                s.type == modules::SettingType::Int
                                    ? static_cast<float>(s.asInt())
                                    : s.asFloat();
                            se->ui.slider_value = &se->floatMirror;
                            se->ui.slider_min = static_cast<float>(s.minValue);
                            se->ui.slider_max = static_cast<float>(s.maxValue);
                            break;
                        case modules::SettingType::Enum:
                            se->ui.kind = liquid::UiSetting::Enum;
                            break;
                        case modules::SettingType::Action:
                            se->ui.kind = liquid::UiSetting::Action;
                            break;
                    }
                }
                entry.settings.push_back(std::move(se));
            }
            // UiSetting copies for the Present thread. bool/slider
            // pointers still aim at the SettingEntry mirrors (heap
            // stable); label/description aim at the entry strings.
            entry.uiSettings.reserve(entry.settings.size());
            for (auto& se : entry.settings) entry.uiSettings.push_back(se->ui);
        }

        std::unique_ptr<Entry> makeEntry(modules::IModule* m, bool arrayListRow) {
            auto entry = std::make_unique<Entry>();
            entry->module = m;
            entry->arrayListRow = arrayListRow;
            if (arrayListRow) {
                auto* hud = modules::HudModule::instance();
                entry->mirror = entry->last = hud && hud->showArrayList();
                entry->id = "ArrayList";
                entry->label = L"ArrayList";
                entry->description =
                    L"有効なモジュール名の一覧 (HUD の Show ArrayList)";
            } else {
                entry->mirror = entry->last = m->enabled();
                entry->id = m->name();
                entry->label = widen(m->name());
                std::string desc = m->description();
                if (!m->preWorldBadge().empty()) {
                    if (!desc.empty()) desc += " ";
                    desc += "(" + m->preWorldBadge() + ")";
                }
                if (m->requiresWorld())
                    desc += " (ワールド入場後に使用できます)";
                entry->description = widen(desc);
                if (m == modules::ClickGui::instance())
                    entry->actionLabel = L"Insert";
                else if (m->pressToOpen())
                    entry->actionLabel = L"OPEN";
                else if (m->actionButton())
                    entry->actionLabel = L"RUN";
            }
            buildSettings(*entry);
            return entry;
        }

        void buildTable() {
            g_entries.clear();
            g_chunks.clear();
            g_categoryLabels.clear();
            g_categories.clear();
            g_flat.clear();

            auto& mgr = modules::ModuleMgr::get();
            for (int ci = 0; ci < modules::categoryCount(); ++ci) {
                const auto category = static_cast<modules::Category>(ci);
                const auto& mods = mgr.inCategory(category);
                if (mods.empty()) continue;
                std::vector<liquid::UiItem> items;
                items.reserve(mods.size() + 1);
                auto pushEntry = [&](std::unique_ptr<Entry> entry) {
                    liquid::UiItem item{};
                    item.id = entry->id.c_str();
                    item.label = entry->label.c_str();
                    item.description = entry->description.c_str();
                    modules::IModule* m = entry->module;
                    if (!entry->arrayListRow &&
                        (m->pressToOpen() || m->actionButton() ||
                         m == modules::ClickGui::instance())) {
                        item.kind = liquid::UiItem::Action;
                        item.toggle_value = nullptr;
                    } else {
                        item.kind = liquid::UiItem::Toggle;
                        item.toggle_value = &entry->mirror;
                    }
                    item.slider_value = nullptr;
                    item.slider_min = 0.0f;
                    item.slider_max = 0.0f;
                    item.settings = entry->uiSettings.empty()
                                        ? nullptr
                                        : entry->uiSettings.data();
                    item.setting_count = entry->uiSettings.size();
                    item.action_label = entry->actionLabel.empty()
                                            ? nullptr
                                            : entry->actionLabel.c_str();
                    item.custom_height =
                        (!entry->arrayListRow && m)
                            ? m->customSettingsHeight()
                            : 0.0f;
                    items.push_back(item);
                    g_flat.push_back(entry.get());
                    g_entries.push_back(std::move(entry));
                };
                for (modules::IModule* m : mods) {
                    pushEntry(makeEntry(m, false));
                    // ArrayList row right after HUD in Visual.
                    if (m == modules::HudModule::instance())
                        pushEntry(makeEntry(m, true));
                }
                g_categoryLabels.push_back(
                    widen(modules::categoryName(category)));
                g_chunks.push_back(std::move(items));
            }
            g_categories.reserve(g_chunks.size());
            for (std::size_t i = 0; i < g_chunks.size(); ++i) {
                liquid::UiCategory cat{};
                cat.label = g_categoryLabels[i].c_str();
                cat.items = g_chunks[i].data();
                cat.item_count = g_chunks[i].size();
                g_categories.push_back(cat);
            }
            g_tableBuilt = true;
            log::info("liquid: モジュール表を構築 ({} 件 / {} カテゴリ)",
                      g_flat.size(), g_categories.size());
        }

        // ------------------------------------------------ overlay sink
        // mc::draw commands (game units) -> Liquid overlay snapshot
        // (design units). Batches accumulate within one host frame
        // token; an identical replayed batch (menu flushText replay)
        // is dropped by hash.
        std::mutex g_overlayMutex;
        liquid::LiquidGlue::OverlaySnapshot g_overlayBuild;
        std::uint64_t g_overlayToken{0};
        std::uint64_t g_overlaySeenToken{0};
        std::uint64_t g_lastBatchHash{0};

        std::uint64_t batchHash(const std::vector<draw::Command>& cmds) {
            std::uint64_t h = 1469598103934665603ull;
            auto mix = [&h](const void* data, std::size_t size) {
                const auto* bytes = static_cast<const unsigned char*>(data);
                for (std::size_t i = 0; i < size; ++i) {
                    h ^= bytes[i];
                    h *= 1099511628211ull;
                }
            };
            for (const auto& c : cmds) {
                mix(&c.kind, sizeof(c.kind));
                mix(&c.rect, sizeof(c.rect));
                mix(&c.color, sizeof(c.color));
                mix(&c.size, sizeof(c.size));
                mix(&c.radius, sizeof(c.radius));
                mix(c.text.data(), c.text.size());
            }
            return h;
        }

        void overlaySink(const std::vector<draw::Command>& cmds,
                         float uiScale, bool hasItems) {
            if (cmds.empty() && !hasItems) return;
            const float inv = uiScale > 0.01f ? 1.0f / uiScale : 1.0f;
            std::scoped_lock lock(g_overlayMutex);
            if (g_overlaySeenToken != g_overlayToken) {
                g_overlaySeenToken = g_overlayToken;
                g_overlayBuild = {};
                g_lastBatchHash = 0;
            }
            const std::uint64_t hash = batchHash(cmds);
            if (hash == g_lastBatchHash && !cmds.empty()) return;
            g_lastBatchHash = hash;
            if (hasItems) g_overlayBuild.has_items = true;
            for (const auto& c : cmds) {
                if (c.kind == draw::Command::Kind::Fill) {
                    liquid::LiquidGlue::OverlayRect r;
                    r.x = c.rect.x * inv; r.y = c.rect.y * inv;
                    r.w = c.rect.w * inv; r.h = c.rect.h * inv;
                    r.radius = c.radius * inv;
                    r.fill[0] = c.color.r; r.fill[1] = c.color.g;
                    r.fill[2] = c.color.b; r.fill[3] = c.color.a;
                    r.overlay = c.overlay;
                    g_overlayBuild.rects.push_back(r);
                } else if (c.kind == draw::Command::Kind::Text) {
                    liquid::LiquidGlue::OverlayText t;
                    t.x = c.rect.x * inv; t.y = c.rect.y * inv;
                    t.w = c.rect.w * inv; t.h = c.rect.h * inv;
                    t.size = c.size * inv;
                    t.align = c.align == draw::Align::Center ? 1
                              : c.align == draw::Align::Right ? 2 : 0;
                    t.color[0] = c.color.r; t.color[1] = c.color.g;
                    t.color[2] = c.color.b; t.color[3] = c.color.a;
                    t.overlay = c.overlay;
                    t.text = widen(c.text);
                    g_overlayBuild.texts.push_back(std::move(t));
                }
            }
            g_glue.set_overlay(g_overlayBuild);
        }

        void nextOverlayFrame() {
            std::scoped_lock lock(g_overlayMutex);
            ++g_overlayToken;
        }

        void ensureInstalled() {
            if (g_installTried) return;
            g_installTried = true;
            if (!g_tableBuilt) buildTable();
            draw::setLiquidSink(overlaySink);
            log::info("liquid: Present フック設置を開始");
            (void)hook::initialize();
            g_glue.set_categories(g_categories.data(), g_categories.size());
            const bool ok = g_glue.install(
                [](const char* message) { log::info("{}", message); },
                [](int flatIndex, bool rightClick, int settingIndex) {
                    g_pendingMenu.store(
                        g_panelMenu.load(std::memory_order_acquire),
                        std::memory_order_release);
                    g_pendingRight.store(rightClick,
                                         std::memory_order_release);
                    g_pendingSetting.store(settingIndex,
                                           std::memory_order_release);
                    g_pendingAction.store(flatIndex,
                                          std::memory_order_release);
                });
            if (ok) {
                log::info("liquid: Present フック設置 (Liquid UI 有効)");
            } else {
                log::warn("liquid: Present フック設置に失敗 "
                          "(旧UIは廃盤のため表示なし)");
            }
        }

        void applySettingClick(Entry& entry, int settingUiIndex,
                               bool menuContext, bool rightClick) {
            if (settingUiIndex < 0 ||
                static_cast<std::size_t>(settingUiIndex) >= entry.settings.size())
                return;
            SettingEntry& se =
                *entry.settings[static_cast<std::size_t>(settingUiIndex)];
            modules::IModule* m = entry.module;
            if (!m || se.settingIndex < 0 ||
                static_cast<std::size_t>(se.settingIndex) >= m->settings().size())
                return;
            modules::Setting& s =
                m->settings()[static_cast<std::size_t>(se.settingIndex)];
            if (s.requiresWorld && !renderbridge::inWorld()) {
                log::info("liquid: {} はワールド内のみです", s.name);
                return;
            }
            if (!s.bindName.empty()) {
                if (rightClick) {
                    binds::set(s.bindName, 0);
                    log::info("liquid: {} のキーバインドを解除", s.name);
                } else {
                    g_captureModule = m;
                    g_captureSetting = se.settingIndex;
                    log::info("liquid: {} のキー入力待ち", s.name);
                }
                return;
            }
            if (s.isKeybind) {
                if (rightClick) {
                    s.setInt(0);
                    log::info("liquid: {} のキーバインドを解除", m->name());
                } else {
                    g_captureModule = m;
                    g_captureSetting = se.settingIndex;
                    log::info("liquid: {} のキー入力待ち", m->name());
                }
                return;
            }
            (void)menuContext;
            if (rightClick) s.stepDown();
            else s.stepUp();
            log::info("liquid: {}.{} = {}", m->name(), s.name, s.valueText());
        }

        void applyAction(int flatIndex, bool menuContext, bool rightClick,
                         int settingIndex) {
            if (flatIndex == -2) {  // close button
                if (menuContext) {
                    g_menuCloseRequest = true;
                } else if (auto* gui = modules::ClickGui::instance()) {
                    gui->setEnabled(false);
                }
                return;
            }
            if (flatIndex < 0 ||
                static_cast<std::size_t>(flatIndex) >= g_flat.size())
                return;
            Entry& entry = *g_flat[static_cast<std::size_t>(flatIndex)];
            modules::IModule* m = entry.module;
            if (!m) return;
            if (settingIndex >= 0) {
                applySettingClick(entry, settingIndex, menuContext, rightClick);
                return;
            }
            if (rightClick) return;  // right click opens detail in the UI
            if (menuContext &&
                (m == modules::ClickGui::instance() || m->pressToOpen())) {
                // Cannot run from the menu; the detail view is
                // already open (label click) or this was the pill:
                // nothing to do, settings stay editable in Liquid.
                log::info("liquid: {} はメニューでは実行できません "
                          "(設定は詳細で編集可)", m->name());
            } else if (m == modules::ClickGui::instance()) {
                m->setEnabled(false);
            } else if (m->pressToOpen()) {
                if (auto* gui = modules::ClickGui::instance())
                    gui->openPressToOpen(*m);
            } else if (m->actionButton()) {
                m->setEnabled(true);
            }
        }

        void applyPendingAction() {
            if (const int action =
                    g_pendingAction.exchange(-1, std::memory_order_acq_rel);
                action != -1)
                applyAction(action,
                            g_pendingMenu.load(std::memory_order_acquire),
                            g_pendingRight.load(std::memory_order_acquire),
                            g_pendingSetting.load(std::memory_order_acquire));
        }

        void syncMirrors(bool menuContext) {
            (void)menuContext;
            const std::uint64_t nowMs = GetTickCount64();
            const bool sliderDue = nowMs - g_lastSliderApplyMs >= 150 ||
                                   !gameinput::state().leftDown;
            for (auto& owned : g_entries) {
                Entry& e = *owned;
                modules::IModule* m = e.module;
                if (!m) continue;
                // Module toggle mirror.
                if (e.arrayListRow) {
                    auto* hud = modules::HudModule::instance();
                    const bool current = hud && hud->showArrayList();
                    if (e.mirror != e.last) {
                        if (auto* s = m->findSetting("Show ArrayList"))
                            s->setBool(e.mirror);
                        log::info("liquid: ArrayList を {}",
                                  e.mirror ? "有効" : "無効");
                        e.last = e.mirror;
                    } else if (current != e.mirror) {
                        e.mirror = current;
                        e.last = e.mirror;
                    }
                } else if (!m->pressToOpen() && !m->actionButton() &&
                           m != modules::ClickGui::instance()) {
                    if (e.mirror != e.last) {
                        if (m->requiresWorld() && !renderbridge::inWorld()) {
                            log::info("liquid: {} はワールド入場後に使用できます",
                                      m->name());
                            e.mirror = m->enabled();
                        } else {
                            m->setEnabled(e.mirror);
                            log::info("liquid: {} を {}", m->name(),
                                      m->enabled() ? "有効" : "無効");
                        }
                        e.last = e.mirror;
                    } else if (m->enabled() != e.mirror) {
                        e.mirror = m->enabled();
                        e.last = e.mirror;
                    }
                }
                // Setting mirrors.
                for (auto& seOwned : e.settings) {
                    SettingEntry& se = *seOwned;
                    if (se.settingIndex < 0 ||
                        static_cast<std::size_t>(se.settingIndex) >=
                            m->settings().size())
                        continue;
                    modules::Setting& s =
                        m->settings()[static_cast<std::size_t>(se.settingIndex)];
                    if (se.ui.kind == liquid::UiSetting::Bool) {
                        if (se.boolMirror != se.boolLast) {
                            s.setBool(se.boolMirror);
                            log::info("liquid: {}.{} = {}", m->name(), s.name,
                                      s.valueText());
                            se.boolLast = se.boolMirror;
                        } else if (s.asBool() != se.boolMirror) {
                            se.boolMirror = s.asBool();
                            se.boolLast = se.boolMirror;
                        }
                    } else if (se.ui.kind == liquid::UiSetting::Slider) {
                        const float current =
                            s.type == modules::SettingType::Int
                                ? static_cast<float>(s.asInt())
                                : s.asFloat();
                        if (std::fabs(se.floatMirror - se.floatLast) > 1e-6f) {
                            if (sliderDue) {
                                if (s.type == modules::SettingType::Int) {
                                    const int step = static_cast<int>(
                                        std::lround(s.step < 1.0 ? 1.0 : s.step));
                                    int v = static_cast<int>(
                                        std::lround(se.floatMirror));
                                    if (step > 1)
                                        v = static_cast<int>(
                                                std::lround(
                                                    static_cast<double>(v) / step)) *
                                            step;
                                    s.setInt(v);
                                    se.floatMirror = static_cast<float>(s.asInt());
                                } else {
                                    float v = se.floatMirror;
                                    if (s.step > 0.0)
                                        v = static_cast<float>(
                                            std::round(v / s.step) * s.step);
                                    s.setFloat(v);
                                    se.floatMirror = s.asFloat();
                                }
                                se.floatLast = se.floatMirror;
                                g_lastSliderApplyMs = nowMs;
                            }
                        } else if (std::fabs(current - se.floatMirror) > 1e-6f) {
                            se.floatMirror = current;
                            se.floatLast = current;
                        }
                    }
                }
            }
            // Refresh value buffers + disabled flags under the UI lock.
            g_glue.with_ui_lock([] {
                for (auto& owned : g_entries) {
                    Entry& e = *owned;
                    modules::IModule* m = e.module;
                    if (!m) continue;
                    for (std::size_t i = 0; i < e.settings.size() &&
                                            i < e.uiSettings.size(); ++i) {
                        SettingEntry& se = *e.settings[i];
                        liquid::UiSetting& ui = e.uiSettings[i];
                        if (se.settingIndex < 0 ||
                            static_cast<std::size_t>(se.settingIndex) >=
                                m->settings().size())
                            continue;
                        const modules::Setting& s = m->settings()
                            [static_cast<std::size_t>(se.settingIndex)];
                        ui.disabled =
                            s.requiresWorld && !renderbridge::inWorld();
                        std::string value;
                        if (!s.bindName.empty()) {
                            value = (g_captureModule == m &&
                                     g_captureSetting == se.settingIndex)
                                        ? "<press key>"
                                        : gameinput::keyName(
                                              binds::get(s.bindName));
                        } else if (s.isKeybind) {
                            value = (g_captureModule == m &&
                                     g_captureSetting == se.settingIndex)
                                        ? "<press key>"
                                        : gameinput::keyName(s.asInt());
                        } else if (se.ui.kind == liquid::UiSetting::Slider) {
                            // Live mirror value while dragging.
                            char buf[64];
                            if (s.type == modules::SettingType::Int) {
                                if (s.intLabel) {
                                    value = s.intLabel(static_cast<int>(
                                        std::lround(se.floatMirror)));
                                }
                                if (value.empty())
                                    std::snprintf(buf, sizeof(buf), "%d",
                                                  static_cast<int>(
                                                      std::lround(
                                                          se.floatMirror)));
                                else
                                    buf[0] = '\0';
                            } else {
                                std::snprintf(buf, sizeof(buf), "%.2f",
                                              static_cast<double>(
                                                  se.floatMirror));
                            }
                            if (value.empty()) value = buf;
                        } else {
                            value = s.valueText();
                        }
                        const std::wstring wide = widen(value);
                        const std::size_t n = std::min(
                            wide.size(),
                            sizeof(ui.value) / sizeof(ui.value[0]) - 1);
                        std::memcpy(ui.value, wide.data(),
                                    n * sizeof(wchar_t));
                        ui.value[n] = L'\0';
                    }
                    // Custom editor height can change (FlatLayers rows).
                    for (auto& chunk : g_chunks) {
                        for (auto& item : chunk) {
                            if (item.id == e.id.c_str() && !e.arrayListRow)
                                item.custom_height = m->customSettingsHeight();
                        }
                    }
                }
            });
        }

        void feedHud() {
            auto* hud = modules::HudModule::instance();
            const bool visible = hud && hud->enabled() &&
                                 renderbridge::inWorld();
            if (!visible) {
                if (g_hudVisible) {
                    g_hudVisible = false;
                    g_hudSignatureValid = false;
                    g_glue.set_hud(liquid::LiquidGlue::HudSnapshot{});
                }
                return;
            }
            std::uint64_t signature = 1469598103934665603ull;
            auto mix = [&signature](const void* data, std::size_t size) {
                const auto* bytes = static_cast<const unsigned char*>(data);
                for (std::size_t i = 0; i < size; ++i) {
                    signature ^= bytes[i];
                    signature *= 1099511628211ull;
                }
            };
            const float vw = draw::virtualScreen().w;
            mix(&vw, sizeof(vw));
            const bool show = hud->showArrayList();
            mix(&show, sizeof(show));
            for (float v : {hud->watermarkX(), hud->watermarkY(),
                            hud->watermarkScale(), hud->arrayListX(),
                            hud->arrayListY(), hud->arrayListScale()})
                mix(&v, sizeof(v));
            for (const auto& m : modules::ModuleMgr::get().all()) {
                if (!m->enabled() || m->pressToOpen() ||
                    m->name() == "HUD")
                    continue;
                mix(m->name().data(), m->name().size());
                const char sep = '|';
                mix(&sep, 1);
            }
            if (g_hudVisible && g_hudSignatureValid &&
                signature == g_hudSignature)
                return;
            g_hudVisible = true;
            g_hudSignature = signature;
            g_hudSignatureValid = true;
            liquid::LiquidGlue::HudSnapshot snap;
            snap.visible = true;
            snap.show_array_list = hud->showArrayList();
            snap.virtual_width = draw::virtualScreen().w;
            snap.watermark_x = hud->watermarkX();
            snap.watermark_y = hud->watermarkY();
            snap.watermark_scale = hud->watermarkScale();
            snap.array_x = hud->arrayListX();
            snap.array_y = hud->arrayListY();
            snap.array_scale = hud->arrayListScale();
            snap.watermark_name = widen(std::string{mc::kClientName});
            snap.watermark_version =
                widen("v" + std::string{mc::kClientVersion});
            for (const auto& m : modules::ModuleMgr::get().all()) {
                if (!m->enabled() || m->pressToOpen() ||
                    m->name() == "HUD")
                    continue;
                snap.entries.push_back(widen(m->name()));
            }
            g_glue.set_hud(std::move(snap));
        }

        void hideHud() {
            if (!g_hudVisible) return;
            g_hudVisible = false;
            g_hudSignatureValid = false;
            g_glue.set_hud(liquid::LiquidGlue::HudSnapshot{});
        }

        // FlatLayers custom editor inside the Liquid detail view:
        // recorded through mc::draw, replayed by the overlay above
        // the panel. Clicks over its rect are left for it (the host
        // does not consume them for the panel).
        bool overCustomRect(float x, float y) {
            float cx = 0, cy = 0, cw = 0, ch = 0;
            g_glue.detail_custom_rect(&cx, &cy, &cw, &ch);
            return cw > 0.0f && ch > 0.0f && x >= cx && x <= cx + cw &&
                   y >= cy && y <= cy + ch;
        }

        void drawCustomEditor() {
            if (!g_glue.detail_open()) return;
            const int flat = g_glue.detail_item_index();
            if (flat < 0 || static_cast<std::size_t>(flat) >= g_flat.size())
                return;
            Entry& entry = *g_flat[static_cast<std::size_t>(flat)];
            modules::IModule* m = entry.module;
            if (!m || entry.arrayListRow ||
                m->customSettingsHeight() <= 0.0f)
                return;
            float cx = 0, cy = 0, cw = 0, ch = 0;
            g_glue.detail_custom_rect(&cx, &cy, &cw, &ch);
            if (cw <= 0.0f || ch <= 0.0f) return;
            const auto& in = gameinput::state();
            const bool mouseIn = in.mouseX >= cx && in.mouseX <= cx + cw &&
                                 in.mouseY >= 92.0f && in.mouseY <= 440.0f;
            m->renderCustomSettings(cx, cy, cw, mouseIn, 1.0f);
        }

        void feedPanelInput(bool open, bool menuContext) {
            const auto& in = gameinput::state();
            const bool overPanel = in.mouseX >= 107.0f && in.mouseX <= 747.0f &&
                                   in.mouseY >= 40.0f && in.mouseY <= 440.0f;
            const bool overCustom = overCustomRect(in.mouseX, in.mouseY);
            const float wheel = open && overPanel && !overCustom
                                    ? gameinput::wheelAvailable() : 0.0f;
            const bool click = open && overPanel && !overCustom &&
                               gameinput::leftClickAvailable();
            const bool rightClick = open && overPanel && !overCustom &&
                                    gameinput::rightClickAvailable();
            g_glue.feed_input(in.mouseX, in.mouseY, in.leftDown, click, wheel,
                              rightClick);
            if (click) gameinput::consumeLeftClick();
            if (rightClick) gameinput::consumeRightClick();
            if (wheel != 0.0f) gameinput::consumeWheel();
            if (open && !menuContext && !overCustom) {
                // In-world: swallow clicks/wheel outside the panel
                // too, so they cannot punch / scroll the hotbar.
                if (gameinput::leftClickAvailable())
                    gameinput::consumeLeftClick();
                if (gameinput::rightClickAvailable())
                    gameinput::consumeRightClick();
                if (gameinput::wheelAvailable() != 0.0f)
                    gameinput::consumeWheel();
            }
        }
    } // namespace

    void initialize() { ensureInstalled(); }

    void frame() {
        g_panelMenu.store(false, std::memory_order_release);
        ensureInstalled();
        nextOverlayFrame();
        feedHud();
        applyPendingAction();
        auto* gui = modules::ClickGui::instance();
        const bool open = gui && gui->enabled();
        if (open) syncMirrors(false);
        if (open && !g_glue.active() && !g_fallbackLogged) {
            g_fallbackLogged = true;
            log::warn("liquid: 描画不可 (failed={})、旧UIは廃盤のため"
                      "表示なし。Esc/Insertで閉じられます",
                      g_glue.failed());
        }
        if (g_glue.active()) g_fallbackLogged = false;
        g_glue.set_open(open && g_glue.active());
        if (open) {
            drawCustomEditor();
            feedPanelInput(g_glue.active(), false);
        }
    }

    void menuFrame() {
        g_panelMenu.store(false, std::memory_order_release);
        if (!g_installTried) return;
        nextOverlayFrame();
        g_glue.set_open(false);
        g_glue.clear_overlay();
        hideHud();
    }

    bool menuSettingsFrame(bool showPanel) {
        g_panelMenu.store(true, std::memory_order_release);
        ensureInstalled();
        nextOverlayFrame();
        hideHud();
        applyPendingAction();
        if (showPanel) syncMirrors(true);
        if (!showPanel) {
            g_glue.set_open(false);
            return false;
        }
        // Liquid owns the panel even when it cannot draw: the old
        // panel never opens (retired). Esc/Insert/close still work
        // through handleKey / the close request.
        g_glue.set_open(g_glue.active());
        gameinput::setBlockedRect(107.0f, 40.0f, 640.0f, 400.0f);
        if (g_glue.active()) {
            drawCustomEditor();
            feedPanelInput(true, true);
        }
        return true;
    }

    bool active() { return g_glue.active(); }

    bool textInputActive() {
        if (g_captureModule) return true;
        if (g_glue.search_focused()) return true;
        auto* flat = modules::FlatLayers::instance();
        return flat && flat->textEditing() && g_glue.detail_open();
    }

    bool handleChar(unsigned int codepoint) {
        if (!g_glue.search_focused()) return false;
        if (codepoint < 0x20 || codepoint > 0xFFFF) return true;
        g_glue.feed_search_char(static_cast<wchar_t>(codepoint));
        return true;
    }

    bool handleKey(int vk, bool menuContext) {
        // FlatLayers text field owns the keyboard first.
        if (auto* flat = modules::FlatLayers::instance();
            flat && flat->textEditing() && g_glue.detail_open()) {
            return flat->handleKey(vk);
        }
        // Keybind capture.
        if (g_captureModule) {
            modules::IModule* m = g_captureModule;
            const int idx = g_captureSetting;
            g_captureModule = nullptr;
            g_captureSetting = -1;
            if (vk != VK_ESCAPE && idx >= 0 &&
                static_cast<std::size_t>(idx) < m->settings().size()) {
                modules::Setting& s =
                    m->settings()[static_cast<std::size_t>(idx)];
                if (!s.bindName.empty()) {
                    binds::set(s.bindName, vk);
                    log::info("bind: {} のキーバインドを {} に設定",
                              s.bindName, gameinput::keyName(vk));
                } else {
                    m->setKeybind(vk);
                    log::info("liquid: {} のキーバインドを {} に設定",
                              m->name(), gameinput::keyName(vk));
                }
            }
            return true;
        }
        // Search box owns typing keys (Esc/Enter leave it).
        if (g_glue.search_focused()) {
            g_glue.feed_panel_key(vk);
            return true;
        }
        if (vk == VK_ESCAPE && g_glue.detail_open()) {
            g_glue.feed_panel_key(vk);  // detail -> list
            return true;
        }
        if (vk == VK_ESCAPE) {
            if (menuContext) g_menuCloseRequest = true;
            else if (auto* gui = modules::ClickGui::instance())
                gui->setEnabled(false);
            return true;
        }
        if (menuContext) {
            if (auto* gui = modules::ClickGui::instance();
                gui && gui->keybind() != 0 && vk == gui->keybind()) {
                g_menuCloseRequest = true;
                return true;
            }
        }
        return false;
    }

    bool takeMenuCloseRequest() {
        const bool v = g_menuCloseRequest;
        g_menuCloseRequest = false;
        return v;
    }

    void shutdown() {
        draw::setLiquidSink(nullptr);
        g_glue.shutdown();
        g_pendingAction.store(-1, std::memory_order_release);
        g_captureModule = nullptr;
        g_captureSetting = -1;
        g_menuCloseRequest = false;
    }

} // namespace mc::liquidhost
