#include "ViewDesignerController.h"

#include <algorithm>

namespace CodeToolsVsix
{
    void ViewDesignerController::watch(newui::SubView* view)
    {
        if (view == nullptr || !watched_.insert(view).second) {
            return;
        }
        connect(view->onFreeing(), [this, view](newui::Component&) {
            watched_.erase(view);
            auto it = std::find(selected_.begin(), selected_.end(), view);
            if (it != selected_.end()) {
                selected_.erase(it);
                onSelectionChanged(*this);
            }
            return newui::SyncReturn::Handled;
        });
    }

    bool ViewDesignerController::isSelected(const newui::SubView* view) const
    {
        return std::find(selected_.begin(), selected_.end(), view) != selected_.end();
    }

    void ViewDesignerController::selectExclusive(newui::SubView* view)
    {
        selected_.clear();
        if (view != nullptr) {
            watch(view);
            selected_.push_back(view);
        }
        onSelectionChanged(*this);
    }

    void ViewDesignerController::toggleSelection(newui::SubView* view)
    {
        if (view == nullptr) {
            return;
        }
        auto it = std::find(selected_.begin(), selected_.end(), view);
        if (it != selected_.end()) {
            selected_.erase(it);
        } else {
            watch(view);
            selected_.push_back(view);
        }
        onSelectionChanged(*this);
    }

    void ViewDesignerController::clearSelection()
    {
        selected_.clear();
        onSelectionChanged(*this);
    }

    void ViewDesignerController::setSelection(std::vector<newui::SubView*> views)
    {
        for (newui::SubView* view : views) {
            watch(view);
        }
        selected_ = std::move(views);
        onSelectionChanged(*this);
    }
}
