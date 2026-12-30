#pragma once

#include <newui/action.h>
#include <newui/controllers.h>
#include <newui/delegate.h>
#include <newui/keyboard_constants.h>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace newui
{
    class MenuBar;
    class MenuItem;
    class View;
}

namespace codetools
{
    // One thing the user can ask the IDE to do, under a stable id ("file.save", "debug.stepOver").
    struct Command
    {
        std::string id;
        std::function<void()> run;
        std::function<bool()> enabled;   // empty: always
        newui::VirtualKeyCode key = newui::vkUndefined;
        std::uint32_t keyMask = newui::kmUndefined;
        // For a chord (Ctrl+K Ctrl+F): what follows `key`.
        newui::VirtualKeyCode secondKey = newui::vkUndefined;
        std::uint32_t secondMask = newui::kmUndefined;
        // MCP's run_command may run it at the standard policy: nothing that deletes, closes without saving, changes settings or
        // opens a dialog (docs/ide-mcp-security.md §3). Set it with mcpSafe().
        bool safeForMcp = false;
        // MCP may not run it at any policy: what it does is asked about each time (run_script). Set it with userOnly().
        bool userOnly = false;
        // While it says so, the command does something on a remote host: neither MCP nor a script may run it (docs/remote-host-plan.md,
        // Security). Empty: never. Set it with hostCommand() when that is always so.
        std::function<bool()> usesHost;
        std::string icon;      // Resources/-relative, for its toolbar button; empty: the button shows its name
        std::function<std::string()> tooltip;   // what it does now (its key is added); empty: its name, CommandsController::title()
        std::function<bool()> checked;   // a command that is on or off; empty for the others
    };

    // `command`, marked safe for MCP's run_command.
    inline Command mcpSafe(Command command)
    {
        command.safeForMcp = true;
        return command;
    }

    inline Command withIcon(const std::string& icon, Command command)
    {
        command.icon = icon;
        return command;
    }

    // For a command whose button says what it does now: "Start Debugging", "Continue".
    inline Command withTooltip(std::function<std::string()> tooltip, Command command)
    {
        command.tooltip = std::move(tooltip);
        return command;
    }

    inline Command userOnly(Command command)
    {
        command.userOnly = true;
        return command;
    }

    inline Command hostCommand(Command command)
    {
        command.userOnly = true;
        command.usesHost = []() { return true; };
        return command;
    }

    // Every command of the IDE. Menu items and keys only name a command id; what a command does is written once, here.
    class CommandsController : public newui::Controller
    {
    public:
        // Keys are matched only for keys sent to scope's window (and the windows it owns).
        explicit CommandsController(newui::View& scope);

        // Throws std::logic_error for an id already added.
        void add(Command command);
        bool has(const std::string& id) const { return commands_.count(id) != 0; }
        bool enabled(const std::string& id) const;
        bool safeForMcp(const std::string& id) const;
        bool userOnly(const std::string& id) const;   // usesHost() too
        bool usesHost(const std::string& id) const;
        // False when there is no such command or it is not enabled now.
        bool run(const std::string& id);
        std::vector<std::string> ids() const;

        // How the command palette shows a command: "Edit: Find All References", "Shift+F12". Its menu item's (bindMenus()), or
        // setLabel()'s for one without; empty: not listed.
        struct Label
        {
            std::string text;
            std::string shortcut;
        };
        const Label& label(const std::string& id) const;
        void setLabel(const std::string& id, const std::string& text);
        // Its label without the menu ("Find All References"); its id when it has none.
        std::string title(const std::string& id) const;
        // "Save (Ctrl+S)".
        std::string tooltip(const std::string& id) const;
        const std::string& icon(const std::string& id) const;
        // No value for a command that isn't on or off.
        std::optional<bool> checked(const std::string& id) const;

        // Something enabled() or checked() reads may have changed: onStateChanged follows, once however often this is
        // called in one turn of the run loop.
        void invalidate();
        newui::Delegate<CommandsController> onStateChanged;

        // Binds menu items, named by path ("File/Save"), to command ids. Returns what could not be bound (an unknown item or command).
        std::vector<std::string> bindMenus(newui::MenuBar& bar, const std::vector<std::pair<std::string, std::string>>& table);

        // The menu item at a path ("File/Open Recent"); null when there is none.
        static newui::MenuItem* findMenuItem(newui::MenuBar& bar, const std::string& path);

    protected:
        void beforeDestruction() override;

    private:
        struct Entry
        {
            Command command;
            Label label;
            std::unique_ptr<newui::Action> action;   // the key, when there is one; registered with UIInputManager
        };

        const Command& commandFor(const std::string& id, const char* where) const;   // throws when there is none

        newui::View& scope_;
        bool invalidated_ = false;
        std::map<std::string, Entry> commands_;
    };
}
