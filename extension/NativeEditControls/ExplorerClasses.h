#pragma once

// The Symbols view's class rows (docs/class-view-plan.md §3.1): access sections, member badges, Bases and Derived,
// from the class model. The model is updated on the explorer's Symbols worker; what the UI thread reads is a
// ClassSnapshot, which never changes once published.

#include "ExplorerModel.h"

#include <classmodel/classmodel.h>

#include <newui/delegate.h>
#include <newui/models.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // The class model at one moment, shared between the worker that made it and the UI thread. Immutable.
    struct ClassSnapshot
    {
        std::map<std::string, std::shared_ptr<const classmodel::Type>> types;   // id -> type

        const classmodel::Type* find(const std::string& id) const;
        // Classes that name `id` as a direct base, by qualified name.
        std::vector<const classmodel::Type*> derivedFrom(const std::string& id) const;
    };

    // The Symbols view's chips.
    struct SymbolsOptions
    {
        bool classesOnly = false;   // hide free functions and variables (one line says how many)
        bool nonPublic = true;      // protected and private sections
        bool inherited = false;     // members of project bases, greyed

        std::string key() const;    // for the tree cache
    };

    // The rows a class gets from the model: its access sections (fields, then methods), then Bases and Derived.
    // `nested` are the class's own nested types, kept after the sections.
    void fillClassRows(ExplorerNode& classNode, const classmodel::Type& type, std::vector<ExplorerNode> nested,
                       const std::shared_ptr<const ClassSnapshot>& snapshot, const SymbolsOptions& options);

    // A field's relationship badge ("owns *", "refers 0..1", "owns (raw)?") and how sure it is, or "" for none.
    std::string relationBadge(const classmodel::Classification& c);

    // What views read on the UI thread: the latest snapshot. publish() swaps it in and fires onTypesChanged with the ids
    // that changed (the re-fired classmodel::Model::onChanged). Owned by the explorer's view.
    class ClassViewModel : public newui::Model
    {
    public:
        std::shared_ptr<const ClassSnapshot> snapshot() const { return snapshot_; }
        void publish(std::shared_ptr<const ClassSnapshot> snapshot, const std::vector<std::string>& changedIds);

        newui::Delegate<ClassViewModel, const std::vector<std::string>&> onTypesChanged;

    private:
        std::shared_ptr<const ClassSnapshot> snapshot_ = std::make_shared<ClassSnapshot>();
    };
}
