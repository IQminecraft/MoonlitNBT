//
// Moonlit Client - ClickGui command buttons
//
#include "action_module.hpp"

#include "../../core/log.hpp"

#include <algorithm>
#include "../commands.hpp"

namespace mc::modules {

    ActionModule::ActionModule(std::string rowName, Category category, std::string description,
                               std::string command)
        : IModule(std::move(rowName), category, std::move(description), 0),
          command_(std::move(command)) {
        // A button, not a state: never restore it as ON at inject,
        // and the UIs draw a 実行 pill instead of ON/off.
        setActionButton(true);
        // Detail-page action row ("Eject 実行 >"), first in the list.
        addAction(name() + " RUN", [this] { setEnabled(true); },
                  this->description());
        std::rotate(settings().begin(), settings().end() - 1,
                    settings().end());
    }

    void ActionModule::onEnable() {
        log::info("module: {} -> コマンド '{}' を実行キューへ", name(), command_);
        commands::enqueue(command_);
        // A button, not a state: turn the row off again immediately.
        setEnabled(false);
    }

} // namespace mc::modules
