//
// Moonlit Client - module framework implementation
//
#include "module.hpp"

#include "config.hpp"

#include "../../core/log.hpp"
#include "../../core/perf.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace mc::modules {
    namespace {
        constexpr const char* kCategoryNames[] = {
            "Combat", "Visual", "Movement", "Player", "World", "Misc",
        };
        static_assert(std::size(kCategoryNames) == static_cast<std::size_t>(Category::Count));
    } // namespace

    const char* categoryName(Category c) noexcept {
        const auto i = static_cast<int>(c);
        if (i < 0 || i >= static_cast<int>(Category::Count)) return "?";
        return kCategoryNames[i];
    }

    int categoryCount() noexcept { return static_cast<int>(Category::Count); }

    // ---------------------------------------------------------------- Setting
    bool Setting::asBool() const noexcept {
        return value ? *static_cast<const bool*>(value) : false;
    }

    int Setting::asInt() const noexcept {
        return value ? *static_cast<const int*>(value) : 0;
    }

    float Setting::asFloat() const noexcept {
        return value ? *static_cast<const float*>(value) : 0.0f;
    }

    int Setting::enumIndex() const noexcept {
        if (enumNames.empty()) return 0;
        return std::clamp(asInt(), 0, static_cast<int>(enumNames.size()) - 1);
    }

    void Setting::setBool(bool v) noexcept {
        if (!value) return;
        *static_cast<bool*>(value) = v;
        config::save();
    }

    void Setting::setInt(int v) noexcept {
        if (!value) return;
        const int lo = static_cast<int>(std::lround(minValue));
        const int hi = static_cast<int>(std::lround(maxValue));
        *static_cast<int*>(value) = (hi > lo) ? std::clamp(v, lo, hi) : v;
        config::save();
    }

    void Setting::setFloat(float v) noexcept {
        if (!value) return;
        *static_cast<float*>(value) =
            std::clamp(v, static_cast<float>(minValue), static_cast<float>(maxValue));
        config::save();
    }

    void Setting::setEnumIndex(int index) noexcept {
        const int n = static_cast<int>(enumNames.size());
        if (n <= 0) return;
        setInt(std::clamp(index, 0, n - 1));
    }

    void Setting::triggerAction() {
        if (type == SettingType::Action && action) action();
    }

    void Setting::stepUp() {
        switch (type) {
            case SettingType::Action: triggerAction(); break;
            case SettingType::Bool: setBool(!asBool()); break;
            case SettingType::Int:
                setInt(asInt() + static_cast<int>(std::lround(step < 1.0 ? 1.0 : step)));
                break;
            case SettingType::Float:
                setFloat(asFloat() + static_cast<float>(step));
                break;
            case SettingType::Enum:
                setEnumIndex((enumIndex() + 1) % static_cast<int>(enumNames.size()));
                break;
        }
    }

    void Setting::stepDown() {
        switch (type) {
            case SettingType::Action: triggerAction(); break;
            case SettingType::Bool: setBool(!asBool()); break;
            case SettingType::Int:
                setInt(asInt() - static_cast<int>(std::lround(step < 1.0 ? 1.0 : step)));
                break;
            case SettingType::Float:
                setFloat(asFloat() - static_cast<float>(step));
                break;
            case SettingType::Enum: {
                const int n = static_cast<int>(enumNames.size());
                setEnumIndex((enumIndex() - 1 + n) % n);
                break;
            }
        }
    }

    std::string Setting::valueText() const {
        switch (type) {
            case SettingType::Action: return "RUN >";
            case SettingType::Bool: return asBool() ? "true" : "false";
            case SettingType::Int: {
                if (intLabel) {
                    std::string label = intLabel(asInt());
                    if (!label.empty()) return label;
                }
                return std::format("{}", asInt());
            }
            case SettingType::Float: return std::format("{:.2f}", asFloat());
            case SettingType::Enum: {
                const int i = enumIndex();
                return enumNames.empty() ? "?" : enumNames[static_cast<std::size_t>(i)];
            }
        }
        return "?";
    }

    // ---------------------------------------------------------------- IModule
    IModule::IModule(std::string name, Category category, std::string description,
                     int defaultKeybind)
        : name_(std::move(name)), category_(category), description_(std::move(description)),
          keybind_(defaultKeybind) {
        // The keybind is a normal setting on EVERY module, as required. Marking
        // it `isKeybind` lets the ClickGui show "Insert" instead of "45" and
        // capture a new key when the row is clicked.
        auto& s = addInt("Keybind", &keybind_, 0, 255,
                         "このモジュールのキーバインド (0 = 未設定)");
        s.isKeybind = true;
    }

    void IModule::setEnabled(bool value) {
        if (enabled_ == value) return;
        enabled_ = value;
        if (enabled_) {
            log::info("module: {} 有効化", name_);
            onEnable();
        } else {
            log::info("module: {} 無効化", name_);
            onDisable();
        }
        config::save();
    }

    void IModule::setKeybind(int vk) noexcept {
        keybind_ = vk;
        config::save();
    }

    Setting* IModule::findSetting(std::string_view name) noexcept {
        for (auto& s : settings_) {
            if (s.name == name) return &s;
        }
        return nullptr;
    }

    const Setting* IModule::findSetting(std::string_view name) const noexcept {
        for (const auto& s : settings_) {
            if (s.name == name) return &s;
        }
        return nullptr;
    }

    Setting& IModule::addBool(std::string name, bool* value, std::string description) {
        Setting s;
        s.name = std::move(name);
        s.type = SettingType::Bool;
        s.value = value;
        s.description = std::move(description);
        s.minValue = 0.0;
        s.maxValue = 1.0;
        s.step = 1.0;
        settings_.push_back(std::move(s));
        return settings_.back();
    }

    Setting& IModule::addInt(std::string name, int* value, int minValue, int maxValue,
                             std::string description, int step) {
        Setting s;
        s.name = std::move(name);
        s.type = SettingType::Int;
        s.value = value;
        s.description = std::move(description);
        s.minValue = static_cast<double>(minValue);
        s.maxValue = static_cast<double>(maxValue);
        s.step = static_cast<double>(step);
        settings_.push_back(std::move(s));
        return settings_.back();
    }

    Setting& IModule::addFloat(std::string name, float* value, float minValue, float maxValue,
                               std::string description, float step) {
        Setting s;
        s.name = std::move(name);
        s.type = SettingType::Float;
        s.value = value;
        s.description = std::move(description);
        s.minValue = static_cast<double>(minValue);
        s.maxValue = static_cast<double>(maxValue);
        s.step = static_cast<double>(step);
        settings_.push_back(std::move(s));
        return settings_.back();
    }

    Setting& IModule::addEnum(std::string name, int* value, std::vector<std::string> names,
                              std::string description) {
        Setting s;
        s.name = std::move(name);
        s.type = SettingType::Enum;
        s.value = value;
        s.description = std::move(description);
        s.enumNames = std::move(names);
        s.minValue = 0.0;
        s.maxValue = s.enumNames.empty() ? 0.0
                                         : static_cast<double>(s.enumNames.size() - 1);
        s.step = 1.0;
        settings_.push_back(std::move(s));
        return settings_.back();
    }

    Setting& IModule::addAction(std::string name, std::function<void()> action,
                                std::string description) {
        Setting s;
        s.name = std::move(name);
        s.type = SettingType::Action;
        s.value = nullptr;
        s.description = std::move(description);
        s.action = std::move(action);
        settings_.push_back(std::move(s));
        return settings_.back();
    }

    Setting& IModule::addBindKeybind(std::string name, std::string bindName,
                                     std::string description) {
        Setting s;
        s.name = std::move(name);
        s.type = SettingType::Int;
        s.value = nullptr;
        s.description = std::move(description);
        s.bindName = std::move(bindName);
        settings_.push_back(std::move(s));
        return settings_.back();
    }

    // --------------------------------------------------------------- ModuleMgr
    ModuleMgr& ModuleMgr::get() {
        static ModuleMgr inst;
        return inst;
    }

    IModule* ModuleMgr::find(std::string_view name) noexcept {
        for (auto& m : modules_) {
            if (m->name() == name) return m.get();
        }
        return nullptr;
    }

    const std::vector<IModule*>& ModuleMgr::inCategory(Category c) const {
        if (categoryCacheDirty_) {
            for (auto& list : categoryCache_) list.clear();
            for (const auto& m : modules_) {
                categoryCache_[static_cast<std::size_t>(m->category())]
                    .push_back(m.get());
            }
            categoryCacheDirty_ = false;
        }
        const auto i = static_cast<std::size_t>(c);
        static const std::vector<IModule*> kEmpty;
        return i < std::size(categoryCache_) ? categoryCache_[i] : kEmpty;
    }

    void ModuleMgr::tick() {
        for (auto& m : modules_) {
            if (m->enabled() || m->dispatchWhenDisabled()) m->onTick();
        }
    }

    void ModuleMgr::renderPre() {
        for (auto& m : modules_) {
            if (m->enabled() || m->dispatchWhenDisabled()) m->onRenderPre();
        }
    }

    void ModuleMgr::renderPost() {
        // PERF DIAGNOSTIC (behind the `perf` flag, off by default): each module's
        // average is logged every 256 frames by name, which is how the HUD's 12 ms
        // of text measurement was found. With the flag off this is a single
        // relaxed load.
        if (!mc::perf::enabled()) {
            for (auto& m : modules_) {
                if (m->enabled() || m->dispatchWhenDisabled()) m->onRenderPost();
            }
            return;
        }
        using Clock = std::chrono::steady_clock;
        static std::uint64_t us[64]{};
        static std::uint64_t calls = 0;
        for (std::size_t i = 0; i < modules_.size(); ++i) {
            auto& m = modules_[i];
            if (!m->enabled() && !m->dispatchWhenDisabled()) continue;
            const auto t0 = Clock::now();
            m->onRenderPost();
            const auto dt = std::chrono::duration_cast<std::chrono::microseconds>(
                                Clock::now() - t0)
                                .count();
            if (i < std::size(us)) us[i] += static_cast<std::uint64_t>(dt);
        }
        if (++calls >= 256) {
            std::string line;
            for (std::size_t i = 0; i < modules_.size() && i < std::size(us); ++i) {
                if (us[i] == 0) continue;
                line += std::format("{}={:.2f}ms ", modules_[i]->name(),
                                    static_cast<double>(us[i]) / static_cast<double>(calls) /
                                        1000.0);
                us[i] = 0;
            }
            calls = 0;
            log::info("perf/mod: {}", line);
        }
    }

    void ModuleMgr::sendPacket(void* event) {
        for (auto& m : modules_) {
            if (m->enabled() || m->dispatchWhenDisabled()) m->onSendPacket(event);
        }
    }

    bool ModuleMgr::keyPressed(int vk) {
        if (vk == 0) return false;
        bool consumed = false;
        for (auto& m : modules_) {
            if (m->matchesKey(vk)) {
                m->onKeybindPressed();
                consumed = true;
            }
        }
        return consumed;
    }

    void ModuleMgr::clear() {
        // Reverse order, so a module that depends on another is torn down first.
        while (!modules_.empty()) modules_.pop_back();
        categoryCacheDirty_ = true;
    }

    std::string ModuleMgr::report() const {
        std::string out;
        for (const auto& m : modules_) {
            out += std::format("  [{:<8}] {:<24} {}{} keybind={:#x}\n",
                               categoryName(m->category()), m->name(),
                               m->actionButton() ? "run"
                               : m->pressToOpen() ? "btn"
                               : m->enabled()   ? "ON "
                                                : "off",
                               m->dispatchWhenDisabled() ? " (gate)" : "",
                               m->keybind());
        }
        return out;
    }

} // namespace mc::modules
