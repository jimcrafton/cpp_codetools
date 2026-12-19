#include "DetachedItemKeeper.h"

#include <newui/menus.h>
#include <newui/subview.h>

#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace CodeToolsVsix
{
    namespace
    {
        // UI thread only, like the items.
        std::unordered_map<newui::Component*, std::weak_ptr<DetachedItemKeeper>>& keepers()
        {
            static std::unordered_map<newui::Component*, std::weak_ptr<DetachedItemKeeper>> map;
            return map;
        }
    }

    std::shared_ptr<DetachedItemKeeper> DetachedItemKeeper::of(newui::Component* item)
    {
        if (item == nullptr) {
            throw std::runtime_error("DetachedItemKeeper::of: no item");
        }
        auto& map = keepers();
        auto it = map.find(item);
        if (it != map.end()) {
            if (std::shared_ptr<DetachedItemKeeper> existing = it->second.lock()) {
                return existing;
            }
        }
        std::shared_ptr<DetachedItemKeeper> keeper(new DetachedItemKeeper(item));
        map[item] = keeper;
        return keeper;
    }

    DetachedItemKeeper::DetachedItemKeeper(newui::Component* item) : item_(item)
    {
        freeing_ = item->onFreeing().add([this](newui::Component& freed) {
            keepers().erase(&freed);
            item_ = nullptr;
            return newui::SyncReturn::Handled;
        });
    }

    DetachedItemKeeper::~DetachedItemKeeper()
    {
        if (item_ == nullptr) {
            return;
        }
        newui::Component* item = std::exchange(item_, nullptr);
        keepers().erase(item);
        freeing_.disconnect();
        if (isDetached(*item) && !item->isDestroying()) {
            item->free();
        }
    }

    bool DetachedItemKeeper::isDetached(const newui::Component& item)
    {
        if (item.owner() != nullptr) {
            return false;
        }
        if (const auto* view = dynamic_cast<const newui::SubView*>(&item)) {
            return view->parent() == nullptr;
        }
        if (const auto* menuItem = dynamic_cast<const newui::MenuItem*>(&item)) {
            return menuItem->parent() == nullptr;
        }
        return true;
    }

    void keepWhileDetached(newui::UndoableAction& action, const std::vector<newui::Component*>& items)
    {
        std::vector<std::shared_ptr<DetachedItemKeeper>> kept;
        kept.reserve(items.size());
        for (newui::Component* item : items) {
            kept.push_back(DetachedItemKeeper::of(item));
        }
        if (action.doIt) {
            action.doIt = [inner = std::move(action.doIt), kept] { inner(); };
        }
        if (action.undoIt) {
            action.undoIt = [inner = std::move(action.undoIt), kept] { inner(); };
        }
    }
}
