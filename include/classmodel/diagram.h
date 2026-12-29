#pragma once

// A class diagram document (.ctdiagram, docs/class-view-plan.md §3.2) and its layout. The file says which classes a
// diagram shows and where, never what they contain (§1): the members come from the class model. Standard library
// (and lex) only, so the format and the layout are tested without a UI.

#include <cstddef>
#include <map>
#include <string>
#include <vector>

#include "classmodel/classmodel.h"

namespace classmodel {

struct DiagramEntry {
    std::string id;                    // Type::id, or a framework class's declaration id (outside)
    std::string name;                  // qualified: finds the class again when its id changes
    bool outside = false;              // a class outside the project a relation targets: name only, no members
    double x = 0.0;                    // top-left, in diagram units (1 = one pixel at zoom 1)
    double y = 0.0;
    bool placed = false;               // false: the layout places it, once
    std::vector<std::string> folded;   // folded bands, by accessName(): "public", "readable", "protected", "private"

    bool isFolded(Access access) const;
    void setFolded(Access access, bool folded);
};

// Zoom and scroll: one user's view, kept in the private workspace state, never in the shared file.
struct DiagramView {
    double zoom = 1.0;
    double scrollX = 0.0;   // pixels at this zoom: the view's top-left is (scrollX, scrollY) / zoom in diagram units
    double scrollY = 0.0;
};

struct DiagramDocument {
    std::string focus;                  // the class it was opened for ("" none): its private band starts open
    std::vector<DiagramEntry> classes;
    DiagramView view;
    bool hasView = false;               // the file had a `view` (files before it moved out): used once, not written


    DiagramEntry* find(const std::string& id);
    const DiagramEntry* find(const std::string& id) const;
    // Adds a class, unplaced, with the bands a new box starts with (private folded unless it is the focus).
    // Returns the entry (the existing one when it is already shown).
    DiagramEntry& add(const std::string& id, const std::string& name, bool outside);
    bool remove(const std::string& id);
    // Puts a class at x, y, rounded to whole diagram units, and marks it placed. False when it isn't shown.
    bool moveTo(const std::string& id, double x, double y);
};

const char* accessName(Access access);   // "public", "readable", "protected", "private", "" for None

// Reads a .ctdiagram. False (and `error`) when the text isn't a diagram; unknown keys are ignored.
bool parseDiagram(const std::string& text, DiagramDocument& out, std::string* error = nullptr);
// The document as .ctdiagram text. Given the file's previous text, that text is rewritten (lex::json5::rewriteAs):
// its comments and layout stay, only what changed is new.
std::string writeDiagram(const DiagramDocument& document, const std::string& previous = std::string());

// Layout (§3.2 "layout by meaning"): inheritance upward, ownership left to right. Only entries not yet placed move;
// a placed box never does (spatial memory is much of a diagram's value).
struct LayoutSize {
    double width = 0.0;
    double height = 0.0;
};
struct LayoutEdge {
    enum class Kind { Inherits, Owns, Uses };
    std::string from;   // Inherits: the derived class; Owns / Uses: the class with the field
    std::string to;
    Kind kind = Kind::Uses;
};
class DiagramLayout {
public:
    static constexpr double kGapX = 60.0;
    static constexpr double kGapY = 50.0;

    // Places every unplaced entry (sizes by id; an entry without one is laid out as kDefaultSize) and marks it placed.
    // Returns the ids it placed.
    static std::vector<std::string> placeNew(DiagramDocument& document, const std::map<std::string, LayoutSize>& sizes,
                                             const std::vector<LayoutEdge>& edges);
    // "Re-layout": every entry placed again from scratch.
    static void relayout(DiagramDocument& document, const std::map<std::string, LayoutSize>& sizes,
                         const std::vector<LayoutEdge>& edges);

    static constexpr LayoutSize kDefaultSize{ 200.0, 120.0 };
};

} // namespace classmodel
