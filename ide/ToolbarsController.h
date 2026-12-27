#pragma once

#include <newui/controllers.h>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace newui
{
    class Toolbar;
    class ToolbarButton;
}

namespace codetools
{
    class CommandsController;
    class ToolbarTray;

    struct ToolbarItem
    {
        enum class Kind { Command, Separator };
        Kind kind = Kind::Command;
        std::string command;   // its id: what it does, its icon, its tooltip and its state are the command's

        static ToolbarItem run(const std::string& command) { return ToolbarItem{ Kind::Command, command }; }
        static ToolbarItem separator() { return ToolbarItem{ Kind::Separator, std::string() }; }
    };

    struct ToolbarSpec
    {
        std::string id;      // "standard"
        std::string title;   // for the list of toolbars
        std::vector<ToolbarItem> items;
        std::function<bool()> shown;   // its context; empty: always shown
    };

    // The toolbars (docs/feature-roadmap.md 39): makes each spec's buttons in the tray and keeps their state as the commands'.
    // Base: newui::Controller. Owner: the root view (createOwned).
    class ToolbarsController : public newui::Controller
    {
    public:
        ToolbarsController(CommandsController& commands, ToolbarTray& tray);

        // Adds a toolbar after the others; its commands must be there. Returns the command ids that aren't (no button).
        std::vector<std::string> add(ToolbarSpec spec);
        // Every button's enabled and checked state, and which toolbars show; by itself after CommandsController::invalidate().
        void refresh();

        const std::vector<ToolbarSpec>& specs() const { return specs_; }

    protected:
        void beforeDestruction() override;

    private:
        struct Button
        {
            std::string command;
            newui::ToolbarButton* view = nullptr;   // in the tray
        };

        CommandsController& commands_;
        ToolbarTray& tray_;
        std::vector<ToolbarSpec> specs_;
        std::vector<newui::Toolbar*> toolbars_;   // as specs_, in the tray
        std::vector<Button> buttons_;
    };
}
