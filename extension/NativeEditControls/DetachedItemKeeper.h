#pragma once

#include <newui/component.h>
#include <newui/delegate.h>
#include <newui/undostack.h>

#include <memory>
#include <vector>

namespace CodeToolsVsix
{
    // Keeps an item (a view, menu item, tab page ...) that undo entries can leave detached: out of
    // its tree and owned by nothing. Every entry naming the item shares one keeper; when the last
    // of them goes (the stack clears, or a push drops the redo entries), the item is freed if it
    // is detached then. If something else frees it first, the keeper forgets it.
    class DetachedItemKeeper
    {
    public:
        // The keeper for item, shared with every other entry that names it.
        static std::shared_ptr<DetachedItemKeeper> of(newui::Component* item);

        ~DetachedItemKeeper();
        DetachedItemKeeper(const DetachedItemKeeper&) = delete;
        DetachedItemKeeper& operator=(const DetachedItemKeeper&) = delete;

        newui::Component* item() const { return item_; }

        // No owner and no parent (a view's parent view, a menu item's parent item).
        static bool isDetached(const newui::Component& item);

    private:
        explicit DetachedItemKeeper(newui::Component* item);

        newui::Component* item_;
        newui::ScopedConnection freeing_;
    };

    // Makes action keep items (see DetachedItemKeeper) for as long as it lives. Name only what the
    // action itself takes out of its tree: anything else parentless and unowned (a test's bare
    // control) would be freed with the last step.
    void keepWhileDetached(newui::UndoableAction& action, const std::vector<newui::Component*>& items);
}
