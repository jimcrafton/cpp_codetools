#include "classmodel/classmodel.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace classmodel {

bool SourceRange::operator==(const SourceRange& o) const {
    return file == o.file && line == o.line && column == o.column && endLine == o.endLine && endColumn == o.endColumn;
}

bool TypeRef::operator==(const TypeRef& o) const {
    return kind == o.kind && spelling == o.spelling && name == o.name && id == o.id && bases == o.bases &&
           arguments == o.arguments && isConst == o.isConst && wrappers == o.wrappers && targetId == o.targetId;
}

bool Field::operator==(const Field& o) const {
    return id == o.id && name == o.name && type == o.type && access == o.access && isStatic == o.isStatic &&
           initializer == o.initializer && origin == o.origin && decl == o.decl && deletedByClass == o.deletedByClass &&
           createdOwnedByClass == o.createdOwnedByClass;
}

bool Method::operator==(const Method& o) const {
    return id == o.id && name == o.name && signature == o.signature && returns == o.returns && access == o.access &&
           isStatic == o.isStatic && isVirtual == o.isVirtual && isPure == o.isPure && isOverride == o.isOverride &&
           isConst == o.isConst && origin == o.origin && decl == o.decl && definition == o.definition;
}

bool Type::operator==(const Type& o) const {
    return id == o.id && name == o.name && qualifiedName == o.qualifiedName && kind == o.kind && language == o.language &&
           accessLevels == o.accessLevels && templateParams == o.templateParams && baseIds == o.baseIds &&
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

void Model::applyRules(Type& type) const {
    for (Field& field : type.fields) {
        const Classification c = rules_.classify(field);
        field.type.wrappers = c.wrappers;
        field.type.targetId = c.targetId;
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
    for (Type& type : rebuilt) {
        applyRules(type);
        returned.insert(type.id);
        fileOf_[type.id] = provider.fileKey(home(type).file);
        auto it = types_.find(type.id);
        if (it == types_.end()) {
            changed.insert(type.id);
            types_.emplace(type.id, std::move(type));
        } else if (it->second != type) {
            changed.insert(type.id);
            it->second = std::move(type);
        }
    }
    // A type whose defining file changed and no longer gives it is gone.
    for (auto it = types_.begin(); it != types_.end();) {
        auto file = fileOf_.find(it->first);
        const bool fromChanged = file != fileOf_.end() && changedKeys.count(file->second) != 0;
        if (fromChanged && returned.count(it->first) == 0) {
            changed.insert(it->first);
            fileOf_.erase(file);
            it = types_.erase(it);
        } else {
            ++it;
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
        const Classification c = rules_.classify(field);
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
