#pragma once

#include "TerminalLinks.h"
#include "TerminalModel.h"
#include "TerminalPainter.h"
#include "TerminalSearch.h"
#include "TerminalSelection.h"

#include <newui/runloop.h>
#include <newui/subview.h>

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace newui
{
    class ScrollBar;
}

namespace codetools
{
    class TerminalFindBar;

    // A terminal to look at and type in: the lines of its model's grid, a scroll bar, the keyboard, and a selection to
    // copy, links to files (Ctrl+click), and find (Ctrl+Shift+F) (docs/feature-roadmap.md, feature 38, TM-2).
    // Base: newui::SubView. Owner: the Terminal panel's body (addChild). It owns its model (createOwned).
    class TerminalView : public newui::SubView
    {
    public:
        TerminalView();

        TerminalModel& model() const { return *model_; }
        // How many cells fit in the view now; nullopt while it is too small to show any (not laid out, or squeezed away).
        std::optional<TerminalSize> fittingSize() const;
        void takeFocus();
        // Shown while no shell runs, in place of how to start one; empty: that again.
        void setNotice(const std::string& notice);

        void openFind();
        void closeFind();

        // Enter while no shell runs: the user wants one.
        newui::Delegate<TerminalView> onStartWanted;
        // Ctrl+Page Down (true) or Ctrl+Page Up.
        newui::Delegate<TerminalView, bool> onSwitchTab;
        // Query: the full path of a file the output names, as TerminalFileFinder; left empty when it must not be a link.
        newui::Delegate<TerminalView, const std::string&, const std::string&, std::string&> onFindFile;
        // A link was followed.
        newui::Delegate<TerminalView, const TerminalLink&> onOpenLink;
        // Another program kept the clipboard: nothing was copied.
        newui::Delegate<TerminalView> onCopyFailed;

        void paint(BLContext& ctx) override;
        // Each line in view (kind "line"), the cursor (kind "cursor", detail "row,column size columnsxrows"), and the selected
        // text (kind "selection") and the link under the pointer (kind "link", detail its file, "|", line, "," column) when
        // there is any; and the match find is at (kind "match") when it is in view.
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    protected:
        void beforeDestruction() override;

    private:
        static constexpr float kPadding = 4.0f;
        static constexpr float kScrollBarWidth = 14.0f;
        static constexpr std::size_t kWheelLines = 3;           // per wheel notch
        static constexpr std::size_t kCopyAttempts = 6;         // each waits about 50 ms for a busy clipboard
        static constexpr float kWheelNotch = 120.0f;
        static constexpr std::size_t kMaxMatches = 10000;
        static constexpr std::uint32_t kMatchAlpha = 70;        // of 255
        static constexpr std::uint32_t kCurrentMatchAlpha = 170;
        static constexpr std::chrono::milliseconds kFindAgain{150};    // after output, while the find bar is open
        static constexpr std::chrono::milliseconds kDragScroll{50};    // a line each, while dragging past the top or bottom
        static constexpr std::chrono::milliseconds kResizeDelay{80};   // while a splitter is dragged the shell is told once

        newui::SyncReturn handleKeyDown(newui::View& sender, std::uint32_t keyMask, int character, int repeats, std::uint32_t key);
        newui::SyncReturn handleKeyPress(newui::View& sender, std::uint32_t keyMask, int character, int repeats, std::uint32_t key);
        newui::SyncReturn handleMouseDown(newui::View& sender, const newui::Point& at, std::uint32_t buttons, std::uint32_t keyMask);
        newui::SyncReturn handleMouseMove(newui::View& sender, const newui::Point& at, std::uint32_t buttons, std::uint32_t keyMask);
        newui::SyncReturn handleMouseUp(newui::View& sender, const newui::Point& at, std::uint32_t buttons, std::uint32_t keyMask);
        newui::SyncReturn handleDoubleClick(newui::View& sender, const newui::Point& at, std::uint32_t buttons, std::uint32_t keyMask);
        newui::SyncReturn handleWheel(newui::View& sender, const newui::Point& at, float delta);
        newui::SyncReturn handleSizeChanged(newui::View& sender, const newui::Size& size);
        bool claimsKey(const newui::View* target, std::uint32_t keyMask, std::uint32_t key) const;

        void readFont();
        void fit();                                // the grid to the view's size
        void send(const std::string& bytes);       // and back to the last lines
        void paste();
        bool copy();                               // false when nothing is selected; the selection stays if it could not copy
        void clearSelection();
        void press(const newui::Point& at, TerminalSelection::Unit unit);
        void dragTo(const newui::Point& at);
        void startDragging();
        void stopDragging();
        std::optional<TerminalPosition> cellUnder(const newui::Point& at) const;   // nullopt outside the lines
        std::optional<TerminalLink> linkUnder(const newui::Point& at);
        void hoverOver(const newui::Point& at, bool ctrl);
        void endHover();
        void openLater(const TerminalLink& link);   // after the event at hand
        void showMenu(const newui::Point& at);
        void search(bool typed);                   // typed: go to the nearest match; else stay
        void stepFind(bool up);
        void showMatch();                          // the current one, scrolled to if it is not in view
        void updateFindCount();
        std::size_t matchNearView() const;         // the lowest one not below the lines in view
        std::size_t firstLine() const;             // the line at the top, as TerminalGrid::line()
        void scrollTo(std::size_t line);
        void scrollBy(bool down, std::size_t lines);
        void updateScrollBar();
        void focusChanged(bool focused);
        newui::Point cellAt(std::size_t row, std::size_t column) const;
        void repaint();

        TerminalModel* model_ = nullptr;
        newui::ScrollBar* scrollBar_ = nullptr;
        TerminalFindBar* findBar_ = nullptr;
        std::vector<TerminalMatch> matches_;       // while the bar is open; newest first
        std::optional<std::size_t> match_;         // the one gone to
        bool searchPosted_ = false;
        TerminalPainter painter_;
        bool focused_ = false;
        bool follows_ = true;             // shows the last lines as they come
        std::size_t top_ = 0;             // else this line stays at the top; counts dropped ones, so it keeps its place
        bool settingScrollBar_ = false;
        float wheel_ = 0.0f;              // turned but not a whole line yet
        char16_t highSurrogate_ = 0;
        std::string notice_;
        TerminalSelection selection_;
        bool dragging_ = false;
        bool followsAfterDrag_ = false;   // it followed at the press and the user has not scrolled since
        std::optional<TerminalLink> hover_;                // the link under the pointer, until the screen changes
        std::optional<TerminalPosition> hoverCell_;        // the cell it was looked up for
        newui::Point dragAt_;
        newui::RunLoop::TimerHandle dragTimer_ = newui::RunLoop::kInvalidTimerHandle;
        std::chrono::steady_clock::time_point doubleClickTime_;   // a press soon after it, near it, is a triple click
        newui::Point doubleClickAt_;
        newui::RunLoop::TimerHandle resizeTimer_ = newui::RunLoop::kInvalidTimerHandle;
        bool fontPosted_ = false;
    };
}
