#pragma once

#include <newui/subview.h>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace newui
{
    class TextField;
}

namespace codetools
{
    // The bar over a terminal's top right corner: what to find, how many there are, match case, up, down and close. Enter
    // and Up go to the match above, Shift+Enter and Down to the one below, Escape closes.
    // Base: newui::SubView. Owner: its TerminalView (addChild), which searches.
    class TerminalFindBar : public newui::SubView
    {
    public:
        static constexpr float kWidth = 380.0f;
        static constexpr float kHeight = 32.0f;

        TerminalFindBar();

        const std::wstring& query() const;
        bool matchCase() const { return matchCase_; }
        // The keyboard to the text, with it selected; `text` replaces it unless empty.
        void begin(const std::wstring& text);
        void setCount(const std::string& count);   // "3 of 12"

        newui::Delegate<TerminalFindBar> onQueryChanged;       // the text or match case
        newui::Delegate<TerminalFindBar, bool> onStep;         // true: up, to what came before
        newui::Delegate<TerminalFindBar> onCloseWanted;

        void paint(BLContext& ctx) override;
        // Kinds "count" (its text), "case" (selected when on), "up", "down" and "close".
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    private:
        static constexpr float kButton = 26.0f;
        static constexpr float kFieldWidth = 180.0f;

        enum class Part { Case, Up, Down, Close };
        static constexpr std::size_t kParts = 4;

        newui::Rect boundsOf(std::size_t part) const;
        newui::Rect countBounds() const;
        std::optional<std::size_t> partAt(const newui::Point& at) const;
        void repaint();

        newui::TextField* field_ = nullptr;   // a child
        std::string count_;
        bool matchCase_ = false;
        std::optional<std::size_t> hovered_;
    };
}
