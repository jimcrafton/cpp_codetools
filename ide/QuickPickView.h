#pragma once

#include <newui/delegate.h>
#include <newui/displayunit.h>
#include <newui/subview.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace newui
{
    class Label;
    class TextField;
}

namespace codetools
{
    class QuickPickModel;

    // The rows of a quick pick: icon, name with the matched letters marked, detail.
    // Base: newui::SubView. Owner: QuickPickView's content (addChild).
    class QuickPickList : public newui::SubView
    {
    public:
        static constexpr newui::DisplayValue kRowHeight{ 24.0f, newui::DisplayUnit::Dip };
        static constexpr newui::DisplayValue kIconSize{ 16.0f, newui::DisplayUnit::Dip };
        static constexpr newui::DisplayValue kInset{ 8.0f, newui::DisplayUnit::Dip };
        static constexpr std::size_t kVisibleRows = 14;

        explicit QuickPickList(QuickPickModel& model);

        // The model changed: the selection is scrolled to, unless only more items came.
        void refresh();
        void paint(BLContext& ctx) override;
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

        // A row was clicked.
        newui::Delegate<QuickPickList, std::size_t> onChosen;

    private:
        float rowHeight() const;
        std::size_t visibleRows() const;   // whole ones
        std::optional<std::size_t> rowAt(const newui::Point& point) const;
        std::string iconOf(std::size_t row) const;

        QuickPickModel& model_;   // outlives the popup
        std::size_t first_ = 0;
        std::optional<std::size_t> selectedItem_;   // and where it was, to keep it in place when items are added
        std::size_t selectedRow_ = 0;
        std::string query_;
    };

    // What the popup shows (quickpick.newui): the text box, the list, a line at the bottom.
    // Base: newui::SubView. Owner: the popup (addChild).
    class QuickPickView : public newui::SubView
    {
    public:
        explicit QuickPickView(QuickPickModel& model);

        void takeFocus();

        // Enter or a click on a row: the selected item. Escape: none.
        newui::Delegate<QuickPickView> onPicked;
        newui::Delegate<QuickPickView> onCancelled;

    private:
        void refresh();
        newui::SyncReturn handleKey(std::uint32_t keyMask, std::uint32_t key);

        QuickPickModel& model_;   // QuickPickController's: outlives the popup
        newui::TextField* field_ = nullptr;   // in the loaded child, as the note
        newui::Label* note_ = nullptr;
        QuickPickList* list_ = nullptr;
    };
}
