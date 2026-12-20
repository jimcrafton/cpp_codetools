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
        // A member's (or a class's) problems: the messages the checks after a class edit found (CL-3a), by id.
        using Problems = std::map<std::string, std::vector<std::string>>;

        std::map<std::string, std::shared_ptr<const classmodel::Type>> types;   // id -> type
        std::shared_ptr<const Problems> problems;   // null: none

        const classmodel::Type* find(const std::string& id) const;
        // Classes that name `id` as a direct base, by qualified name.
        std::vector<const classmodel::Type*> derivedFrom(const std::string& id) const;
        // The class with this qualified name (the first, by id, if several); null for none.
        const classmodel::Type* findByName(const std::string& qualifiedName) const;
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

    // A member's row as the Symbols view shows it (icon kind, name, shortened type, badges); diagrams draw the same.
    ExplorerNode memberRow(const classmodel::Type& owner, const classmodel::Field& field);
    ExplorerNode memberRow(const classmodel::Type& owner, const classmodel::Method& method);

    // The row's problems from the snapshot, if it has any: the Error badge, "2 errors", and the messages for hover.
    void addProblems(ExplorerNode& row, const ClassSnapshot& snapshot);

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

        // Class diagrams reading the snapshot. While there is one, the explorer keeps it current outside the Symbols
        // view too; onWanted fires for the first, so the explorer can bring it up to date.
        void addUser();
        void removeUser();
        std::size_t users() const { return users_; }
        newui::Delegate<ClassViewModel> onWanted;

        // The Symbols view's Follow caret chip; diagrams follow it too.
        bool followsCaret() const { return followsCaret_; }
        void setFollowsCaret(bool follow);

        // The class edits' diagnostics, by member id: every snapshot published from now on carries them, and the
        // classes they are about are re-published now (onTypesChanged). onProblemsChanged tells views that build their
        // rows elsewhere (the Symbols tree).
        void setProblems(ClassSnapshot::Problems problems);
        std::shared_ptr<const ClassSnapshot::Problems> problems() const { return problems_; }
        newui::Delegate<ClassViewModel> onProblemsChanged;

    private:
        std::shared_ptr<const ClassSnapshot> withProblems(std::shared_ptr<const ClassSnapshot> snapshot) const;
        std::shared_ptr<const ClassSnapshot::Problems> problems_;
        std::shared_ptr<const ClassSnapshot> snapshot_ = std::make_shared<ClassSnapshot>();
        std::size_t users_ = 0;
        bool followsCaret_ = true;
    };
}
