#include "CommandsController.h"

#include <newui/menus.h>
#include <newui/uiinputmanager.h>

#include <stdexcept>

namespace codetools
{
    namespace
    {
        newui::MenuItem* findItem(const std::vector<newui::MenuItem*>& level, const std::string& path)
        {
            const std::size_t slash = path.find('/');
            const std::string head = path.substr(0, slash);
            for (newui::MenuItem* item : level)
            {
                if (item->text() == head)
                {
                    return slash == std::string::npos ? item : findItem(item->children(), path.substr(slash + 1));
                }
            }
            return nullptr;
        }
    }

    CommandsController::CommandsController(newui::View& scope) : scope_(scope)
    {
    }

    void CommandsController::add(Command command)
    {
        if (has(command.id))
        {
            throw std::logic_error("CommandsController: \"" + command.id + "\" was added twice");
        }
        Entry entry;
        if (command.key != newui::vkUndefined)
        {
            entry.action = std::make_unique<newui::Action>(command.id);
            entry.action->setHotkey(command.key, command.keyMask);
            entry.action->onActionPerformed += [this, id = command.id](newui::Action&) {
                run(id);
                return newui::SyncReturn::Handled;
            };
            newui::UIInputManager::instance().registerAction(entry.action.get(), &scope_);
        }
        const std::string id = command.id;
        entry.command = std::move(command);
        commands_.emplace(id, std::move(entry));
    }

    bool CommandsController::enabled(const std::string& id) const
    {
        const auto found = commands_.find(id);
        if (found == commands_.end())
        {
            return false;
        }
        const Command& command = found->second.command;
        return !command.enabled || command.enabled();
    }

    bool CommandsController::safeForMcp(const std::string& id) const
    {
        const auto found = commands_.find(id);
        return found != commands_.end() && found->second.command.safeForMcp;
    }

    bool CommandsController::userOnly(const std::string& id) const
    {
        const auto found = commands_.find(id);
        return found != commands_.end() && found->second.command.userOnly;
    }

    bool CommandsController::run(const std::string& id)
    {
        if (!enabled(id))
        {
            return false;
        }
        const std::function<void()> action = commands_.at(id).command.run;   // a copy: running it may add commands
        if (action)
        {
            action();
        }
        return true;
    }

    std::vector<std::string> CommandsController::ids() const
    {
        std::vector<std::string> result;
        for (const auto& entry : commands_)
        {
            result.push_back(entry.first);
        }
        return result;
    }

    std::vector<std::string> CommandsController::bindMenus(newui::MenuBar& bar, const std::vector<std::pair<std::string, std::string>>& table)
    {
        std::vector<std::string> missing;
        for (const auto& [path, id] : table)
        {
            newui::MenuItem* item = findItem(bar.menus(), path);
            if (item == nullptr || !has(id))
            {
                missing.push_back(path + " -> " + id);
                continue;
            }
            item->onClick += [this, id = id](newui::MenuItem&) {
                run(id);
                return newui::SyncReturn::Handled;
            };
        }
        return missing;
    }

    newui::MenuItem* CommandsController::findMenuItem(newui::MenuBar& bar, const std::string& path)
    {
        return findItem(bar.menus(), path);
    }

    void CommandsController::beforeDestruction()
    {
        for (auto& entry : commands_)
        {
            if (entry.second.action)
            {
                newui::UIInputManager::instance().unregisterAction(entry.second.action.get());
            }
        }
        newui::Controller::beforeDestruction();
    }
}
