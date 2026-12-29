#include "ClassDiagramModel.h"

#include <newui/utils.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

namespace CodeToolsVsix
{
    namespace
    {
        using classmodel::Access;
        namespace fs = std::filesystem;

        const classmodel::TypeRef* findOutside(const classmodel::TypeRef& ref, const std::string& outsideId)
        {
            if (ref.kind == classmodel::TypeRef::Kind::Named && !ref.outsideId.empty() && ref.outsideId == outsideId) {
                return &ref;
            }
            for (const classmodel::TypeRef& argument : ref.arguments) {
                if (const classmodel::TypeRef* found = findOutside(argument, outsideId)) {
                    return found;
                }
            }
            return nullptr;
        }

        float textWidth(const std::string& text, float perChar)
        {
            return static_cast<float>(text.size()) * perChar;
        }

        std::string stereotypeOf(const classmodel::Type& type)
        {
            bool anyPure = false;
            bool allPure = !type.methods.empty();
            for (const classmodel::Method& method : type.methods) {
                const bool special = method.name == type.name || (!method.name.empty() && method.name.front() == '~');
                anyPure = anyPure || method.isPure;
                if (!method.isPure && !special) {
                    allPure = false;
                }
            }
            bool hasData = false;
            for (const classmodel::Field& field : type.fields) {
                hasData = hasData || !field.isStatic;
            }
            if (type.kind == classmodel::TypeKind::Interface || (anyPure && allPure && !hasData)) {
                return "interface";
            }
            if (anyPure) {
                return "abstract";
            }
            if (type.kind == classmodel::TypeKind::Struct) {
                return "struct";
            }
            return std::string();
        }
    }

    bool ClassDiagramModel::load(const std::string& path, std::string& error)
    {
        std::ifstream in(fs::u8path(path), std::ios::binary);
        if (!in) {
            error = "can't read " + path;
            return false;
        }
        std::ostringstream buffer;
        buffer << in.rdbuf();
        std::string text = buffer.str();
        if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) {
            text.erase(0, 3);
        }
        classmodel::DiagramDocument document;
        if (!text.empty() && !classmodel::parseDiagram(text, document, &error)) {
            return false;
        }
        document_ = std::move(document);
        savedText_ = text;
        edits_ = 0;
        const bool moved = resolve();
        rebuild();
        changed(moved);
        return true;
    }

    bool ClassDiagramModel::save(const std::string& path, std::string& error)
    {
        const std::string out = text();
        std::ofstream file(fs::u8path(path), std::ios::binary | std::ios::trunc);
        if (!file || !file.write(out.data(), static_cast<std::streamsize>(out.size()))) {
            error = "can't write " + path;
            return false;
        }
        savedText_ = out;
        changed(false);
        return true;
    }

    std::string ClassDiagramModel::text() const
    {
        return classmodel::writeDiagram(document_, savedText_);
    }

    void ClassDiagramModel::setSnapshot(std::shared_ptr<const ClassSnapshot> snapshot)
    {
        snapshot_ = snapshot != nullptr ? std::move(snapshot) : std::make_shared<ClassSnapshot>();
        const bool moved = resolve();
        rebuild();
        changed(moved);
    }

    bool ClassDiagramModel::resolve()
    {
        bool moved = false;
        if (ready()) {
            for (classmodel::DiagramEntry& entry : document_.classes) {
                if (entry.outside) {
                    continue;
                }
                if (const classmodel::Type* type = snapshot_->find(entry.id)) {
                    pending_.erase(entry.id);
                    if (type->qualifiedName != entry.name) {
                        entry.name = type->qualifiedName;
                        moved = true;
                    }
                    continue;
                }
                // Gone by id (a template now, or re-declared): the same qualified name is the same class.
                const classmodel::Type* byName = snapshot_->findByName(entry.name);
                if (byName != nullptr && document_.find(byName->id) == nullptr) {
                    pending_.erase(entry.id);
                    if (document_.focus == entry.id) {
                        document_.focus = byName->id;
                    }
                    entry.id = byName->id;
                    moved = true;
                }
            }
        }
        return moved;
    }

    const ClassDiagramModel::Box* ClassDiagramModel::box(const std::string& id) const
    {
        for (const Box& b : boxes_) {
            if (b.id == id) {
                return &b;
            }
        }
        return nullptr;
    }

    bool ClassDiagramModel::addClass(const std::string& id, std::optional<newui::Point> at)
    {
        const classmodel::Type* type = snapshot_->find(id);
        if (type == nullptr || document_.find(id) != nullptr) {
            return false;
        }
        classmodel::DiagramEntry& entry = document_.add(id, type->qualifiedName, false);
        if (at.has_value()) {
            entry.x = at->x;
            entry.y = at->y;
            entry.placed = true;
        }
        rebuild();
        edited();
        return true;
    }

    bool ClassDiagramModel::addClassByName(const std::string& qualifiedName, std::optional<newui::Point> at)
    {
        const classmodel::Type* type = snapshot_->findByName(qualifiedName);
        return type != nullptr && addClass(type->id, at);
    }

    std::size_t ClassDiagramModel::addRelated(const std::string& id)
    {
        const classmodel::DiagramDocument more = related(*snapshot_, id);
        std::size_t added = 0;
        for (const classmodel::DiagramEntry& entry : more.classes) {
            if (document_.find(entry.id) == nullptr) {
                document_.add(entry.id, entry.name, entry.outside);
                ++added;
            }
        }
        if (added > 0) {
            rebuild();
            edited();
        }
        return added;
    }

    void ClassDiagramModel::remove(const std::string& id)
    {
        if (document_.remove(id)) {
            rebuild();
            edited();
        }
    }

    void ClassDiagramModel::addPending(const std::string& id, const std::string& qualifiedName, const newui::Point& at)
    {
        if (document_.find(id) != nullptr) {
            return;
        }
        classmodel::DiagramEntry& entry = document_.add(id, qualifiedName, false);
        entry.placed = true;
        entry.x = at.x;
        entry.y = at.y;
        if (snapshot_->find(id) == nullptr) {
            pending_.insert(id);
        }
        rebuild();
        edited();
    }

    void ClassDiagramModel::follow(const std::string& id, const std::string& qualifiedName)
    {
        classmodel::DiagramEntry* entry = document_.find(id);
        if (entry == nullptr) {
            return;
        }
        entry->name = qualifiedName;
        pending_.insert(id);
        resolve();
        rebuild();
        edited();
    }

    void ClassDiagramModel::repoint(const std::string& id, const std::string& newId)
    {
        classmodel::DiagramEntry* entry = document_.find(id);
        const classmodel::Type* type = snapshot_->find(newId);
        if (entry == nullptr || type == nullptr || document_.find(newId) != nullptr) {
            return;
        }
        if (document_.focus == id) {
            document_.focus = newId;
        }
        entry->id = newId;
        entry->name = type->qualifiedName;
        entry->outside = false;
        rebuild();
        edited();
    }

    void ClassDiagramModel::moveBox(const std::string& id, float x, float y)
    {
        classmodel::DiagramEntry* entry = document_.find(id);
        if (entry == nullptr) {
            return;
        }
        document_.moveTo(id, x, y);   // whole units
        rebuild();
        edited();
    }

    void ClassDiagramModel::setFolded(const std::string& id, classmodel::Access access, bool folded)
    {
        classmodel::DiagramEntry* entry = document_.find(id);
        if (entry == nullptr || entry->isFolded(access) == folded) {
            return;
        }
        entry->setFolded(access, folded);
        rebuild();
        edited();
    }

    void ClassDiagramModel::showEmptyBands(const std::string& id)
    {
        if (emptyBandsFor_ == id) {
            return;
        }
        emptyBandsFor_ = id;
        rebuild();
        changed(false);
    }

    void ClassDiagramModel::relayout()
    {
        for (classmodel::DiagramEntry& entry : document_.classes) {
            entry.placed = false;
        }
        rebuild();
        edited();
    }

    classmodel::DiagramDocument ClassDiagramModel::related(const ClassSnapshot& snapshot, const std::string& id)
    {
        classmodel::DiagramDocument document;
        const classmodel::Type* type = snapshot.find(id);
        if (type == nullptr) {
            return document;
        }
        document.focus = id;
        document.add(id, type->qualifiedName, false);
        for (const std::string& base : type->baseIds) {
            if (const classmodel::Type* found = snapshot.find(base)) {
                document.add(base, found->qualifiedName, false);
            }
        }
        for (const classmodel::Type* derived : snapshot.derivedFrom(id)) {
            document.add(derived->id, derived->qualifiedName, false);
        }
        for (const classmodel::Field& field : type->fields) {
            const classmodel::Classification& c = field.classification;
            if (field.isStatic || c.role != classmodel::Classification::Role::Relation || c.targetId.empty() || c.targetId == id) {
                continue;
            }
            if (const classmodel::Type* target = snapshot.find(c.targetId)) {
                document.add(c.targetId, target->qualifiedName, false);
            } else {
                const std::string name = outsideName(field);
                document.add(c.targetId, name.empty() ? c.targetId : name, true);
            }
        }
        return document;
    }

    std::string ClassDiagramModel::outsideName(const classmodel::Field& field)
    {
        const classmodel::TypeRef* ref = findOutside(field.type, field.classification.targetId);
        return ref != nullptr ? ref->name : std::string();
    }

    ClassDiagramModel::Box ClassDiagramModel::makeBox(const classmodel::DiagramEntry& entry) const
    {
        Box box;
        box.id = entry.id;
        box.name = entry.name;
        const classmodel::Type* type = entry.outside ? nullptr : snapshot_->find(entry.id);
        const float x = entry.placed ? static_cast<float>(entry.x) : 0.0f;
        const float y = entry.placed ? static_cast<float>(entry.y) : 0.0f;
        if (type == nullptr) {
            // Outside the project, or not found: a name and one line under it.
            box.state = entry.outside ? State::Outside : State::Missing;
            box.pending = pending_.count(entry.id) != 0;
            const float width = textWidth(box.name, kCharWidth) + kIconWidth + 28.0f;
            const float w = width < kMinWidth * 0.75f ? kMinWidth * 0.75f : width > kMaxWidth ? kMaxWidth : width;
            box.bounds = newui::Rect(x, y, w, kHeaderHeight + 14.0f);
            box.header = newui::Rect(x, y, w, kHeaderHeight + 14.0f);
            return box;
        }
        box.name = type->qualifiedName;
        box.templateArguments = templateArgumentsText(type->templateParams);
        box.kind = type->kind == classmodel::TypeKind::Struct ? ExplorerNode::Kind::Struct : ExplorerNode::Kind::Class;
        box.stereotype = stereotypeOf(*type);
        box.path = type->decl.file;
        box.line = type->decl.line;

        float width = textWidth(box.name + box.templateArguments, kCharWidth) + kIconWidth + 30.0f;
        // While one of its members is dragged, the empty levels show too, after the others (nothing aimed at moves).
        std::vector<Access> levels = type->accessLevels;
        const bool noMembers = type->fields.empty() && type->methods.empty();
        if (noMembers && levels.empty()) {
            levels.push_back(Access::Public);   // a class with no members yet (just added): its band's + adds the first
        }
        const bool dragging = entry.id == emptyBandsFor_;
        if (dragging && type->language != "bob") {   // a bob type's accessLevels are all there are
            for (Access access : { Access::Public, Access::Protected, Access::Private }) {
                bool listed = false;
                for (Access a : type->accessLevels) {
                    listed = listed || a == access;
                }
                if (!listed) {
                    levels.push_back(access);
                }
            }
        }
        std::vector<Band> empties;
        for (Access access : levels) {
            Band band;
            band.access = access;
            band.folded = entry.isFolded(access);
            for (const classmodel::Field& field : type->fields) {
                if (field.access == access) {
                    band.rows.push_back(Row{ memberRow(*type, field), true, newui::Rect() });
                    addProblems(band.rows.back().node, *snapshot_);
                }
            }
            band.fieldCount = band.rows.size();
            for (const classmodel::Method& method : type->methods) {
                if (method.access == access) {
                    band.rows.push_back(Row{ memberRow(*type, method), false, newui::Rect() });
                    addProblems(band.rows.back().node, *snapshot_);
                }
            }
            band.count = band.rows.size();
            if (band.count == 0) {
                if (noMembers) {
                    band.folded = false;
                    box.bands.push_back(std::move(band));
                } else if (dragging) {
                    band.folded = false;
                    empties.push_back(std::move(band));
                }
                continue;
            }
            for (const Row& row : band.rows) {
                float need = kIconWidth + textWidth(row.node.text, kCharWidth) + 12.0f + textWidth(row.node.detail, kMonoCharWidth) + 10.0f;
                for (const std::string& cell : row.node.cells) {
                    need += textWidth(cell, kBadgeCharWidth) + 14.0f;
                }
                width = need > width ? need : width;
            }
            box.bands.push_back(std::move(band));
        }
        for (Band& band : empties) {
            box.bands.push_back(std::move(band));
        }
        const float w = width < kMinWidth ? kMinWidth : width > kMaxWidth ? kMaxWidth : width;
        float at = y;
        const float headerHeight = kHeaderHeight + (box.stereotype.empty() ? 0.0f : kStereotypeHeight);
        box.header = newui::Rect(x, at, w, headerHeight);
        at += headerHeight;
        for (Band& band : box.bands) {
            band.header = newui::Rect(x, at, w, kBandHeight);
            at += kBandHeight;
            if (band.folded) {
                continue;
            }
            for (std::size_t i = 0; i < band.rows.size(); ++i) {
                if (i == band.fieldCount && i > 0) {
                    at += kHairline;
                }
                band.rows[i].bounds = newui::Rect(x, at, w, kRowHeight);
                at += kRowHeight;
            }
        }
        box.bounds = newui::Rect(x, y, w, at - y + kPadding);
        return box;
    }

    void ClassDiagramModel::rebuild()
    {
        edges_.clear();
        for (const classmodel::DiagramEntry& entry : document_.classes) {
            const classmodel::Type* type = entry.outside ? nullptr : snapshot_->find(entry.id);
            if (type == nullptr) {
                continue;
            }
            for (const classmodel::Relation& r : classmodel::relationsOf(*type)) {
                if (r.toId.empty() || r.toId == r.fromId || document_.find(r.toId) == nullptr) {
                    continue;
                }
                Edge edge;
                edge.from = r.fromId;
                edge.to = r.toId;
                edge.member = r.viaMember;
                edge.certainty = r.certainty;
                switch (r.kind) {
                    case classmodel::RelationKind::Inherits:
                    case classmodel::RelationKind::Implements: edge.style = EdgeStyle::Inherits; break;
                    case classmodel::RelationKind::Composes: edge.style = EdgeStyle::Owns; break;
                    case classmodel::RelationKind::Shares: edge.style = EdgeStyle::Shares; break;
                    case classmodel::RelationKind::Weak: edge.style = EdgeStyle::Weak; break;
                    default: edge.style = EdgeStyle::Refers; break;
                }
                if (edge.style != EdgeStyle::Inherits) {
                    if (r.certainty == classmodel::Certainty::Unknown) {
                        edge.style = EdgeStyle::Unknown;
                    }
                    classmodel::Classification c;
                    c.role = classmodel::Classification::Role::Relation;
                    c.kind = r.kind;
                    c.multiplicity = r.multiplicity;
                    c.certainty = r.certainty;
                    c.badge = r.badge;
                    edge.badge = relationBadge(c);
                }
                edges_.push_back(std::move(edge));
            }
        }

        // Boxes never placed are laid out once the classes are known (their sizes depend on them).
        bool unplaced = false;
        for (const classmodel::DiagramEntry& entry : document_.classes) {
            unplaced = unplaced || !entry.placed;
        }
        if (unplaced && ready()) {
            std::map<std::string, classmodel::LayoutSize> sizes;
            for (const classmodel::DiagramEntry& entry : document_.classes) {
                const Box b = makeBox(entry);
                sizes[entry.id] = classmodel::LayoutSize{ b.bounds.width(), b.bounds.height() };
            }
            std::vector<classmodel::LayoutEdge> layoutEdges;
            for (const Edge& edge : edges_) {
                const classmodel::LayoutEdge::Kind kind = edge.style == EdgeStyle::Inherits ? classmodel::LayoutEdge::Kind::Inherits
                                                        : edge.style == EdgeStyle::Owns || edge.style == EdgeStyle::Shares ? classmodel::LayoutEdge::Kind::Owns
                                                        : classmodel::LayoutEdge::Kind::Uses;
                layoutEdges.push_back(classmodel::LayoutEdge{ edge.from, edge.to, kind });
            }
            if (!classmodel::DiagramLayout::placeNew(document_, sizes, layoutEdges).empty()) {
                dirty_ = true;
            }
        }

        boxes_.clear();
        for (const classmodel::DiagramEntry& entry : document_.classes) {
            boxes_.push_back(makeBox(entry));
        }
    }

    void ClassDiagramModel::edited()
    {
        ++edits_;
        changed(true);
    }

    void ClassDiagramModel::setView(const classmodel::DiagramView& view)
    {
        document_.view = view;
        onViewChanged(*this);
    }

    bool ClassDiagramModel::loadText(const std::string& text, std::string& error)
    {
        classmodel::DiagramDocument document;
        if (!classmodel::parseDiagram(text, document, &error)) {
            return false;
        }
        document_ = std::move(document);
        savedText_.clear();   // nothing on disk yet: dirty from the start
        edits_ = 0;
        resolve();
        rebuild();
        changed(true);
        return true;
    }

    bool ClassDiagramModel::restoreText(const std::string& text, std::string& error)
    {
        classmodel::DiagramDocument document;
        if (!classmodel::parseDiagram(text, document, &error)) {
            return false;
        }
        document_ = std::move(document);
        resolve();
        rebuild();
        dirty_ = savedText_ != this->text();
        onChanged(*this);
        return true;
    }

    void ClassDiagramModel::changed(bool dirty)
    {
        if (dirty) {
            dirty_ = true;
        } else if (savedText_ == text()) {
            dirty_ = false;
        }
        onChanged(*this);
    }
}
