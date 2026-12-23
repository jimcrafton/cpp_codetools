#pragma once

#include <newui/subview.h>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // The terminal's row of tabs, each with a close button, then a button for a new one (+) and one for the list of
    // profiles. It shows what it is told and says what was clicked.
    // Base: newui::SubView. Owner: its TerminalPanel (addChild).
    class TerminalTabStrip : public newui::SubView
    {
    public:
        static constexpr float kHeight = 26.0f;

        TerminalTabStrip();

        void setTabs(std::vector<std::string> labels, std::size_t selected);

        newui::Delegate<TerminalTabStrip, std::size_t> onSelect;
        newui::Delegate<TerminalTabStrip, std::size_t> onClose;   // its button, or a middle click
        newui::Delegate<TerminalTabStrip> onNew;
        newui::Delegate<TerminalTabStrip, const newui::Point&> onProfiles;   // where a menu opens, on the screen

        void paint(BLContext& ctx) override;
        // Kinds "tab", "close" (both with the tab's label), "new" and "profiles".
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    private:
        static constexpr float kMaxTab = 170.0f;
        static constexpr float kMinTab = 70.0f;
        static constexpr float kButton = 24.0f;
        static constexpr float kClose = 20.0f;

        struct Part
        {
            enum class Kind { Tab, Close, New, Profiles };
            Kind kind = Kind::Tab;
            std::size_t index = 0;
            newui::Rect bounds;
        };

        std::vector<Part> parts() const;   // a tab before its close button
        std::optional<Part> partAt(const newui::Point& at) const;
        newui::SyncReturn handleMouseDown(newui::View& sender, const newui::Point& at, std::uint32_t buttons, std::uint32_t keyMask);
        newui::SyncReturn handleMouseMove(newui::View& sender, const newui::Point& at, std::uint32_t buttons, std::uint32_t keyMask);
        void hover(const std::optional<Part>& part);

        std::vector<std::string> labels_;
        std::size_t selected_ = 0;
        std::optional<Part> hovered_;
    };
}
