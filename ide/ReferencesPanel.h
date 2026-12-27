#pragma once

#include <SymbolQueries.h>

#include <newui/delegate.h>
#include <newui/groupedlist.h>
#include <newui/subview.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace newui
{
    class Button;
    class DropDownList;
    class Label;
    class ListView;
}

namespace codetools
{
    class ReferencesModel;

    // One row: a file's heading, or a use with its line, its kind and the name marked.
    struct ReferenceRow
    {
        std::string heading;                 // "" for a use
        CodeToolsVsix::SymbolUsePlace use;
        std::size_t position = 0;            // in ReferencesModel::visible()
        std::string text() const;            // as the list's model has it
    };

    class ReferenceListItem : public newui::ListItem
    {
    public:
        ReferenceListItem() = default;
        void paint(BLContext& ctx, const newui::Rect& rect, std::size_t index, newui::ListController& controller) override;
    };

    // The list's rows, for its items to paint. Base: newui::GroupedListController. Owner: the list view.
    class ReferencesListController : public newui::GroupedListController
    {
    public:
        void setRows(std::vector<ReferenceRow> rows);
        const std::vector<ReferenceRow>& rows() const { return rows_; }

        newui::ListItem* createItem(std::size_t index) override;
        void releaseItem(newui::Item* item) override;

    private:
        std::vector<ReferenceRow> rows_;
        std::vector<std::unique_ptr<ReferenceListItem>> pool_;   // painted with, then handed back
    };

    // What the References panel shows (referencespanel.newui): the uses of a symbol by file, a filter by kind, a pin that
    // keeps a search when the next comes, and for a rename's preview an Apply button.
    // Base: newui::SubView. Owner: the dock panel's body (addChild).
    class ReferencesPanel : public newui::SubView
    {
    public:
        explicit ReferencesPanel(ReferencesModel& model);

        // The keyboard to the list.
        void takeFocus();
        void automationItems(std::vector<newui::AutomationItem>& out) const override;

        // A row was clicked, or Enter pressed on it: its position in ReferencesModel::visible().
        newui::Delegate<ReferencesPanel, std::size_t> onOpen;
        // Apply, on a rename's preview.
        newui::Delegate<ReferencesPanel> onApply;

    protected:
        void beforeDestruction() override;

    private:
        template <typename T>
        T* need(const char* name);
        void refresh();
        void openSelected();
        std::optional<std::size_t> selectedPosition() const;

        ReferencesModel* model_;   // null once it is gone
        ReferencesListController* rows_ = nullptr;   // the list's
        // In the loaded child.
        newui::Label* summary_ = nullptr;
        newui::DropDownList* searches_ = nullptr;
        newui::DropDownList* kinds_ = nullptr;
        newui::Button* pin_ = nullptr;
        newui::Button* apply_ = nullptr;
        newui::ListView* list_ = nullptr;
        bool filling_ = false;   // the views are being set from the model
        std::size_t selectedRow_ = 0;
    };
}
