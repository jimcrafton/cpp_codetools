#pragma once

#include "RepositoryModel.h"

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
    class Label;
    class ListView;
}

namespace codetools
{
    class GitModel;

    class RepositoryListItem : public newui::ListItem
    {
    public:
        static constexpr float kEdge = 8.0f;
        static constexpr float kIndent = 26.0f;       // a row's text; a branch's dot is before it
        static constexpr float kGroupIndent = 18.0f;  // a heading's inside a part
        static constexpr float kButtonWidth = 64.0f;  // a heading's, at its right end

        RepositoryListItem() = default;
        void paint(BLContext& ctx, const newui::Rect& rect, std::size_t index, newui::ListController& controller) override;
    };

    // The list's rows, for its items to paint. Base: newui::GroupedListController. Owner: the list view.
    class RepositoryListController : public newui::GroupedListController
    {
    public:
        void setRows(std::vector<RepositoryRow> rows);
        const std::vector<RepositoryRow>& rows() const { return rows_; }

        newui::ListItem* createItem(std::size_t index) override;
        void releaseItem(newui::Item* item) override;

    private:
        std::vector<RepositoryRow> rows_;
        std::vector<std::unique_ptr<RepositoryListItem>> pool_;   // painted with, then handed back
    };

    // Branches, remotes, stashes, tags, worktrees and settings (repositorypanel.newui). It says what the user asks for;
    // RepositoryController does it. Base: newui::SubView. Owner: the GitPanel (addChild).
    class RepositoryView : public newui::SubView
    {
    public:
        RepositoryView(GitModel& git, RepositoryModel& model);

        enum class Action
        {
            Add,    // a heading's button
            Open,   // a double click: what the row is for
            Menu    // the right button, or Enter
        };
        // Posted: outside the views' own events. The point: where a menu goes, on the screen.
        newui::Delegate<RepositoryView, Action, const RepositoryRow&, const newui::Point&> onAction;
        // "git.fetch", "git.pull", "git.push", "git.history". Posted.
        newui::Delegate<RepositoryView, const std::string&> onCommand;

        void automationItems(std::vector<newui::AutomationItem>& out) const override;

    protected:
        void beforeDestruction() override;

    private:
        template <typename T>
        T* need(const char* name);
        void ask(Action action, std::size_t row, const newui::Point& at);
        void refresh();
        void refreshHeader();
        float topOf(std::size_t row) const;   // in the list
        std::optional<std::size_t> rowAt(float y) const;

        GitModel* git_;            // null once it is gone
        RepositoryModel* model_;   // the same
        RepositoryListController* rows_ = nullptr;   // the list's
        // In the loaded child.
        newui::Label* title_ = nullptr;
        newui::Label* about_ = nullptr;
        std::vector<newui::Button*> buttons_;
        newui::ListView* list_ = nullptr;
        std::size_t selectedRow_ = 0;
    };
}
