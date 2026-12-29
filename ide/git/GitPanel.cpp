#include "GitPanel.h"

#include "GitModel.h"
#include "RepositoryView.h"

#include <newui/bundle.h>
#include <newui/layout.h>
#include <newui/segmentedcontrol.h>

#include <stdexcept>

namespace codetools
{
    GitPanel::GitPanel(GitModel& git, RepositoryModel& repository) : model_(&git)
    {
        setName("gitPanel");
        setVisible(true);
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* header = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("gitviews"));
        views_ = header != nullptr ? header->findView<newui::SegmentedControl>("gitViews") : nullptr;
        if (views_ == nullptr)
        {
            throw std::runtime_error("GitPanel: gitviews.newui cannot be loaded, or has no gitViews");
        }
        addChild(header);
        changes_ = new ChangesPanel(git);
        repository_ = new RepositoryView(git, repository);
        for (newui::SubView* view : { static_cast<newui::SubView*>(changes_), static_cast<newui::SubView*>(repository_) })
        {
            view->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
            addChild(view);
        }
        repository_->setVisible(false);
        connect(views_->onSelectionChanged, [this](newui::SegmentedControl&) {
            if (!renaming_)
            {
                switched();
            }
            return newui::SyncReturn::Handled;
        });
        connect(git.onChanged, [this](newui::Model&) {
            countChanges();
            return newui::SyncReturn::Ignored;
        });
        connect(git.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        countChanges();
    }

    GitPanel::View GitPanel::view() const
    {
        return static_cast<View>(views_->selectedIndex());
    }

    void GitPanel::show(View view)
    {
        views_->setSelectedIndex(static_cast<std::size_t>(view));
    }

    void GitPanel::switched()
    {
        changes_->setVisible(view() == View::Changes);
        repository_->setVisible(view() == View::Repository);
        updateLayout();
        onViewChanged(*this);
    }

    void GitPanel::countChanges()
    {
        const std::size_t count = model_ != nullptr && model_->ready() ? model_->changedCount() : 0;
        if (count == counted_)
        {
            return;
        }
        counted_ = count;
        const std::size_t shown = views_->selectedIndex();
        renaming_ = true;
        views_->setSegments({ count == 0 ? "Changes" : "Changes (" + std::to_string(count) + ")", "Repository" });
        views_->setSelectedIndex(shown);
        renaming_ = false;
    }
}
