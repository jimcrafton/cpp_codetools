#pragma once

#include "DebugController.h"

#include <newui/controllers.h>
#include <newui/controls.h>
#include <newui/delegate.h>
#include <newui/items.h>
#include <newui/models.h>

#include <any>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // Call Stack rows: marker, function, location, module. The marker shows the frame that is stopped (frame 0).
    // Frames that are not the user's (dbg::StackFrame::external) are behind one "External code" row per run of them, which
    // opens and closes; setShowExternal(true) lists them all without it.
    class StackTableModel : public newui::TableModel
    {
    public:
        // selected: the frame to keep in view, so the frames it is among are open. A new stop closes what the user opened.
        void set(std::vector<dbg::StackFrame> frames, std::size_t selected = 0, bool newStop = true);
        void setShowExternal(bool show);
        const std::vector<dbg::StackFrame>& frames() const { return frames_; }

        // The row's frame; null for an "External code" row or past the end.
        const dbg::StackFrame* frameAt(std::size_t row) const;
        // The row that shows the frame with that index; nothing while it is behind a closed row.
        std::optional<std::size_t> rowOf(std::size_t frameIndex) const;
        // An "External code" row: how many frames it stands for (0 for any other), and whether they are listed.
        std::size_t groupSize(std::size_t row) const;
        bool groupOpen(std::size_t row) const;
        void toggleGroup(std::size_t row);

        std::size_t rowCount() const override { return rows_.size(); }
        std::size_t columnCount() const override { return 4; }
        std::string columnTitle(std::size_t column) const override;
        std::any value(const std::any& key = std::any()) override;

    private:
        struct Row
        {
            std::size_t frame = 0;   // a position in frames_; a group's first
            std::size_t group = 0;   // how many frames it stands for; 0: a frame
        };
        void rebuild();

        std::vector<dbg::StackFrame> frames_;
        std::vector<Row> rows_;
        std::set<std::size_t> open_;   // groups, by first frame
        std::size_t selected_ = 0;
        bool showExternal_ = false;
    };

    // Draws the call stack: external frames dimmed, "External code" rows with an open/closed glyph.
    class StackTableController : public newui::TableController
    {
    public:
        newui::TableItem* createItem(std::size_t row, std::size_t col) override;
    };

    // Breakpoints rows: where it was requested ("(off)" when disabled), its condition, and what it bound to: the line it
    // moved to, how many addresses, matched by name only; "pending" until a module has it.
    class BreakpointTableModel : public newui::TableModel
    {
    public:
        void set(std::vector<dbg::BreakpointInfo> breakpoints);
        const std::vector<dbg::BreakpointInfo>& breakpoints() const { return breakpoints_; }

        std::size_t rowCount() const override { return breakpoints_.size(); }
        std::size_t columnCount() const override { return 3; }
        std::string columnTitle(std::size_t column) const override;
        std::any value(const std::any& key = std::any()) override;

    private:
        std::vector<dbg::BreakpointInfo> breakpoints_;
    };

    // The Locals or Watch tree, read live from the DebugController's nodes. An unloaded node that has children
    // reports one placeholder child ("...") so the view shows an expand glyph; DebugPanels loads the real children
    // when the user opens it.
    class VariableTreeModel : public newui::TreeModel
    {
    public:
        VariableTreeModel(DebugController& debug, bool watch) : debug_(debug), watch_(watch) {}

        // Call after the controller's nodes changed.
        void refresh() { onChanged(*this); }

        bool empty() const override;
        std::size_t childCount(const std::vector<std::size_t>& path) const override;
        // key: std::vector<std::size_t>; value: std::string "name = value  (type)", a leading "* " when the value changed.
        std::any value(const std::any& key = std::any()) override;

        static std::string rowText(const DebugController::VarNode& node);

        // The real node at path; nullptr for the "..." placeholder or a stale path.
        const DebugController::VarNode* nodeAt(const std::vector<std::size_t>& path) const { return debug_.nodeAt(watch_, path); }

    private:
        DebugController& debug_;
        bool watch_;
    };

    // Hands the Locals/Watch trees a VariableItem (name | value | type columns) per row.
    class VariableTreeController : public newui::TreeController
    {
    public:
        static constexpr float kNameFraction = 0.34f;
        static constexpr float kValueFraction = 0.40f;

        newui::TreeItem* createItem(const std::vector<std::size_t>& path) override;
    };

    // The debug dock: Call Stack / Locals / Watch / Breakpoints / Console in a TabControl, fed by the
    // DebugController. update() is called from its changed handler (UI thread).
    class DebugPanels
    {
    public:
        explicit DebugPanels(DebugController& debug);

        // The dock: the tabs over a one-line status field (state and the selected frame).
        newui::SubView* view() const { return host_; }
        newui::TabControl* tabs() const { return tabs_; }

        // Refreshes every panel from the controller.
        void update(const DebugController::Report& report);
        void setConsole(const std::string& text);
        void setShowExternalCode(bool show);

        // A frame or breakpoint was picked: show its source line.
        std::function<void(const dbg::SourceLocation&)> onShowSource;

    private:
        static constexpr float kStatusHeight = 22.0f;
        static constexpr float kNoteHeight = 20.0f;

        void syncExpansion(newui::TreeView& tree, bool watch, VariableTreeModel& model);
        void addWatchFromInput();
        void selectStackRow();

        DebugController& debug_;
        newui::SubView* host_ = nullptr;
        newui::TabControl* tabs_ = nullptr;
        newui::TextField* status_ = nullptr;
        newui::TableView* stackView_ = nullptr;
        newui::TableView* breakpointsView_ = nullptr;
        newui::TreeView* localsView_ = nullptr;
        newui::TreeView* watchView_ = nullptr;
        newui::TextField* watchInput_ = nullptr;
        newui::Label* watchNote_ = nullptr;   // in a bob frame: expressions are C++ ones
        newui::TextControl* console_ = nullptr;
        StackTableModel* stackModel_ = nullptr;
        BreakpointTableModel* breakpointModel_ = nullptr;
        VariableTreeModel* localsModel_ = nullptr;
        VariableTreeModel* watchModel_ = nullptr;
        bool updating_ = false;   // a refresh in progress must not look like a user click
        bool syncing_ = false;
    };
}
