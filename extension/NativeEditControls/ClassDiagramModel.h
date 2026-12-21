#pragma once

// A class diagram document (docs/class-view-plan.md §3.2, CL-2): what a .ctdiagram file keeps, and the boxes, bands,
// rows and edges drawn from the explorer's class snapshot. Viewing only; CL-3's edits go through the same model.

#include "ExplorerClasses.h"

#include <classmodel/diagram.h>
#include <newui/geometry.h>
#include <newui/models.h>

#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // Base: newui::Model. Owner: the ClassDiagramCanvas that draws it (createOwned). Geometry is in diagram units
    // (the canvas scales by the zoom).
    class ClassDiagramModel : public newui::Model
    {
    public:
        struct Row
        {
            ExplorerNode node;   // icon kind, name, shortened type (detail), badges (cells, cellTones), declaration
            bool isField = true;
            newui::Rect bounds;
        };
        struct Band
        {
            classmodel::Access access = classmodel::Access::Public;
            std::size_t count = 0;
            bool folded = false;
            newui::Rect header;
            std::vector<Row> rows;       // fields, then methods
            std::size_t fieldCount = 0;  // a hairline after the fields when there are both
        };
        enum class State { Class, Outside, Missing };
        struct Box
        {
            std::string id;
            std::string name;          // qualified
            std::string templateArguments;   // a class template's "<T, N>", drawn after the name in its own color
            std::string stereotype;    // "abstract", "struct", "interface" or ""
            State state = State::Class;
            bool pending = false;      // Missing: a class just added here (CL-3d), not read by the index yet
            ExplorerNode::Kind kind = ExplorerNode::Kind::Class;
            std::string path;          // declaration
            std::size_t line = 0;
            newui::Rect bounds;
            newui::Rect header;
            std::vector<Band> bands;   // empty bands are left out
        };
        enum class EdgeStyle { Inherits, Owns, Shares, Refers, Weak, Unknown };
        struct Edge
        {
            std::string from;
            std::string to;
            EdgeStyle style = EdgeStyle::Refers;
            std::string badge;         // "owns *", "refers 0..1", "ownership unknown"; "" for inheritance
            std::string member;        // the field that makes it
            classmodel::Certainty certainty = classmodel::Certainty::Declared;
        };

        // Geometry, in diagram units.
        static constexpr float kMinWidth = 170.0f;
        static constexpr float kMaxWidth = 380.0f;
        static constexpr float kHeaderHeight = 30.0f;
        static constexpr float kStereotypeHeight = 13.0f;
        static constexpr float kBandHeight = 20.0f;
        static constexpr float kRowHeight = 18.0f;
        static constexpr float kHairline = 5.0f;
        static constexpr float kPadding = 4.0f;
        static constexpr float kCharWidth = 6.8f;       // the estimate a box is sized by; painting ellipsizes
        static constexpr float kMonoCharWidth = 6.2f;
        static constexpr float kBadgeCharWidth = 6.0f;
        static constexpr float kIconWidth = 20.0f;
        static constexpr std::size_t kSplitAbove = 50;  // elements (boxes and edges) before the "split" note

        // The file: false and `error` when it can't be read or isn't a diagram.
        bool load(const std::string& path, std::string& error);
        // A document not on disk yet (a new diagram): dirty until saved.
        bool loadText(const std::string& text, std::string& error);
        // The document as `text` says, keeping what was saved (Undo this turn): dirty unless it matches the file.
        bool restoreText(const std::string& text, std::string& error);
        bool save(const std::string& path, std::string& error);
        std::string text() const;   // what save() writes
        bool isDirty() const { return dirty_; }
        // How many edits the user made since load()/loadText(): automatic placement and moves to a class found by
        // name are not edits.
        std::size_t edits() const { return edits_; }

        // The classes come from here (never parsed by the diagram itself). Ids that are gone are looked for by
        // qualified name, and the box moves to the class found.
        void setSnapshot(std::shared_ptr<const ClassSnapshot> snapshot);
        const ClassSnapshot& snapshot() const { return *snapshot_; }
        // Whether the explorer has read the classes yet: until then no box is "not found" and nothing is laid out.
        bool ready() const { return !snapshot_->types.empty(); }

        const classmodel::DiagramDocument& document() const { return document_; }
        const std::vector<Box>& boxes() const { return boxes_; }
        const Box* box(const std::string& id) const;
        const std::vector<Edge>& edges() const { return edges_; }
        std::size_t elementCount() const { return boxes_.size() + edges_.size(); }

        // Edits (each fires onChanged). `at` is a box's top-left in diagram units; none: laid out.
        bool addClass(const std::string& id, std::optional<newui::Point> at = std::nullopt);
        bool addClassByName(const std::string& qualifiedName, std::optional<newui::Point> at = std::nullopt);
        std::size_t addRelated(const std::string& id);   // how many boxes were added
        void remove(const std::string& id);
        void repoint(const std::string& id, const std::string& newId);   // a missing box to a class found by name
        // A class just made here (Add Class, CL-3d): its box at `at` before the index has read it; it fills in when the
        // snapshot has the id (or the qualified name).
        void addPending(const std::string& id, const std::string& qualifiedName, const newui::Point& at);
        // A class moved to another namespace: the box waits for it under its new name (found by name when read).
        void follow(const std::string& id, const std::string& qualifiedName);
        void moveBox(const std::string& id, float x, float y);
        void setFolded(const std::string& id, classmodel::Access access, bool folded);
        // While a member of this box is dragged, its empty bands show too (somewhere to drop it); "" for none. Not an
        // edit.
        void showEmptyBands(const std::string& id);
        void relayout();
        // Zoom and scroll: not in the file (the workspace keeps them, see onViewChanged), never a reason to save.
        void setView(const classmodel::DiagramView& view);
        newui::Delegate<ClassDiagramModel> onViewChanged;

        // A new document for `id`: the class and one level of its relations (bases, derived classes, field targets).
        static classmodel::DiagramDocument related(const ClassSnapshot& snapshot, const std::string& id);
        // The class outside the project a field leads to: its qualified name ("" if none).
        static std::string outsideName(const classmodel::Field& field);

    private:
        // Entries whose id the snapshot doesn't know, moved to the class with their qualified name; true if any moved.
        bool resolve();
        void rebuild();   // boxes and edges from the document and the snapshot; places what was never placed
        Box makeBox(const classmodel::DiagramEntry& entry) const;
        void changed(bool dirty);
        void edited();   // a user's edit: counted, and the document is dirty

        classmodel::DiagramDocument document_;
        std::shared_ptr<const ClassSnapshot> snapshot_ = std::make_shared<ClassSnapshot>();
        std::vector<Box> boxes_;
        std::vector<Edge> edges_;
        std::string savedText_;   // the file as last read or written: rewriting it keeps its comments
        bool dirty_ = false;
        std::string emptyBandsFor_;
        std::set<std::string> pending_;   // addPending() ids not in the snapshot yet
        std::size_t edits_ = 0;
    };
}
