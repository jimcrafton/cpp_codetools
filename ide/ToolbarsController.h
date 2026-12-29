#pragma once

#include <newui/controllers.h>
#include <newui/delegate.h>

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace newui
{
    class DropDownList;
    class MenuItem;
    class StringListModel;
    class SubView;
    class Toolbar;
    class ToolbarButton;
}

namespace codetools
{
    class CommandsController;
    class ToolbarTray;

    // A list to pick from in a toolbar. Its state is read as a command's is: after CommandsController::invalidate().
    struct ToolbarDropDown
    {
        std::string name;      // its view's
        std::string tooltip;   // the picked row's text is added
        float width = 0.0f;
        std::function<std::vector<std::string>()> rows;
        std::function<std::optional<std::size_t>()> selected;
        std::function<void(std::size_t)> pick;
        std::function<bool()> enabled;   // empty: always
    };

    // A command's button that shows a text of its own, read as a command's state is.
    struct ToolbarReadout
    {
        std::string widest;    // it is always as wide as this, so a change moves nothing
        std::function<std::string()> text;
        std::function<bool()> alarm;   // in the error color; empty: never
    };

    struct ToolbarItem
    {
        enum class Kind { Command, Separator, DropDown, Readout };
        Kind kind = Kind::Command;
        std::string command;   // its id: what it does, its icon, its tooltip and its state are the command's

        ToolbarDropDown dropDown;
        ToolbarReadout readoutText;

        static ToolbarItem run(const std::string& command) { return ToolbarItem{ Kind::Command, command, {}, {} }; }
        static ToolbarItem separator() { return ToolbarItem{ Kind::Separator, {}, {}, {} }; }
        static ToolbarItem list(ToolbarDropDown dropDown) { return ToolbarItem{ Kind::DropDown, {}, std::move(dropDown), {} }; }
        static ToolbarItem readout(const std::string& command, ToolbarReadout text) { return ToolbarItem{ Kind::Readout, command, {}, std::move(text) }; }
    };

    struct ToolbarSpec
    {
        std::string id;      // "standard"
        std::string title;   // for the list of toolbars
        std::vector<ToolbarItem> items;
        std::function<bool()> shown;   // its context; empty: always shown
    };

    // Which toolbars the user shows, in what order, and which have text: "standard, build text, debug hidden".
    struct ToolbarLayout
    {
        struct Entry
        {
            std::string id;
            bool shown = true;
            bool text = false;   // the commands' names beside their icons
        };
        std::vector<Entry> entries;   // left to right

        // What can't be read is left out.
        static ToolbarLayout parse(const std::string& text);
        std::string format() const;
        Entry* find(const std::string& id);
        const Entry* find(const std::string& id) const;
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

        // The user's layout as text; empty: the default (every toolbar, in the order they were added, icons only).
        std::string layout() const;
        // Doesn't fire onLayoutChanged. A toolbar it doesn't name follows the others, shown.
        void setLayout(const std::string& text);
        newui::Delegate<ToolbarsController> onLayoutChanged;   // the user changed it

        // Fills `item`'s submenu with the toolbars to show or hide, each time it opens.
        void bindMenu(newui::MenuItem& item);

    protected:
        void beforeDestruction() override;

    private:
        struct Bar
        {
            ToolbarSpec spec;
            newui::Toolbar* view = nullptr;         // in the tray
            std::vector<newui::SubView*> items;     // as spec.items, in the tray; null: a separator, or an unknown command
        };

        void applyLayout();
        void changeLayout(const std::string& id, bool ToolbarLayout::Entry::*field);   // the user switches it
        std::vector<const Bar*> barsInOrder() const;
        // One checked entry for each toolbar, running "<command>.<id>".
        void fillMenu(newui::MenuItem& menu, const char* command);
        void fillToolbarsMenu(newui::MenuItem& menu);   // to show or hide, and "Show Text"
        void addMenuCommand(newui::MenuItem& menu, const std::string& text, const std::string& command);
        void showMenu(const newui::Point& at);
        void showOverflow(const newui::Toolbar& toolbar);
        static constexpr const char* kShowCommand = "toolbars.show";
        static constexpr const char* kTextCommand = "toolbars.text";
        static constexpr const char* kResetCommand = "toolbars.reset";

        struct Button
        {
            std::string command;
            std::string bar;                        // its toolbar's id
            newui::ToolbarButton* view = nullptr;   // in the tray
            ToolbarReadout readout;   // no text: the button's icon or name stays
            std::string textRole;     // the view's own, while there is no alarm
        };

        struct List
        {
            ToolbarDropDown spec;
            newui::DropDownList* view = nullptr;   // in the tray
            newui::StringListModel* model = nullptr;   // the view's, a copy of rows()
        };

        void addList(newui::Toolbar& toolbar, const ToolbarDropDown& spec);
        std::string tooltipOf(const newui::SubView& view) const;

        CommandsController& commands_;
        ToolbarTray& tray_;
        std::vector<Bar> bars_;   // as added
        ToolbarLayout layout_;    // every bar's entry, and those of toolbars there aren't
        std::vector<Button> buttons_;
        std::vector<List> lists_;
        bool refreshing_ = false;   // a list's selection is being set, not picked
    };
}
