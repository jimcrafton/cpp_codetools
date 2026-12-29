#pragma once

#include "ChangesPanel.h"

#include <newui/subview.h>

#include <cstddef>

namespace newui
{
    class SegmentedControl;
}

namespace codetools
{
    class RepositoryModel;
    class RepositoryView;

    // The Changes panel's body: a switch (gitviews.newui) between what the next commit is made of and what the repository holds.
    // Base: newui::SubView. Owner: the dock panel's body (addChild).
    class GitPanel : public newui::SubView
    {
    public:
        enum class View : std::size_t
        {
            Changes,
            Repository
        };

        GitPanel(GitModel& git, RepositoryModel& repository);

        ChangesPanel& changes() const { return *changes_; }        // children: they live as long as this does
        RepositoryView& repository() const { return *repository_; }
        View view() const;
        void show(View view);

        newui::Delegate<GitPanel> onViewChanged;

    private:
        void switched();
        void countChanges();

        GitModel* model_;   // null once it is gone
        newui::SegmentedControl* views_ = nullptr;   // in the loaded child
        ChangesPanel* changes_ = nullptr;
        RepositoryView* repository_ = nullptr;
        std::size_t counted_ = 0;
        bool renaming_ = false;   // new labels start at the first one: not the user's choice
    };
}
