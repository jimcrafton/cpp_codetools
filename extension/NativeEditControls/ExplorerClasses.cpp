#include "ExplorerClasses.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <stdexcept>

namespace CodeToolsVsix
{
    namespace
    {
        using K = ExplorerNode::Kind;
        using Tone = ExplorerNode::Tone;

        // A type as the row shows it: shorter, std:: and elaborations dropped ("vector<unique_ptr<Shape>>").
        std::string shortType(std::string text)
        {
            for (const char* drop : { "std::", "class ", "struct ", "enum " }) {
                const std::string needle = drop;
                std::size_t at = 0;
                while ((at = text.find(needle, at)) != std::string::npos) {
                    text.erase(at, needle.size());
                }
            }
            return text;
        }

        std::string lowered(std::string text)
        {
            for (char& c : text) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return text;
        }

        bool isCpp(const classmodel::Type& type) { return type.language.empty() || type.language == "c++"; }
        const char* memberSeparator(const classmodel::Type& owner) { return isCpp(owner) ? "::" : "."; }

        void addBadge(ExplorerNode& row, const std::string& text, Tone tone)
        {
            row.cells.push_back(text);
            row.cellTones.push_back(tone);
        }

        // Badges are columns at the row's right edge, as wide as the widest (the painter's columns are equal).
        void sizeBadges(ExplorerNode& row)
        {
            std::size_t widest = 0;
            for (const std::string& cell : row.cells) {
                if (cell.size() > widest) {
                    widest = cell.size();
                }
            }
            if (widest > 0) {
                row.cellWidth = static_cast<float>(widest) * 6.5f + 14.0f;
            }
        }

        void addOrigin(ExplorerNode& row, classmodel::Origin origin)
        {
            if (origin == classmodel::Origin::Macro) {
                addBadge(row, "macro", Tone::Muted);
            } else if (origin == classmodel::Origin::Conditional) {
                addBadge(row, "#if", Tone::Muted);
            }
        }

        ExplorerNode fieldRow(const classmodel::Type& owner, const classmodel::Field& field, const std::string& from)
        {
            ExplorerNode row;
            row.kind = K::Field;
            row.text = field.name;
            row.detail = shortType(field.type.spelling) + (from.empty() ? std::string() : "   from " + from);
            if (usesTemplateParameter(field.type.spelling, owner.templateParams)) {
                row.detailTone = Tone::Template;
            }
            row.path = field.decl.file;
            row.line = field.decl.line;
            row.spanFirst = field.decl.firstLine;
            row.spanLast = field.decl.endLine;
            row.symbolId = field.id;
            row.search = lowered(owner.qualifiedName + memberSeparator(owner) + field.name);
            addOrigin(row, field.origin);
            if (field.isStatic) {
                addBadge(row, "static", Tone::Muted);
            }
            const std::string badge = relationBadge(field.classification);
            if (!badge.empty()) {
                const classmodel::Certainty certainty = field.classification.certainty;
                addBadge(row, badge, certainty == classmodel::Certainty::Unknown ? Tone::Warn
                                     : certainty == classmodel::Certainty::Declared ? Tone::Accent : Tone::Normal);
            } else if (field.classification.role == classmodel::Classification::Role::Event) {
                addBadge(row, "event", Tone::Muted);
            }
            sizeBadges(row);
            return row;
        }

        ExplorerNode methodRow(const classmodel::Type& owner, const classmodel::Method& method, const std::string& from)
        {
            ExplorerNode row;
            row.kind = K::Function;
            row.text = method.name + templateArgumentsText(method.templateParams) + (isCpp(owner) ? "()" : "");
            row.iconHint = method.name == owner.name ? "ctor" : (!method.name.empty() && method.name.front() == '~') ? "dtor" : "method";
            row.detail = shortType(method.signature) + (from.empty() ? std::string() : "   from " + from);
            std::vector<std::string> params = owner.templateParams;
            params.insert(params.end(), method.templateParams.begin(), method.templateParams.end());
            if (usesTemplateParameter(method.returns.spelling, params)) {
                row.detailTone = Tone::Template;
            }
            row.path = method.decl.file;
            row.line = method.decl.line;
            row.spanFirst = method.decl.firstLine;
            row.spanLast = method.decl.endLine;
            if (method.definition) {
                row.definitionPath = method.definition->file;
                row.definitionLine = method.definition->line;
                row.definitionSpanFirst = method.definition->firstLine;
                row.definitionSpanLast = method.definition->endLine;
            }
            row.symbolId = method.id;
            row.search = lowered(owner.qualifiedName + memberSeparator(owner) + method.name);
            addOrigin(row, method.origin);
            if (!method.templateParams.empty()) {
                addBadge(row, "template", Tone::Template);
            }
            if (method.isStatic) {
                addBadge(row, "static", Tone::Muted);
            }
            if (method.isPure) {
                addBadge(row, isCpp(owner) ? "pure" : "abstract", Tone::Muted);
            } else if (method.isOverride) {
                addBadge(row, "override", Tone::Muted);
            } else if (method.isVirtual) {
                addBadge(row, "virtual", Tone::Muted);
            }
            if (!method.definition && !method.isPure) {
                addBadge(row, "no definition", Tone::Warn);
            }
            sizeBadges(row);
            return row;
        }

        // A row for a class elsewhere (a base, a derived class): it opens the class, and lists more when opened.
        ExplorerNode classLink(const classmodel::Type& type)
        {
            ExplorerNode row;
            row.kind = type.kind == classmodel::TypeKind::Struct ? K::Struct : K::Class;
            row.text = type.qualifiedName;
            row.path = type.decl.file;
            row.line = type.decl.line;
            row.symbolId = type.id;
            return row;
        }

        ExplorerNode outsideLink(const std::string& name)
        {
            ExplorerNode row;
            row.kind = K::Class;
            row.text = name;
            row.detail = "outside the project";
            row.muted = true;
            return row;
        }

        ExplorerNode group(const std::string& title)
        {
            ExplorerNode node;
            node.kind = K::Group;
            node.text = title;
            return node;
        }

        void fillBases(ExplorerNode& node, const classmodel::Type& type, const std::shared_ptr<const ClassSnapshot>& snapshot);

        ExplorerNode basesNode(const classmodel::Type& type, const std::shared_ptr<const ClassSnapshot>& snapshot)
        {
            ExplorerNode bases = group("Bases");
            fillBases(bases, type, snapshot);
            bases.detail = "(" + std::to_string(bases.children.size()) + ")";
            return bases;
        }

        // A class's direct bases: one of ours opens its definition and lists its own bases when opened; one outside the
        // project has the rest of its recorded chain under it.
        void fillBases(ExplorerNode& node, const classmodel::Type& type, const std::shared_ptr<const ClassSnapshot>& snapshot)
        {
            std::set<std::string> underOurs;   // outside names reached through a project base: not repeated here
            for (const std::string& id : type.baseIds) {
                if (const classmodel::Type* base = snapshot->find(id)) {
                    underOurs.insert(base->outsideBases.begin(), base->outsideBases.end());
                }
            }
            for (std::size_t i = 0; i < type.baseIds.size(); ++i) {
                const classmodel::Type* base = snapshot->find(type.baseIds[i]);
                if (base != nullptr) {
                    ExplorerNode row = classLink(*base);
                    if (!base->baseIds.empty() || !base->baseSpellings.empty()) {
                        const std::string id = base->id;
                        row.loaded = false;
                        row.loader = [snapshot, id](ExplorerNode& self) {
                            if (const classmodel::Type* found = snapshot->find(id)) {
                                fillBases(self, *found, snapshot);
                            }
                        };
                    }
                    node.children.push_back(std::move(row));
                    continue;
                }
                const std::string name = i < type.baseNames.size() ? type.baseNames[i] : type.baseIds[i];
                ExplorerNode row = outsideLink(name);
                // The recorded chain is flat (every base, transitively): what follows this base in it is above it.
                bool after = false;
                for (const std::string& above : type.outsideBases) {
                    if (after && underOurs.count(above) == 0) {
                        row.children.push_back(outsideLink(above));
                    }
                    after = after || above == name;
                }
                node.children.push_back(std::move(row));
            }
            for (const std::string& spelled : type.baseSpellings) {
                ExplorerNode row = outsideLink(spelled);
                row.detail = "not resolved";
                node.children.push_back(std::move(row));
            }
        }

        void fillDerived(ExplorerNode& node, const std::string& id, const std::shared_ptr<const ClassSnapshot>& snapshot)
        {
            for (const classmodel::Type* derived : snapshot->derivedFrom(id)) {
                ExplorerNode row = classLink(*derived);
                const std::string derivedId = derived->id;
                if (!snapshot->derivedFrom(derivedId).empty()) {
                    row.loaded = false;
                    row.loader = [snapshot, derivedId](ExplorerNode& self) { fillDerived(self, derivedId, snapshot); };
                }
                node.children.push_back(std::move(row));
            }
            if (node.children.empty()) {
                ExplorerNode none;
                none.kind = K::Note;
                none.text = "No class in the project derives from it.";
                node.children.push_back(std::move(none));
            }
        }

        const char* accessName(classmodel::Access access)
        {
            switch (access) {
                case classmodel::Access::Public: return "public";
                case classmodel::Access::Readable: return "readable";
                case classmodel::Access::Protected: return "protected";
                case classmodel::Access::Private: return "private";
                default: return "members";
            }
        }
    }

    const classmodel::Type* ClassSnapshot::find(const std::string& id) const
    {
        auto it = types.find(id);
        return it == types.end() ? nullptr : it->second.get();
    }

    const classmodel::Type* ClassSnapshot::findByName(const std::string& qualifiedName) const
    {
        for (const auto& entry : types) {
            if (entry.second->qualifiedName == qualifiedName) {
                return entry.second.get();
            }
        }
        return nullptr;
    }

    ExplorerNode memberRow(const classmodel::Type& owner, const classmodel::Field& field)
    {
        return fieldRow(owner, field, std::string());
    }

    ExplorerNode memberRow(const classmodel::Type& owner, const classmodel::Method& method)
    {
        return methodRow(owner, method, std::string());
    }

    std::vector<const classmodel::Type*> ClassSnapshot::derivedFrom(const std::string& id) const
    {
        std::vector<const classmodel::Type*> out;
        for (const auto& entry : types) {
            for (const std::string& base : entry.second->baseIds) {
                if (base == id) {
                    out.push_back(entry.second.get());
                    break;
                }
            }
        }
        std::sort(out.begin(), out.end(), [](const classmodel::Type* a, const classmodel::Type* b) {
            return a->qualifiedName < b->qualifiedName;
        });
        return out;
    }

    std::string SymbolsOptions::key() const
    {
        return std::string(classesOnly ? "c" : "-") + (nonPublic ? "n" : "-") + (inherited ? "i" : "-");
    }

    std::string relationBadge(const classmodel::Classification& c)
    {
        if (c.role != classmodel::Classification::Role::Relation) {
            return std::string();
        }
        if (!c.badge.empty()) {
            return c.badge;   // what the rule says about it: "owns (raw)?", "ownership unknown"
        }
        std::string text;
        switch (c.kind) {
            case classmodel::RelationKind::Composes: text = "owns"; break;
            case classmodel::RelationKind::Shares: text = "shares"; break;
            case classmodel::RelationKind::Weak: text = "weak"; break;
            default: text = "refers"; break;
        }
        switch (c.multiplicity) {
            case classmodel::Multiplicity::Optional: text += " 0..1"; break;
            case classmodel::Multiplicity::Many: text += " *"; break;
            case classmodel::Multiplicity::Keyed: text += " [key]"; break;
            default: break;
        }
        return text;
    }

    void fillClassRows(ExplorerNode& classNode, const classmodel::Type& type, std::vector<ExplorerNode> nested,
                       const std::shared_ptr<const ClassSnapshot>& snapshot, const SymbolsOptions& options)
    {
        // Inherited members: those of our bases, nearest first, as their own class says them (private ones aren't
        // reachable, so they stay out).
        std::vector<const classmodel::Type*> ancestors;
        if (options.inherited) {
            std::set<std::string> seen{ type.id };
            std::vector<std::string> pending(type.baseIds.begin(), type.baseIds.end());
            for (std::size_t i = 0; i < pending.size() && i < 64; ++i) {
                const classmodel::Type* base = snapshot->find(pending[i]);
                if (base == nullptr || !seen.insert(base->id).second) {
                    continue;
                }
                ancestors.push_back(base);
                pending.insert(pending.end(), base->baseIds.begin(), base->baseIds.end());
            }
        }

        std::vector<classmodel::Access> levels = type.accessLevels;
        if (levels.empty()) {
            levels.push_back(classmodel::Access::None);   // an enum, a union without sections
        }
        for (classmodel::Access level : levels) {
            if (!options.nonPublic && level != classmodel::Access::Public && level != classmodel::Access::Readable && level != classmodel::Access::None) {
                continue;
            }
            ExplorerNode section = group(accessName(level));
            section.expandByDefault = level != classmodel::Access::Private;   // private starts folded
            std::size_t own = 0;
            auto addOwn = [&](const classmodel::Type& from, bool inheritedRows) {
                const std::string fromName = inheritedRows ? from.qualifiedName : std::string();
                for (const classmodel::Field& field : from.fields) {
                    if (field.access == level || (level == classmodel::Access::None && !inheritedRows)) {
                        ExplorerNode row = fieldRow(type, field, fromName);
                        row.muted = inheritedRows;
                        if (snapshot) {
                            addProblems(row, *snapshot);
                        }
                        section.children.push_back(std::move(row));
                        own += inheritedRows ? 0 : 1;
                    }
                }
            };
            auto addMethods = [&](const classmodel::Type& from, bool inheritedRows) {
                const std::string fromName = inheritedRows ? from.qualifiedName : std::string();
                for (const classmodel::Method& method : from.methods) {
                    const bool special = method.name == from.name || (!method.name.empty() && method.name.front() == '~');
                    if (inheritedRows && special) {
                        continue;   // constructors and destructors aren't inherited
                    }
                    if (method.access == level || (level == classmodel::Access::None && !inheritedRows)) {
                        ExplorerNode row = methodRow(type, method, fromName);
                        row.muted = inheritedRows;
                        if (snapshot) {
                            addProblems(row, *snapshot);
                        }
                        section.children.push_back(std::move(row));
                        own += inheritedRows ? 0 : 1;
                    }
                }
            };
            // Fields, then methods; inherited ones after the class's own of each kind.
            addOwn(type, false);
            if (level != classmodel::Access::Private) {
                for (const classmodel::Type* base : ancestors) {
                    addOwn(*base, true);
                }
            }
            addMethods(type, false);
            if (level != classmodel::Access::Private) {
                for (const classmodel::Type* base : ancestors) {
                    addMethods(*base, true);
                }
            }
            if (section.children.empty()) {
                continue;   // an empty section isn't shown
            }
            section.detail = "(" + std::to_string(section.children.size()) + ")";
            if (own != section.children.size()) {
                section.detail = "(" + std::to_string(own) + " + " + std::to_string(section.children.size() - own) + " inherited)";
            }
            section.search = classNode.search;   // a filter that finds the class keeps its sections
            classNode.children.push_back(std::move(section));
        }
        for (ExplorerNode& child : nested) {
            classNode.children.push_back(std::move(child));
        }
        if (!type.baseIds.empty() || !type.baseSpellings.empty()) {
            classNode.children.push_back(basesNode(type, snapshot));
        }
        ExplorerNode derived = group("Derived");
        derived.isDerivedList = true;
        derived.symbolId = type.id;
        derived.loaded = false;
        const std::string id = type.id;
        derived.loader = [snapshot, id](ExplorerNode& self) { fillDerived(self, id, snapshot); };
        classNode.children.push_back(std::move(derived));
    }

    void addProblems(ExplorerNode& row, const ClassSnapshot& snapshot)
    {
        if (!snapshot.problems || row.symbolId.empty()) {
            return;
        }
        auto found = snapshot.problems->find(row.symbolId);
        if (found == snapshot.problems->end() || found->second.empty()) {
            return;
        }
        const std::size_t count = found->second.size();
        row.badge = ExplorerNode::Badge::Error;
        addBadge(row, std::to_string(count) + (count == 1 ? " error" : " errors"), ExplorerNode::Tone::Bad);
        sizeBadges(row);
        for (const std::string& message : found->second) {
            row.problems += (row.problems.empty() ? "" : "\n") + message;
        }
    }

    std::shared_ptr<const ClassSnapshot> ClassViewModel::withProblems(std::shared_ptr<const ClassSnapshot> snapshot) const
    {
        if (!snapshot || snapshot->problems == problems_) {
            return snapshot;
        }
        auto copy = std::make_shared<ClassSnapshot>(*snapshot);   // the map of pointers, not the types
        copy->problems = problems_;
        return copy;
    }

    void ClassViewModel::setProblems(ClassSnapshot::Problems problems)
    {
        // The classes that own a member with problems now or before: their rows change.
        std::set<std::string> members;
        for (const auto& entry : problems) {
            members.insert(entry.first);
        }
        if (problems_) {
            for (const auto& entry : *problems_) {
                members.insert(entry.first);
            }
        }
        problems_ = problems.empty() ? nullptr : std::make_shared<const ClassSnapshot::Problems>(std::move(problems));
        std::vector<std::string> owners;
        for (const auto& type : snapshot_->types) {
            bool owns = members.count(type.first) != 0;
            for (const classmodel::Field& f : type.second->fields) {
                owns = owns || members.count(f.id) != 0;
            }
            for (const classmodel::Method& m : type.second->methods) {
                owns = owns || members.count(m.id) != 0;
            }
            if (owns) {
                owners.push_back(type.first);
            }
        }
        snapshot_ = withProblems(snapshot_);
        onProblemsChanged(*this);
        onTypesChanged(*this, owners);
    }

    void ClassViewModel::publish(std::shared_ptr<const ClassSnapshot> snapshot, const std::vector<std::string>& changedIds)
    {
        snapshot_ = withProblems(std::move(snapshot));
        onTypesChanged(*this, changedIds);
        if (!changedIds.empty()) {
            onChanged(*this);
        }
    }

    void ClassViewModel::addUser()
    {
        if (++users_ == 1) {
            onWanted(*this);
        }
    }

    void ClassViewModel::removeUser()
    {
        if (users_ == 0) {
            throw std::runtime_error("ClassViewModel::removeUser: no user to remove");
        }
        --users_;
    }

    void ClassViewModel::setFollowsCaret(bool follow)
    {
        if (followsCaret_ != follow) {
            followsCaret_ = follow;
            onChanged(*this);
        }
    }
}
