//
// Moonlit Client - ClickGui command buttons
//
#include "action_module.hpp"

#include "../../core/log.hpp"
#include "../commands.hpp"

namespace mc::modules {

    ActionModule::ActionModule(std::string rowName, Category category, std::string description,
                               std::string command)
        : IModule(std::move(rowName), category, std::move(description), 0),
          command_(std::move(command)) {
        // A button, not a state: never restore it as ON at inject.
        setPersistEnabled(false);
    }

    void ActionModule::onEnable() {
        log::info("module: {} -> コマンド '{}' を実行キューへ", name(), command_);
        commands::enqueue(command_);
        // A button, not a state: turn the row off again immediately.
        setEnabled(false);
    }

} // namespace mc::modules
