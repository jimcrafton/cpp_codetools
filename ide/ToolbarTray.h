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
    class Toolbar;
    class ToolbarButton;
}

namespace CodeToolsVsix
{
    class HoverTooltip;
}

namespace codetools
{
    // The band of toolbars under the menu bar: left to right, on to another row when one doesn't fit. A press on it leaves
    // the keyboard where it is. Base: newui::SubView. Owner: the window's root view (addChild).
    class ToolbarTray : public newui::SubView
    {
    public:
        static constexpr float kButtonSize = 26.0f;
        static constexpr float kTextPadding = 20.0f;   // of a button without an icon, around its text
        static constexpr float kPadding = 2.0f;        // the tray's edges, and between rows
        static constexpr float kToolbarGap = 8.0f;

        ToolbarTray();
        ~ToolbarTray() override;

        // An empty toolbar at the end; `id` names its view ("toolbar.standard").
        newui::Toolbar& addToolbar(const std::string& id);
        // At the end of `toolbar`, sized for its icon, or its text without one; `name` names its view.
        newui::ToolbarButton& addButton(newui::Toolbar& toolbar, const std::string& name, const std::string& icon, const std::string& text);
        void addSeparator(newui::Toolbar& toolbar);
        void setToolbarShown(newui::Toolbar& toolbar, bool shown);

        std::size_t rowCount() const { return rows_; }

        // Query (button, text): what a button's tooltip says, asked when it is about to show.
        newui::Delegate<ToolbarTray, newui::ToolbarButton&, std::string&> onTooltipWanted;

        void updateLayout() override;

    protected:
        void beforeDestruction() override;

    private:
        static constexpr long kTooltipDelayMs = 500;
        static constexpr float kTooltipGap = 4.0f;

        void startTooltip(newui::ToolbarButton& button);
        void hideTooltip();
        static float widthOf(const newui::Toolbar& toolbar);

        std::vector<newui::Toolbar*> toolbars_;   // children
        std::size_t rows_ = 1;
        std::unique_ptr<CodeToolsVsix::HoverTooltip> tooltip_;   // a native window, not a component
        newui::RunLoop::TimerHandle tooltipTimer_ = newui::RunLoop::kInvalidTimerHandle;
    };
}
