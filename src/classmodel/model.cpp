#include "classmodel/classmodel.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace classmodel {

bool SourceRange::operator==(const SourceRange& o) const {
    return file == o.file && line == o.line && column == o.column && endLine == o.endLine && endColumn == o.endColumn;
}

bool TypeRef::operator==(const TypeRef& o) const {
    return kind == o.kind && spelling == o.spelling && name == o.name && id == o.id && bases == o.bases && outsideId == o.outsideId && arguments == o.arguments && isConst == o.isConst && wrappers == o.wrappers && targetId == o.targetId;
}

bool Field::operator==(const Field& o) const {
    return id == o.id && name == o.name && type == o.type && access == o.access && isStatic == o.isStatic &&
           initializer == o.initializer && origin == o.origin && decl == o.decl && deletedByClass == o.deletedByClass &&
           createdOwnedByClass == o.createdOwnedByClass && classification == o.classification;
}

bool Method::operator==(const Method& o) const {
    return id == o.id && name == o.name && signature == o.signature && returns == o.returns && access == o.access &&
           isStatic == o.isStatic && isVirtual == o.isVirtual && isPure == o.isPure && isOverride == o.isOverride &&
           isConst == o.isConst && origin == o.origin && decl == o.decl && definition == o.definition;
}

bool Type::operator==(const Type& o) const {
    return id == o.id && name == o.name && qualifiedName == o.qualifiedName && kind == o.kind && language == o.language &&
           accessLevels == o.accessLevels && templateParams == o.templateParams && baseIds == o.baseIds &&
           baseNames == o.baseNames && outsideBases == o.outsideBases &&
           baseSpellings == o.baseSpellings && fields == o.fields && methods == o.methods && decl == o.decl &&
           definition == o.definition;
}

bool Relation::operator==(const Relation& o) const {
    return fromId == o.fromId && toId == o.toId && kind == o.kind && multiplicity == o.multiplicity &&
           certainty == o.certainty && viaMember == o.viaMember && container == o.container && badge == o.badge;
}

namespace {

std::string lowered(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

const SourceRange& home(const Type& type) {
    return type.definition ? *type.definition : type.decl;
}

} // namespace

void Model::setRules(RuleTable rules) {
    rules_ = std::move(rules);
    std::vector<std::string> changed;
    for (auto& entry : types_) {
        Type before = entry.second;
        applyRules(entry.second);
        if (before != entry.second) {
            changed.push_back(entry.first);
        }
    }
    if (!changed.empty()) {
        onChanged(changed);
    }
}

Classification Model::classify(const Field& field) const {
    return rules_.classify(field, [this](const std::string& id) { return allBaseNames(id); });
}

std::vector<std::string> Model::allBaseNames(const std::string& id) const {
    std::vector<std::string> names;
    std::set<std::string> seen{ id };
    std::vector<std::string> pending{ id };
    while (!pending.empty() && seen.size() < 256) {
        const std::string current = pending.back();
        pending.pop_back();
        const std::vector<std::string>* ids = nullptr;
        const std::vector<std::string>* baseNames = nullptr;
        if (const Type* type = find(current)) {
            ids = &type->baseIds;
            baseNames = &type->baseNames;
            for (const std::string& spelled : type->baseSpellings) {
                names.push_back(spelled);
            }
            names.insert(names.end(), type->outsideBases.begin(), type->outsideBases.end());
        } else if (auto it = outside_.find(current); it != outside_.end()) {
            ids = &it->second.ids;
            baseNames = &it->second.names;
            names.insert(names.end(), it->second.outside.begin(), it->second.outside.end());
        }
        if (ids == nullptr) {
            continue;
        }
        for (std::size_t i = 0; i < ids->size(); ++i) {
            if (i < baseNames->size()) {
                names.push_back((*baseNames)[i]);
            }
            if (seen.insert((*ids)[i]).second) {
                pending.push_back((*ids)[i]);
            }
        }
    }
    return names;
}

// Classes a type leads to that the model doesn't hold (its bases, its fields' classes): ask the provider for theirs.
void Model::learnOutside(Provider& provider, const Type& type) {
    std::vector<std::string> pending(type.baseIds.begin(), type.baseIds.end());
    std::vector<const TypeRef*> refs;
    for (const Field& field : type.fields) {
        refs.push_back(&field.type);
    }
    while (!refs.empty()) {
        const TypeRef* ref = refs.back();
        refs.pop_back();
        if (ref->kind == TypeRef::Kind::Named && !ref->id.empty()) {
            pending.push_back(ref->id);
        }
        for (const TypeRef& argument : ref->arguments) {
            refs.push_back(&argument);
        }
    }
    std::set<std::string> seen;
    while (!pending.empty() && seen.size() < 256) {
        const std::string id = pending.back();
        pending.pop_back();
        if (!seen.insert(id).second || types_.count(id) != 0) {
            continue;
        }
        Provider::Bases bases;
        if (provider.basesOf(id, bases)) {
            for (const std::string& base : bases.ids) {
                pending.push_back(base);
            }
            outside_[id] = std::move(bases);
        }
    }
}

bool Model::leadsTo(const Type& type, const std::set<std::string>& ids) const {
    for (const Field& field : type.fields) {
        std::vector<const TypeRef*> refs{ &field.type };
        while (!refs.empty()) {
            const TypeRef* ref = refs.back();
            refs.pop_back();
            if (ref->kind == TypeRef::Kind::Named && ids.count(ref->id) != 0) {
                return true;
            }
            for (const TypeRef& argument : ref->arguments) {
                refs.push_back(&argument);
            }
        }
    }
    return false;
}

void Model::applyRules(Type& type) const {
    for (Field& field : type.fields) {
        field.classification = classify(field);
        field.type.wrappers = field.classification.wrappers;
        field.type.targetId = field.classification.targetId;
    }
}

void Model::update(Provider& provider, const std::vector<std::string>& changedFiles) {
    std::set<std::string> changedKeys;
    for (const std::string& file : changedFiles) {
        changedKeys.insert(provider.fileKey(file));
    }

    std::vector<Type> rebuilt = provider.types(changedFiles);
    std::set<std::string> returned;
    std::set<std::string> changed;
    std::set<std::string> basesChanged;   // added, removed, or with other bases
    for (Type& type : rebuilt) {
        applyRules(type);   // so it compares like for like with the held one; applied again once all are in
        returned.insert(type.id);
        fileOf_[type.id] = provider.fileKey(home(type).file);
        auto it = types_.find(type.id);
        if (it == types_.end()) {
            changed.insert(type.id);
            basesChanged.insert(type.id);
            types_.emplace(type.id, std::move(type));
        } else if (it->second != type) {
            changed.insert(type.id);
            if (it->second.baseIds != type.baseIds || it->second.baseNames != type.baseNames ||
                it->second.baseSpellings != type.baseSpellings || it->second.outsideBases != type.outsideBases) {
                basesChanged.insert(type.id);
            }
            it->second = std::move(type);
        }
    }
    // A type whose defining file changed and no longer gives it is gone.
    for (auto it = types_.begin(); it != types_.end();) {
        auto file = fileOf_.find(it->first);
        const bool fromChanged = file != fileOf_.end() && changedKeys.count(file->second) != 0;
        if (fromChanged && returned.count(it->first) == 0) {
            changed.insert(it->first);
            basesChanged.insert(it->first);
            fileOf_.erase(file);
            it = types_.erase(it);
        } else {
            ++it;
        }
    }
    for (const std::string& id : returned) {
        learnOutside(provider, types_.at(id));
    }
    for (const std::string& id : returned) {
        applyRules(types_.at(id));   // after every new type is in: the rules read their bases
    }

    // A class whose bases changed changes what fields of its type (or of a type derived from it) are, wherever they
    // are declared: classify those again and report them too.
    if (!basesChanged.empty()) {
        std::set<std::string> affected = basesChanged;
        bool grew = true;
        while (grew) {
            grew = false;
            for (const auto& entry : types_) {
                if (affected.count(entry.first) != 0) {
                    continue;
                }
                for (const std::string& base : entry.second.baseIds) {
                    if (affected.count(base) != 0) {
                        affected.insert(entry.first);
                        grew = true;
                        break;
                    }
                }
            }
        }
        for (auto& entry : types_) {
            if (returned.count(entry.first) == 0 && leadsTo(entry.second, affected)) {
                const std::vector<Field> before = entry.second.fields;
                applyRules(entry.second);
                if (entry.second.fields != before) {
                    changed.insert(entry.first);   // what its fields are changed, not only what they point at
                }
            }
        }
    }
    if (!changed.empty()) {
        onChanged(std::vector<std::string>(changed.begin(), changed.end()));
    }
}

const Type* Model::find(const std::string& id) const {
    auto it = types_.find(id);
    return it == types_.end() ? nullptr : &it->second;
}

std::vector<const Type*> Model::findByName(const std::string& filter) const {
    const std::string needle = lowered(filter);
    std::vector<const Type*> found;
    for (const auto& entry : types_) {
        if (needle.empty() || lowered(entry.second.qualifiedName).find(needle) != std::string::npos) {
            found.push_back(&entry.second);
        }
    }
    std::sort(found.begin(), found.end(), [](const Type* a, const Type* b) { return a->qualifiedName < b->qualifiedName; });
    return found;
}

std::vector<const Type*> Model::derivedFrom(const std::string& id) const {
    std::vector<const Type*> found;
    for (const auto& entry : types_) {
        const std::vector<std::string>& bases = entry.second.baseIds;
        if (std::find(bases.begin(), bases.end(), id) != bases.end()) {
            found.push_back(&entry.second);
        }
    }
    std::sort(found.begin(), found.end(), [](const Type* a, const Type* b) { return a->qualifiedName < b->qualifiedName; });
    return found;
}

std::vector<Relation> Model::relations(const std::string& id) const {
    std::vector<Relation> out;
    const Type* type = find(id);
    if (type == nullptr) {
        return out;
    }
    for (const std::string& base : type->baseIds) {
        Relation r;
        r.fromId = id;
        r.toId = base;
        r.kind = RelationKind::Inherits;
        out.push_back(std::move(r));
    }
    for (const Field& field : type->fields) {
        if (field.isStatic) {
            continue;
        }
        const Classification& c = field.classification;
        if (c.role != Classification::Role::Relation) {
            continue;
        }
        Relation r;
        r.fromId = id;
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

} // namespace classmodel
