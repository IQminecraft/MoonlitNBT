#pragma once
//
// Moonlit Client - a ClickGui row that RUNS a client command
// ---------------------------------------------------------
// The existing Moonlit operations (.nbt save / load / snbt, eject, ...) are
// exposed in the ClickGui as modules. Enabling one enqueues its command for the
// WORKER thread and immediately disables itself, so it behaves like a button:
//
//   * the worker owns the slow work (a save can walk the heap for seconds),
//   * the game thread never blocks,
//   * the row always reads "off" afterwards, which is what a button should do.
//
#include "module.hpp"

namespace mc::modules {

    class ActionModule : public IModule {
    public:
        ActionModule(std::string rowName, Category category, std::string description,
                     std::string command);
        ~ActionModule() override = default;

        void onEnable() override;

    private:
        std::string command_;
    };

} // namespace mc::modules
