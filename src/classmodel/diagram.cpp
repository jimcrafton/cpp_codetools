#include "classmodel/diagram.h"

#include <lex/json5_edit.h>
#include <lex/json5_parser.h>
#include <lex/utf8.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

namespace classmodel {

namespace {

using lex::json5::ASTNode;
using lex::json5::ASTNodeType;
using lex::json5::PrimitiveKind;

const ASTNode* member(const ASTNode& object, const wchar_t* key) {
    for (const auto& child : object.children()) {
        if (child->type == ASTNodeType::Property && child->key == key) {
            return child->valueNode();
        }
    }
    return nullptr;
}

bool readString(const ASTNode* node, std::string& out) {
    if (node == nullptr || node->type != ASTNodeType::Primitive || node->primitive != PrimitiveKind::String) {
        return false;
    }
    out = lex::wideToUtf8(lex::json5::decodeString(node->text()));
    return true;
}

bool readNumber(const ASTNode* node, double& out) {
    if (node == nullptr || node->type != ASTNodeType::Primitive || node->primitive != PrimitiveKind::Number) {
        return false;
    }
    try {
        out = std::stod(lex::wideToUtf8(node->text()));
    } catch (...) {
        return false;
    }
    return std::isfinite(out);
}

bool readBool(const ASTNode* node, bool& out) {
    if (node == nullptr || node->type != ASTNodeType::Primitive || node->primitive != PrimitiveKind::Boolean) {
        return false;
    }
    out = node->text() == L"true";
    return true;
}

std::string quote(const std::string& text) {
    return lex::wideToUtf8(lex::json5::quote(lex::utf8ToWide(text)));
}

// A position or zoom as written: whole numbers without a fraction, the rest to two places.
std::string number(double value) {
    char buffer[64];
    if (std::fabs(value - std::round(value)) < 1e-9) {
        std::snprintf(buffer, sizeof buffer, "%.0f", value);
    } else {
        std::snprintf(buffer, sizeof buffer, "%.2f", value);
    }
    return buffer;
}

struct Box {
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
    double right() const { return x + w; }
    double bottom() const { return y + h; }
};

// Overlap with room to spare: boxes keep a gap between them.
bool crowds(const Box& a, const Box& b) {
    const double gx = DiagramLayout::kGapX / 2.0;
    const double gy = DiagramLayout::kGapY / 2.0;
    return a.x < b.right() + gx && b.x < a.right() + gx && a.y < b.bottom() + gy && b.y < a.bottom() + gy;
}

} // namespace

bool DiagramEntry::isFolded(Access access) const {
    return std::find(folded.begin(), folded.end(), accessName(access)) != folded.end();
}

void DiagramEntry::setFolded(Access access, bool fold) {
    const std::string name = accessName(access);
    auto at = std::find(folded.begin(), folded.end(), name);
    if (fold && at == folded.end()) {
        folded.push_back(name);
    } else if (!fold && at != folded.end()) {
        folded.erase(at);
    }
}

DiagramEntry* DiagramDocument::find(const std::string& id) {
    for (DiagramEntry& entry : classes) {
        if (entry.id == id) {
            return &entry;
        }
    }
    return nullptr;
}

const DiagramEntry* DiagramDocument::find(const std::string& id) const {
    return const_cast<DiagramDocument*>(this)->find(id);
}

DiagramEntry& DiagramDocument::add(const std::string& id, const std::string& name, bool outside) {
    if (DiagramEntry* existing = find(id)) {
        return *existing;
    }
    DiagramEntry entry;
    entry.id = id;
    entry.name = name;
    entry.outside = outside;
    if (!outside && id != focus) {
        entry.folded.push_back(accessName(Access::Private));
    }
    classes.push_back(std::move(entry));
    return classes.back();
}

bool DiagramDocument::moveTo(const std::string& id, double x, double y) {
    DiagramEntry* entry = find(id);
    if (entry == nullptr) {
        return false;
    }
    entry->x = std::round(x);
    entry->y = std::round(y);
    entry->placed = true;
    return true;
}

bool DiagramDocument::remove(const std::string& id) {
    for (auto it = classes.begin(); it != classes.end(); ++it) {
        if (it->id == id) {
            classes.erase(it);
            return true;
        }
    }
    return false;
}

const char* accessName(Access access) {
    switch (access) {
    case Access::Public: return "public";
    case Access::Readable: return "readable";
    case Access::Protected: return "protected";
    case Access::Private: return "private";
    case Access::None: break;
    }
    return "";
}

bool parseDiagram(const std::string& text, DiagramDocument& out, std::string* error) {
    out = DiagramDocument();
    const lex::json5::ParseResult parsed = lex::json5::parse(lex::utf8ToWide(text));
    std::string why;
    if (!parsed.ok() || parsed.root->type != ASTNodeType::Object) {
        why = parsed.errors.empty() ? "not a JSON5 object" : lex::wideToUtf8(parsed.errors.front().message);
    } else {
        const ASTNode& root = *parsed.root;
        readString(member(root, L"focus"), out.focus);
        if (const ASTNode* view = member(root, L"view"); view != nullptr && view->type == ASTNodeType::Object) {
            out.hasView = true;
            readNumber(member(*view, L"zoom"), out.view.zoom);
            readNumber(member(*view, L"scrollX"), out.view.scrollX);
            readNumber(member(*view, L"scrollY"), out.view.scrollY);
            if (out.view.zoom <= 0.0) {
                out.view.zoom = 1.0;
            }
        }
        const ASTNode* classes = member(root, L"classes");
        if (classes != nullptr && classes->type != ASTNodeType::Array) {
            why = "classes must be an array";
        } else if (classes != nullptr) {
            for (const auto& child : classes->children()) {
                if (child->type != ASTNodeType::Object) {
                    continue;   // a comment, or something this version doesn't know
                }
                DiagramEntry entry;
                if (!readString(member(*child, L"id"), entry.id) || entry.id.empty()) {
                    continue;
                }
                readString(member(*child, L"name"), entry.name);
                readBool(member(*child, L"outside"), entry.outside);
                const bool hasX = readNumber(member(*child, L"x"), entry.x);
                const bool hasY = readNumber(member(*child, L"y"), entry.y);
                entry.placed = hasX && hasY;
                if (const ASTNode* folded = member(*child, L"folded"); folded != nullptr && folded->type == ASTNodeType::Array) {
                    for (const auto& band : folded->children()) {
                        std::string name;
                        if (readString(band.get(), name)) {
                            entry.folded.push_back(name);
                        }
                    }
                }
                if (out.find(entry.id) == nullptr) {
                    out.classes.push_back(std::move(entry));
                }
            }
        }
    }
    if (error != nullptr) {
        *error = why;
    }
    return why.empty();
}

std::string writeDiagram(const DiagramDocument& document, const std::string& previous) {
    std::string text = "{\n";
    text += "  type: \"ClassDiagram\",\n";
    if (!document.focus.empty()) {
        text += "  focus: " + quote(document.focus) + ",\n";
    }
    text += "  classes: [\n";
    for (const DiagramEntry& entry : document.classes) {
        // "type" and "name" are what rewriteAs matches an element by, so a moved class keeps its comments.
        text += "    { type: \"Class\", name: " + quote(entry.name) + ", id: " + quote(entry.id);
        if (entry.outside) {
            text += ", outside: true";
        }
        if (entry.placed) {
            text += ", x: " + number(entry.x) + ", y: " + number(entry.y);
        }
        if (!entry.folded.empty()) {
            text += ", folded: [";
            for (std::size_t i = 0; i < entry.folded.size(); ++i) {
                text += (i == 0 ? "" : ", ") + quote(entry.folded[i]);
            }
            text += "]";
        }
        text += " },\n";
    }
    text += "  ],\n}\n";
    if (!previous.empty()) {
        if (std::optional<std::wstring> kept = lex::json5::rewriteAs(lex::utf8ToWide(previous), lex::utf8ToWide(text))) {
            return lex::wideToUtf8(*kept);
        }
    }
    return text;
}

std::vector<Relation> relationsOf(const Type& type) {
    std::vector<Relation> out;
    for (const std::string& base : type.baseIds) {
        Relation r;
        r.fromId = type.id;
        r.toId = base;
        const auto& implemented = type.implementedIds;
        r.kind = std::find(implemented.begin(), implemented.end(), base) != implemented.end() ? RelationKind::Implements
                                                                                              : RelationKind::Inherits;
        out.push_back(std::move(r));
    }
    for (const Field& field : type.fields) {
        if (field.isStatic) {
            continue;
        }
        const Classification& c = field.classification;
        if (c.role != Classification::Role::Relation) {
            continue;
        }
        Relation r;
        r.fromId = type.id;
        r.toId = c.targetId;
        r.kind = c.kind;
        r.multiplicity = c.multiplicity;
        r.certainty = c.certainty;
        r.viaMember = field.name;
        r.container = c.container;
        r.badge = c.badge;
        out.push_back(std::move(r));
    }
    return out;
}

std::vector<std::string> DiagramLayout::placeNew(DiagramDocument& document, const std::map<std::string, LayoutSize>& sizes,
                                                 const std::vector<LayoutEdge>& edges) {
    auto sizeOf = [&sizes](const std::string& id) {
        auto it = sizes.find(id);
        return it != sizes.end() ? it->second : kDefaultSize;
    };
    std::map<std::string, Box> placed;
    for (const DiagramEntry& entry : document.classes) {
        if (entry.placed) {
            const LayoutSize size = sizeOf(entry.id);
            placed[entry.id] = Box{ entry.x, entry.y, size.width, size.height };
        }
    }
    std::vector<std::string> done;
    std::set<std::string> pending;
    for (const DiagramEntry& entry : document.classes) {
        if (!entry.placed) {
            pending.insert(entry.id);
        }
    }

    // Where a box goes next to one already placed, and the way it moves on when that spot is taken.
    struct Spot {
        Box box;
        bool sideways = true;   // shift right (below / above a relative) rather than down (beside one)
        bool found = false;
    };
    auto anchorFor = [&](const std::string& id) {
        const LayoutSize size = sizeOf(id);
        Spot spot;
        auto set = [&](double x, double y, bool sideways) {
            spot.box = Box{ x, y, size.width, size.height };
            spot.sideways = sideways;
            spot.found = true;
        };
        // Inheritance first (bases above), then ownership (owners on the left), then any other use.
        for (const LayoutEdge::Kind kind : { LayoutEdge::Kind::Inherits, LayoutEdge::Kind::Owns, LayoutEdge::Kind::Uses }) {
            for (const LayoutEdge& edge : edges) {
                if (edge.kind != kind) {
                    continue;
                }
                const bool outgoing = edge.from == id;
                const bool incoming = edge.to == id;
                const std::string other = outgoing ? edge.to : edge.from;
                if ((!outgoing && !incoming) || other == id) {
                    continue;
                }
                auto at = placed.find(other);
                if (at == placed.end()) {
                    continue;
                }
                const Box& b = at->second;
                if (kind == LayoutEdge::Kind::Inherits) {
                    if (outgoing) {
                        set(b.x, b.bottom() + kGapY, true);   // below its base
                    } else {
                        set(b.x, b.y - size.height - kGapY, true);   // above the class derived from it
                    }
                } else if (outgoing) {
                    set(b.x - size.width - kGapX, b.y, false);   // left of what it owns or uses
                } else {
                    set(b.right() + kGapX, b.y, false);   // right of its owner
                }
                return spot;
            }
        }
        return spot;
    };

    while (!pending.empty()) {
        // A box with a placed relative goes beside it; with none, the first left (by document order), on its own.
        std::string next;
        Spot spot;
        for (const DiagramEntry& entry : document.classes) {
            if (pending.count(entry.id) == 0) {
                continue;
            }
            spot = anchorFor(entry.id);
            if (spot.found) {
                next = entry.id;
                break;
            }
        }
        if (next.empty()) {
            // A fresh start: prefer the focus, then a class with no base among the pending ones (a root), so its
            // hierarchy grows downward from it.
            auto hasPendingBase = [&](const std::string& id) {
                for (const LayoutEdge& edge : edges) {
                    if (edge.kind == LayoutEdge::Kind::Inherits && edge.from == id && pending.count(edge.to) != 0) {
                        return true;
                    }
                }
                return false;
            };
            if (pending.count(document.focus) != 0 && !hasPendingBase(document.focus)) {
                next = document.focus;
            }
            for (const DiagramEntry& entry : document.classes) {
                if (next.empty() && pending.count(entry.id) != 0 && !hasPendingBase(entry.id)) {
                    next = entry.id;
                }
            }
            for (const DiagramEntry& entry : document.classes) {
                if (next.empty() && pending.count(entry.id) != 0) {
                    next = entry.id;
                }
            }
            const LayoutSize size = sizeOf(next);
            double right = 0.0;
            double top = 0.0;
            bool any = false;
            for (const auto& [id, b] : placed) {
                right = any && right > b.right() + kGapX ? right : b.right() + kGapX;
                top = any && top < b.y ? top : b.y;
                any = true;
            }
            spot.box = Box{ any ? right : 0.0, any ? top : 0.0, size.width, size.height };
            spot.sideways = true;
        }
        // Move on past whatever is in the way, in the spot's direction.
        for (int guard = 0; guard < 1000; ++guard) {
            const Box* blocking = nullptr;
            for (const auto& [id, b] : placed) {
                if (crowds(spot.box, b)) {
                    blocking = &b;
                    break;
                }
            }
            if (blocking == nullptr) {
                break;
            }
            if (spot.sideways) {
                spot.box.x = blocking->right() + kGapX;
            } else {
                spot.box.y = blocking->bottom() + kGapY;
            }
        }
        DiagramEntry* entry = document.find(next);
        entry->x = std::round(spot.box.x);
        entry->y = std::round(spot.box.y);
        entry->placed = true;
        placed[next] = Box{ entry->x, entry->y, spot.box.w, spot.box.h };
        pending.erase(next);
        done.push_back(next);
    }
    return done;
}

void DiagramLayout::relayout(DiagramDocument& document, const std::map<std::string, LayoutSize>& sizes,
                             const std::vector<LayoutEdge>& edges) {
    for (DiagramEntry& entry : document.classes) {
        entry.placed = false;
    }
    placeNew(document, sizes, edges);
}

} // namespace classmodel
