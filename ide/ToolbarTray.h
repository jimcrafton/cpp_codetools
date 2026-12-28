#pragma once

#include <newui/delegate.h>
#include <newui/runloop.h>
#include <newui/subview.h>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace newui
{
    class DropDownList;
    class Toolbar;
    class ToolbarButton;
}

namespace CodeToolsVsix
{
    class HoverTooltip;
}

namespace codetools
{
    // The band of toolbars under the menu bar: left to right, on to another row when one doesn't fit; one wider than a row
    // gets a button at its end for the items that don't fit. A press on it leaves the keyboard where it is; hidden while no
    // toolbar shows. Base: newui::SubView. Owner: the window's root view (addChild).
    class ToolbarTray : public newui::SubView
    {
    public:
        static constexpr float kButtonSize = 26.0f;
        static constexpr float kTextPadding = 20.0f;   // of a button without an icon, around its text
        static constexpr float kPadding = 2.0f;        // the tray's edges, and between rows
        static constexpr float kToolbarGap = 8.0f;
        static constexpr float kDropDownGap = 4.0f;    // after a drop-down list
        static constexpr const char* kOverflowIcon = "Images/icons/toolbar/overflow.svg";

        ToolbarTray();
        ~ToolbarTray() override;

        // An empty toolbar at the end; `id` names its view ("toolbar.standard").
        newui::Toolbar& addToolbar(const std::string& id);
        // At the end of `toolbar`, sized for its icon, or its text without one; `name` names its view.
        newui::ToolbarButton& addButton(newui::Toolbar& toolbar, const std::string& name, const std::string& icon, const std::string& text);
        // A press on it does take the keyboard, for its list's arrow keys and Escape.
        newui::DropDownList& addDropDown(newui::Toolbar& toolbar, const std::string& name, float width);
        void addSeparator(newui::Toolbar& toolbar);
        void setToolbarShown(newui::Toolbar& toolbar, bool shown);
        // The toolbars left to right; every one of the tray's.
        void setToolbarOrder(const std::vector<newui::Toolbar*>& order);
        // An icon button's text beside its icon, sized to it; empty: the icon alone.
        void setButtonText(newui::ToolbarButton& button, const std::string& text);

        std::size_t rowCount() const { return rows_; }

        // Query (item, text): what a button's or list's tooltip says, asked when it is about to show.
        newui::Delegate<ToolbarTray, newui::SubView&, std::string&> onTooltipWanted;

        // The button at a toolbar's end, for the items that don't fit (those are not visible), was clicked.
        newui::Delegate<ToolbarTray, newui::Toolbar&> onOverflowClicked;
        // A right click on the tray or anything in it, at a point on the screen.
        newui::Delegate<ToolbarTray, const newui::Point&> onMenuWanted;
        // Where a menu for the toolbar's overflow button goes, on the screen.
        newui::Point overflowMenuPoint(const newui::Toolbar& toolbar) const;

        void updateLayout() override;

    protected:
        void beforeDestruction() override;

    private:
        static constexpr long kTooltipDelayMs = 500;
        static constexpr float kTooltipGap = 4.0f;

        struct Band
        {
            newui::Toolbar* toolbar = nullptr;           // both children
            newui::ToolbarButton* overflow = nullptr;
        };

        const Band& bandOf(const newui::Toolbar& toolbar) const;   // throws when it isn't the tray's
        // Hides the items that don't fit in `room`, for the overflow button; the width of the others.
        static float fit(newui::Toolbar& toolbar, float room);
        static void showItem(newui::SubView& item, bool shown);
        static float textWidthOf(newui::ToolbarButton& button, const std::string& text);
        void addMenu(newui::SubView& item);
        void addTooltip(newui::SubView& item);
        void startTooltip(newui::SubView& item);
        void hideTooltip();
        static float widthOf(const newui::Toolbar& toolbar);

        std::vector<Band> bands_;   // left to right
        bool arranging_ = false;    // hiding an item lays its parent out again
        std::size_t rows_ = 1;
        std::unique_ptr<CodeToolsVsix::HoverTooltip> tooltip_;   // a native window, not a component
        newui::RunLoop::TimerHandle tooltipTimer_ = newui::RunLoop::kInvalidTimerHandle;
    };
}
