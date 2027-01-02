#include "CommandsController.h"

#include <newui/menus.h>
#include <newui/runloop.h>
#include <newui/uiinputmanager.h>

#include <algorithm>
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
                if (item->text() == path)   // perhaps with a / of its own
                {
                    return item;
                }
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
            if (command.secondKey != newui::vkUndefined)
            {
                entry.action->addBinding({ newui::ActionContext::global(), command.key, command.keyMask, command.secondKey, command.secondMask });
            }
            else
            {
                entry.action->setHotkey(command.key, command.keyMask);
            }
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
        return found != commands_.end() && (found->second.command.userOnly || usesHost(id));
    }

    bool CommandsController::usesHost(const std::string& id) const
    {
        const auto found = commands_.find(id);
        return found != commands_.end() && found->second.command.usesHost && found->second.command.usesHost();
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
        invalidate();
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
            // "File/New/Class Diagram" is "File: New Class Diagram"; the dots only say that it asks something.
            const std::size_t menu = path.find('/');
            std::string name = path.substr(menu + 1);
            if (name != item->text())   // (its own / stays: "Switch Header/Source")
            {
                std::replace(name.begin(), name.end(), '/', ' ');
            }
            if (name.size() > 3 && name.compare(name.size() - 3, 3, "...") == 0)
            {
                name.resize(name.size() - 3);
            }
            commands_.at(id).label = Label{ path.substr(0, menu) + ": " + name, item->shortcutText() };
            item->onClick += [this, id = id](newui::MenuItem&) {
                run(id);
                return newui::SyncReturn::Handled;
            };
            if (checked(id).has_value())
            {
                const auto tick = [this, item, id = id]() { item->setChecked(checked(id).value_or(false)); };
                tick();
                connect(onStateChanged, [tick](CommandsController&) {
                    tick();
                    return newui::SyncReturn::Ignored;
                });
            }
        }
        return missing;
    }

    const CommandsController::Label& CommandsController::label(const std::string& id) const
    {
        const auto found = commands_.find(id);
        if (found == commands_.end())
        {
            throw std::runtime_error("CommandsController::label: no command " + id);
        }
        return found->second.label;
    }

    void CommandsController::setLabel(const std::string& id, const std::string& text)
    {
        const auto found = commands_.find(id);
        if (found == commands_.end())
        {
            throw std::runtime_error("CommandsController::setLabel: no command " + id);
        }
        found->second.label.text = text;
    }

    const Command& CommandsController::commandFor(const std::string& id, const char* where) const
    {
        const auto found = commands_.find(id);
        if (found == commands_.end())
        {
            throw std::runtime_error(std::string("CommandsController::") + where + ": no command " + id);
        }
        return found->second.command;
    }

    std::string CommandsController::title(const std::string& id) const
    {
        const std::string& text = label(id).text;
        const std::size_t menu = text.find(": ");
        return text.empty() ? id : menu == std::string::npos ? text : text.substr(menu + 2);
    }

    std::string CommandsController::tooltip(const std::string& id) const
    {
        const std::function<std::string()>& own = commandFor(id, "tooltip").tooltip;
        const std::string& key = label(id).shortcut;
        return (own ? own() : title(id)) + (key.empty() ? std::string() : " (" + key + ")");
    }

    const std::string& CommandsController::icon(const std::string& id) const
    {
        return commandFor(id, "icon").icon;
    }

    std::optional<bool> CommandsController::checked(const std::string& id) const
    {
        const Command& command = commandFor(id, "checked");
        return command.checked ? std::optional<bool>(command.checked()) : std::nullopt;
    }

    void CommandsController::invalidate()
    {
        if (invalidated_)
        {
            return;
        }
        if (!newui::RunLoop::current())
        {
            onStateChanged(*this);
            return;
        }
        invalidated_ = true;
        newui::RunLoop::current().post(this, [this]() {
            invalidated_ = false;
            onStateChanged(*this);
        });
    }

    newui::MenuItem* CommandsController::findMenuItem(newui::MenuBar& bar, const std::string& path)
    {
        return findItem(bar.menus(), path);
    }

    void CommandsController::beforeDestruction()
    {
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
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
