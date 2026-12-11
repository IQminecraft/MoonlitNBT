#pragma once
//
// Moonlit Client - Horion-style module framework
// ---------------------------------------------
// Every feature is an IModule held by ModuleMgr. A module owns
//
//   * enabled + keybind (the keybind is registered as a normal setting),
//   * a category (Combat / Visual / Movement / Player / World / Misc),
//   * a description (shown as a tooltip by the ClickGui),
//   * a declarative setting list (name + value pointer + type + min/max),
//   * a window position on the ClickGui (persisted for the session),
//
// and receives the callbacks
//
//   onTick / onEnable / onDisable
//   onRenderPre   (render hook, BEFORE the game's scene render)
//   onRenderPost  (render hook, AFTER the game's scene render: HUD, ClickGui)
//   onSendPacket  (reserved; not used yet)
//
// The dispatcher only calls a module that is enabled, unless the module sets
// `dispatchWhenDisabled` (the explicit gate the prompt asks for).
//
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace mc::modules {

    enum class Category : int {
        Combat = 0,
        Visual,
        Movement,
        Player,
        World,
        Misc,
        Count,
    };

    [[nodiscard]] const char* categoryName(Category c) noexcept;
    [[nodiscard]] int         categoryCount() noexcept;

    // ---------------------------------------------------------------- Setting
    enum class SettingType { Bool, Int, Float, Enum };

    struct Setting {
        std::string              name;
        SettingType              type{SettingType::Bool};
        void*                    value{};
        double                   minValue{0.0};
        double                   maxValue{0.0};
        double                   step{1.0};
        std::vector<std::string> enumNames;
        std::string              description;
        bool                     isKeybind{false};

        [[nodiscard]] bool  asBool() const noexcept;
        [[nodiscard]] int   asInt() const noexcept;
        [[nodiscard]] float asFloat() const noexcept;
        [[nodiscard]] int   enumIndex() const noexcept;

        void setBool(bool v) noexcept;
        void setInt(int v) noexcept;
        void setFloat(float v) noexcept;
        void setEnumIndex(int index) noexcept;

        // Advances an enum/bool, clamps a number to [min,max]. Used by the UI.
        void stepUp();
        void stepDown();

        // "true"/"false", "3", "10.0", or the enum name.
        [[nodiscard]] std::string valueText() const;
    };

    // ---------------------------------------------------------------- IModule
    class IModule {
    public:
        IModule(std::string name, Category category, std::string description,
                int defaultKeybind = 0);
        virtual ~IModule() = default;

        IModule(const IModule&)            = delete;
        IModule& operator=(const IModule&) = delete;

        // ---- metadata
        [[nodiscard]] const std::string& name() const noexcept { return name_; }
        [[nodiscard]] Category           category() const noexcept { return category_; }
        [[nodiscard]] const std::string& description() const noexcept { return description_; }

        // ---- state
        [[nodiscard]] bool enabled() const noexcept { return enabled_; }
        // Calls onEnable/onDisable exactly once per transition. Setting the same
        // value twice is a no-op, so a double click cannot fire onEnable twice.
        void setEnabled(bool value);
        void toggle() { setEnabled(!enabled_); }

        // ---- dispatcher gate
        [[nodiscard]] bool dispatchWhenDisabled() const noexcept { return dispatchWhenDisabled_; }
        void setDispatchWhenDisabled(bool v) noexcept { dispatchWhenDisabled_ = v; }

        // ---- keybind (also present in settings() as "Keybind")
        [[nodiscard]] int  keybind() const noexcept { return keybind_; }
        void setKeybind(int vk) noexcept { keybind_ = vk; }
        // True when this module's keybind is `vk` (0 = unbound).
        [[nodiscard]] bool matchesKey(int vk) const noexcept {
            return keybind_ != 0 && keybind_ == vk;
        }

        // ---- ClickGui window position (kept per module/window)
        float windowX{40.0f};
        float windowY{40.0f};

        // ---- settings
        [[nodiscard]] std::vector<Setting>& settings() noexcept { return settings_; }
        [[nodiscard]] const std::vector<Setting>& settings() const noexcept { return settings_; }
        [[nodiscard]] Setting* findSetting(std::string_view name) noexcept;
        [[nodiscard]] const Setting* findSetting(std::string_view name) const noexcept;

        // ---- callbacks (override what the module needs)
        virtual void onTick() {}
        virtual void onEnable() {}
        virtual void onDisable() {}
        virtual void onRenderPre() {}
        virtual void onRenderPost() {}
        // Reserved for the packet layer; the event type is intentionally opaque
        // until a packet path is identified for this build.
        virtual void onSendPacket(void* /*event*/) {}

    protected:
        // Declarative setting registration. The pointed-to values must outlive
        // the module (they are members of the derived class, which is held by
        // unique_ptr and never copied).
        Setting& addBool(std::string name, bool* value, std::string description = {});
        Setting& addInt(std::string name, int* value, int minValue, int maxValue,
                        std::string description = {}, int step = 1);
        Setting& addFloat(std::string name, float* value, float minValue, float maxValue,
                          std::string description = {}, float step = 0.1f);
        Setting& addEnum(std::string name, int* value, std::vector<std::string> names,
                         std::string description = {});

    private:
        std::string              name_;
        Category                 category_;
        std::string              description_;
        bool                     enabled_{false};
        bool                     dispatchWhenDisabled_{false};
        int                      keybind_{0};
        std::vector<Setting>     settings_;
    };

    // --------------------------------------------------------------- ModuleMgr
    class ModuleMgr {
    public:
        static ModuleMgr& get();

        // Constructs a module, keeps it, and returns a borrowed pointer.
        template <typename T, typename... Args>
        T* add(Args&&... args) {
            static_assert(std::is_base_of_v<IModule, T>, "T must derive from IModule");
            auto owned = std::make_unique<T>(std::forward<Args>(args)...);
            T* raw = owned.get();
            modules_.push_back(std::move(owned));
            return raw;
        }

        [[nodiscard]] IModule* find(std::string_view name) noexcept;
        [[nodiscard]] std::vector<IModule*> inCategory(Category c) const;
        [[nodiscard]] const std::vector<std::unique_ptr<IModule>>& all() const noexcept {
            return modules_;
        }
        [[nodiscard]] std::size_t size() const noexcept { return modules_.size(); }

        // Dispatchers. A module is called when enabled OR when it opted into
        // dispatch-when-disabled.
        void tick();
        void renderPre();
        void renderPost();
        void sendPacket(void* event);

        // Feeds a virtual-key press to every module. Returns true when a module
        // consumed it (its keybind matched and it toggled).
        bool keyPressed(int vk);

        // Called on eject: removes modules in reverse construction order.
        void clear();

        [[nodiscard]] std::string report() const;

    private:
        ModuleMgr() = default;
        std::vector<std::unique_ptr<IModule>> modules_;
    };

} // namespace mc::modules
