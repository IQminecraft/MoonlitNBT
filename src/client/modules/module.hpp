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
#include <functional>
#include <map>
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
    // Action is a momentary button row (no value): clicking it in
    // either settings UI invokes `action`. It is never persisted to
    // MoonlitConfig.txt. The callback must only QUEUE work -- it runs
    // inside the UI draw, so anything touching game state belongs in
    // the module's onTick (game thread) behind a pending flag.
    enum class SettingType { Bool, Int, Float, Enum, Action };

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
        // Action rows that only work inside a loaded world (CodeBuilder
        // Open / Spawn Agent): the main-menu settings window greys
        // them out as ワールド内のみ and refuses the click.
        bool                     requiresWorld{false};
        // Non-empty: this row edits a `.bind` table entry (e.g.
        // "codebuilder-open") instead of a value pointer. The UIs
        // capture a key into binds::set(bindName, vk); persistence
        // is the [Binds] section, so config save skips the row.
        std::string              bindName;
        std::function<void()>    action;  // SettingType::Action only
        // Optional Int value label (FlatLayers Biome: "1 (平原 plains)").
        // Empty return = plain number. Display only; config keeps the int.
        std::function<std::string(int)> intLabel;

        [[nodiscard]] bool  asBool() const noexcept;
        [[nodiscard]] int   asInt() const noexcept;
        [[nodiscard]] float asFloat() const noexcept;
        [[nodiscard]] int   enumIndex() const noexcept;

        void setBool(bool v) noexcept;
        void setInt(int v) noexcept;
        void setFloat(float v) noexcept;
        void setEnumIndex(int index) noexcept;

        // Invokes an Action setting's callback (no-op for other types).
        void triggerAction();

        // Advances an enum/bool, clamps a number to [min,max]. Used by
        // the UI; for Action both directions trigger the callback.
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

        // ---- world requirement
        // True when the module only works inside a loaded world (ItemList /
        // EntityList). The ClickGui greys such rows out and refuses clicks
        // while the player is on the main menu; modules that merely toggle a
        // hook or a flag (NoPhotoTransfer, HUD, Eject) leave this false so
        // they can be set up before entering a world.
        [[nodiscard]] bool requiresWorld() const noexcept { return requiresWorld_; }

        // ---- config persistence
        // False for modules whose enabled state must not be restored
        // from MoonlitConfig.txt: actions (Eject) and transient UI
        // (ClickGui). Their settings/keybind are still saved.
        [[nodiscard]] bool persistEnabled() const noexcept { return persistEnabled_; }

        // ---- press-to-open (button, not a toggle)
        // True for modules whose row OPENS a window instead of toggling a
        // feature: ItemList / EntityList / NbtKeys / HUD Editor. They have
        // no ON/OFF state to show -- the ClickGui and settings rows draw
        // an "open" button instead, the HUD ArrayList does not list them,
        // and `enabled` is never saved to / restored from MoonlitConfig.txt
        // (setPressToOpen forces persistEnabled off; settings and the
        // keybind are still saved). For the list windows `enabled` stays
        // as the internal feature gate, set once by bootstrap; for the
        // HUD editor it IS the window-open flag. Either way it is not a
        // user-facing state.
        [[nodiscard]] bool pressToOpen() const noexcept { return pressToOpen_; }

        // ---- action button (実行, not ON/off)
        // True for modules whose row RUNS something once instead of
        // toggling a state (Eject). The UIs draw a green 実行 pill;
        // clicking it enables the module, whose onEnable does the
        // work and switches itself back off.
        [[nodiscard]] bool actionButton() const noexcept { return actionButton_; }

        // ---- pre-world badge
        // Non-empty for modules that must be set up BEFORE entering /
        // creating a world (FlatLayers: ワールド生成前にON必須).
        // The UIs draw it as a grey pill badge after the module name
        // in the list and the detail header.
        [[nodiscard]] const std::string& preWorldBadge() const noexcept {
            return preWorldBadge_;
        }

        // ---- dispatcher gate
        [[nodiscard]] bool dispatchWhenDisabled() const noexcept { return dispatchWhenDisabled_; }
        void setDispatchWhenDisabled(bool v) noexcept { dispatchWhenDisabled_ = v; }

        // ---- keybind (also present in settings() as "Keybind")
        [[nodiscard]] int  keybind() const noexcept { return keybind_; }
        void setKeybind(int vk) noexcept;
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
        // The module's keybind was pressed. Default: toggle. Press-to-open
        // windows override this to open/close the WINDOW, so a keybind can
        // never switch their feature gate off.
        virtual void onKeybindPressed() { toggle(); }
        virtual void onTick() {}
        virtual void onEnable() {}
        virtual void onDisable() {}
        virtual void onRenderPre() {}
        virtual void onRenderPost() {}
        // Reserved for the packet layer; the event type is intentionally opaque
        // until a packet path is identified for this build.
        virtual void onSendPacket(void* /*event*/) {}

        // ---- custom settings editor (main-menu settings window)
        // A module with an editor too rich for declarative settings
        // (FlatLayers' layer rows) renders it under its settings rows
        // in the settings-window expansion. customSettingsHeight is
        // the reserved height; renderCustomSettings draws inside
        // (x, y, width, height) and handles clicks when handleInput.
        // While textEditing() the settings window / render bridge
        // route typed characters and keys to handleChar/handleKey
        // before Esc-close and module keybinds.
        [[nodiscard]] virtual float customSettingsHeight() const { return 0.0f; }
        virtual void renderCustomSettings(float /*x*/, float /*y*/,
                                          float /*width*/, bool /*handleInput*/,
                                          float /*alpha*/) {}
        [[nodiscard]] virtual bool textEditing() const { return false; }
        virtual bool handleChar(std::uint32_t /*codepoint*/) { return false; }
        virtual bool handleKey(int /*vk*/) { return false; }
        // Flush any in-progress text edit and drop focus. The settings
        // UIs call this on ANY click while a field is focused (before
        // the click is handled), so clicking another button can never
        // leave the keyboard captured by a stale field -- the bug
        // where typing a FlatLayers count made other buttons/keys
        // stop responding until Esc/Enter.
        virtual void commitTextEdit() {}

        // ---- extra config lines
        // Free-form `key=value` lines inside the module's
        // MoonlitConfig.txt section, for state that is not a
        // declarative setting (FlatLayers' layer list). Save appends
        // to `out`; load receives the section's whole key/value map
        // (settings are applied first, enabled state after).
        virtual void configExtraSave(std::string& /*out*/) const {}
        virtual void configExtraLoad(
            const std::map<std::string, std::string>& /*kv*/) {}

    protected:
        void setRequiresWorld(bool v) noexcept { requiresWorld_ = v; }
        void setPersistEnabled(bool v) noexcept { persistEnabled_ = v; }
        void setPressToOpen(bool v) noexcept {
            pressToOpen_ = v;
            if (v) persistEnabled_ = false;
        }
        void setActionButton(bool v) noexcept {
            actionButton_ = v;
            if (v) persistEnabled_ = false;
        }
        void setPreWorldBadge(std::string badge) {
            preWorldBadge_ = std::move(badge);
        }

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
        // Momentary button row; see SettingType::Action. The callback
        // typically captures `this` and sets a pending flag consumed
        // by onTick -- it must not touch game state directly.
        Setting& addAction(std::string name, std::function<void()> action,
                           std::string description = {});
        // Keybind row backed by the `.bind` table (bindName), e.g.
        // CodeBuilder's codebuilder-open. Not persisted as a setting;
        // [Binds] owns it.
        Setting& addBindKeybind(std::string name, std::string bindName,
                                std::string description = {});

    private:
        std::string              name_;
        Category                 category_;
        std::string              description_;
        bool                     enabled_{false};
        bool                     requiresWorld_{false};
        bool                     persistEnabled_{true};
        bool                     pressToOpen_{false};
        bool                     actionButton_{false};
        std::string              preWorldBadge_;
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
            categoryCacheDirty_ = true;
            return raw;
        }

        [[nodiscard]] IModule* find(std::string_view name) noexcept;
        // Cached per-category lists (rebuilt only when a module is
        // added/cleared). The settings UIs ask this several times per
        // frame (sidebar + list + sizing); allocating a fresh vector
        // each time was part of the settings-window frame cost.
        [[nodiscard]] const std::vector<IModule*>& inCategory(Category c) const;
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
        mutable std::vector<IModule*> categoryCache_[
            static_cast<std::size_t>(Category::Count)];
        mutable bool categoryCacheDirty_{true};
    };

} // namespace mc::modules
