#include "cpptools/classprovider.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <optional>
#include <set>

namespace cpptools {

namespace {

std::string lowered(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

bool isClass(SymbolKind kind) {
    return kind == SymbolKind::Class || kind == SymbolKind::Struct || kind == SymbolKind::Union ||
           kind == SymbolKind::ClassTemplate || kind == SymbolKind::Enum;
}

bool isMethod(const IndexedSymbol& s) {
    return s.kind == SymbolKind::Method || s.kind == SymbolKind::Constructor || s.kind == SymbolKind::Destructor ||
           (s.kind == SymbolKind::Function && s.access != Access::None);
}

bool isField(const IndexedSymbol& s) {
    return s.kind == SymbolKind::Field || (s.kind == SymbolKind::Variable && (s.flags & MemberStatic) != 0);
}

classmodel::Access accessOf(Access access) {
    switch (access) {
    case Access::Public: return classmodel::Access::Public;
    case Access::Protected: return classmodel::Access::Protected;
    case Access::Private: return classmodel::Access::Private;
    default: return classmodel::Access::None;
    }
}

classmodel::Origin originOf(MemberOrigin origin) {
    switch (origin) {
    case MemberOrigin::Macro: return classmodel::Origin::Macro;
    case MemberOrigin::Conditional: return classmodel::Origin::Conditional;
    default: return classmodel::Origin::Source;
    }
}

classmodel::SourceRange rangeOf(const IndexedSymbol& symbol) {
    classmodel::SourceRange range;
    range.file = symbol.location.file;
    range.line = symbol.location.line;
    range.column = symbol.location.column;
    if (symbol.extentEnd.line != 0) {
        range.firstLine = symbol.extentStart.line;
        range.endLine = symbol.extentEnd.line;
        range.endColumn = symbol.extentEnd.column;
    }
    return range;
}

// The index, asked only about what one update builds; each answer kept for the rest of the update.
class Lookup {
public:
    explicit Lookup(const ProjectIndex& index) : index_(index) {}

    // A class's definition in the project, or null.
    const IndexedSymbol* classDefinition(const std::string& usr) {
        auto it = classes_.find(usr);
        if (it == classes_.end()) {
            std::optional<IndexedSymbol> found;
            for (IndexedSymbol& symbol : index_.declarationsOf(usr)) {
                if (isClass(symbol.kind) && symbol.isDefinition) {
                    found = std::move(symbol);
                    break;
                }
            }
            it = classes_.emplace(usr, std::move(found)).first;
        }
        return it->second ? &*it->second : nullptr;
    }
    // The class a member belongs to ("" when the member isn't indexed).
    std::string parentOf(const std::string& memberUsr) {
        for (const IndexedSymbol& symbol : index_.declarationsOf(memberUsr)) {
            if (!symbol.parentUsr.empty()) {
                return symbol.parentUsr;
            }
        }
        return std::string();
    }
    std::vector<IndexedSymbol> members(const std::string& classUsr) {
        std::vector<IndexedSymbol> out;
        for (IndexedSymbol& symbol : index_.membersOf(classUsr)) {
            if (isField(symbol) || isMethod(symbol)) {
                out.push_back(std::move(symbol));
            }
        }
        return out;
    }
    std::uint32_t facts(const std::string& fieldUsr) { return index_.memberFactsFor(fieldUsr); }
    const OutsideClass* outside(const std::string& usr) {
        auto it = outside_.find(usr);
        if (it == outside_.end()) {
            std::optional<OutsideClass> found;
            OutsideClass cls;
            if (index_.outsideClass(usr, cls)) {
                found = std::move(cls);
            }
            it = outside_.emplace(usr, std::move(found)).first;
        }
        return it->second ? &*it->second : nullptr;
    }

private:
    const ProjectIndex& index_;
    std::map<std::string, std::optional<IndexedSymbol>> classes_;
    std::map<std::string, std::optional<OutsideClass>> outside_;
};

classmodel::TypeRef typeRefOf(Lookup& lookup, const IndexedType& type) {
    classmodel::TypeRef ref;
    switch (type.kind) {
    case IndexedType::Kind::Named: ref.kind = classmodel::TypeRef::Kind::Named; break;
    case IndexedType::Kind::Pointer: ref.kind = classmodel::TypeRef::Kind::Pointer; break;
    case IndexedType::Kind::LReference: ref.kind = classmodel::TypeRef::Kind::LReference; break;
    case IndexedType::Kind::RReference: ref.kind = classmodel::TypeRef::Kind::RReference; break;
    case IndexedType::Kind::Array: ref.kind = classmodel::TypeRef::Kind::Array; break;
    case IndexedType::Kind::TemplateParameter: ref.kind = classmodel::TypeRef::Kind::TemplateParameter; break;
    case IndexedType::Kind::Builtin: ref.kind = classmodel::TypeRef::Kind::Builtin; break;
    case IndexedType::Kind::Other: ref.kind = classmodel::TypeRef::Kind::Other; break;
    }
    ref.spelling = type.spelling;
    ref.name = type.name;
    ref.id = type.project ? type.usr : std::string();
    ref.bases = type.bases;   // recorded only for a class outside the project
    if (type.kind == IndexedType::Kind::Named) {
        // Only forward-declared where the member is (a project header's `namespace newui { class Button; }`), but
        // defined outside the project as another file's parse saw it: a framework class, with that file's chain.
        const OutsideClass* outside = lookup.outside(type.usr);
        const bool definedOutside = outside != nullptr && lookup.classDefinition(type.usr) == nullptr;
        if (type.project && definedOutside) {
            ref.id.clear();
        }
        if (!type.project || definedOutside) {
            ref.outsideId = type.usr;
            if (ref.bases.empty() && outside != nullptr) {
                ref.bases = outside->bases;
            }
        }
    }
    ref.isConst = type.isConst;
    for (const IndexedType& argument : type.arguments) {
        ref.arguments.push_back(typeRefOf(lookup, argument));
    }
    return ref;
}

classmodel::Type build(Lookup& lookup, const IndexedSymbol& cls) {
    classmodel::Type type;
    type.id = cls.usr;
    type.name = cls.name + cls.templateArgs;
    type.qualifiedName = cls.qualifiedName + cls.templateArgs;
    type.language = "c++";
    switch (cls.kind) {
    case SymbolKind::Struct: type.kind = classmodel::TypeKind::Struct; break;
    case SymbolKind::Union: type.kind = classmodel::TypeKind::Union; break;
    case SymbolKind::Enum: type.kind = classmodel::TypeKind::Enum; break;
    default: type.kind = classmodel::TypeKind::Class; break;
    }
    if (type.kind != classmodel::TypeKind::Enum) {
        type.accessLevels = { classmodel::Access::Public, classmodel::Access::Protected, classmodel::Access::Private };
    }
    type.templateParams = cls.templateParams;
    for (std::size_t i = 0; i < cls.bases.size(); ++i) {
        const std::string usr = i < cls.baseUsrs.size() ? cls.baseUsrs[i] : std::string();
        if (!usr.empty()) {
            type.baseIds.push_back(usr);
            type.baseNames.push_back(cls.bases[i]);
        } else {
            type.baseSpellings.push_back(cls.bases[i]);
        }
    }
    type.outsideBases = cls.outsideBases;
    type.decl = rangeOf(cls);
    type.definition = type.decl;

    const std::vector<IndexedSymbol> members = lookup.members(cls.usr);
    // Declarations in the class body first, in order; out-of-line definitions (other files, later offsets) after.
    std::vector<const IndexedSymbol*> ordered;
    for (const IndexedSymbol& s : members) {
        ordered.push_back(&s);
    }
    const std::string home = lowered(cls.location.file);
    std::stable_sort(ordered.begin(), ordered.end(), [&home](const IndexedSymbol* a, const IndexedSymbol* b) {
        const bool aHome = lowered(a->location.file) == home;
        const bool bHome = lowered(b->location.file) == home;
        if (aHome != bHome) {
            return aHome;
        }
        return aHome && a->location.offset < b->location.offset;
    });

    std::map<std::string, std::size_t> fieldAt;
    std::map<std::string, std::size_t> methodAt;
    for (const IndexedSymbol* s : ordered) {
        if (isField(*s)) {
            auto at = fieldAt.find(s->usr);
            if (at != fieldAt.end()) {
                continue;   // a static member's out-of-line definition: the declaration in the class is the field
            }
            classmodel::Field field;
            field.id = s->usr;
            field.name = s->name;
            field.type = typeRefOf(lookup, s->type);
            field.type.spelling = s->typeSpelling;
            field.access = accessOf(s->access);
            field.isStatic = (s->flags & MemberStatic) != 0;
            if (s->hasInitializer) {
                field.initializer = s->initializer;
            }
            field.origin = originOf(s->origin);
            field.decl = rangeOf(*s);
            const std::uint32_t facts = lookup.facts(s->usr);
            field.deletedByClass = (facts & FieldDeleted) != 0;
            field.createdOwnedByClass = (facts & FieldCreatedOwned) != 0;
            fieldAt[s->usr] = type.fields.size();
            type.fields.push_back(std::move(field));
            continue;
        }
        auto at = methodAt.find(s->usr);
        if (at != methodAt.end()) {
            classmodel::Method& method = type.methods[at->second];
            if (s->isDefinition) {
                method.definition = rangeOf(*s);
            }
            continue;
        }
        classmodel::Method method;
        method.id = s->usr;
        method.name = s->name;
        method.signature = s->signature;
        method.returns = typeRefOf(lookup, s->type);
        method.returns.spelling = s->typeSpelling;
        method.access = accessOf(s->access);
        method.isStatic = (s->flags & MemberStatic) != 0;
        method.isVirtual = (s->flags & MemberVirtual) != 0;
        method.isPure = (s->flags & MemberPure) != 0;
        method.isOverride = (s->flags & MemberOverride) != 0;
        method.isConst = (s->flags & MemberConst) != 0;
        method.templateParams = s->templateParams;
        method.origin = originOf(s->origin);
        method.decl = rangeOf(*s);
        if (s->isDefinition) {
            method.definition = method.decl;
        }
        methodAt[s->usr] = type.methods.size();
        type.methods.push_back(std::move(method));
    }
    return type;
}

} // namespace

CppClassProvider::CppClassProvider(ProjectIndex& index, UnsavedText unsaved)
    : index_(index), unsaved_(std::move(unsaved)) {}

bool CppClassProvider::basesOf(const std::string& id, Bases& out) {
    for (const IndexedSymbol& symbol : index_.declarationsOf(id)) {
        if (!isClass(symbol.kind) || !symbol.isDefinition) {
            continue;
        }
        out = Bases();
        for (std::size_t i = 0; i < symbol.bases.size() && i < symbol.baseUsrs.size(); ++i) {
            if (!symbol.baseUsrs[i].empty()) {
                out.ids.push_back(symbol.baseUsrs[i]);
                out.names.push_back(symbol.bases[i]);
            }
        }
        out.outside = symbol.outsideBases;
        return true;
    }
    return false;
}

std::string CppClassProvider::fileKey(const std::string& path) const {
    return lowered(ProjectIndex::normalizePath(path));
}

std::vector<classmodel::Type> CppClassProvider::types(const std::vector<std::string>& files) {
    if (!parses_) {
        return typesOfIndexed(files);
    }
    // Bring the index up to date for these files: an open editor from its buffer, the rest from disk when changed.
    std::vector<std::string> fromDisk;
    for (const std::string& file : files) {
        std::string text;
        if (unsaved_ && unsaved_(file, text)) {
            index_.updateFile(file, &text);
        } else {
            fromDisk.push_back(file);
        }
    }
    if (!fromDisk.empty()) {
        index_.indexFiles(fromDisk, {}, 1);
    }
    return typesOfIndexed(files);
}

std::vector<classmodel::Type> CppClassProvider::typesOfIndexed(const std::vector<std::string>& files) const {
    // What the files touch: the classes they define, the classes they declare or define members of, and the classes
    // whose fields their code deletes or creates. Only those are asked about.
    Lookup lookup(index_);
    std::set<std::string> touched;
    for (const std::string& file : files) {
        for (const IndexedSymbol& symbol : index_.symbolsIn(file)) {
            if (isClass(symbol.kind) && symbol.isDefinition) {
                touched.insert(symbol.usr);
            } else if (!symbol.parentUsr.empty() && (isField(symbol) || isMethod(symbol)) &&
                       lookup.classDefinition(symbol.parentUsr) != nullptr) {
                touched.insert(symbol.parentUsr);
            }
        }
        for (const MemberFact& fact : index_.memberFactsIn(file)) {
            const std::string parent = lookup.parentOf(fact.fieldUsr);
            if (!parent.empty()) {
                touched.insert(parent);
            }
        }
    }
    std::vector<classmodel::Type> built;
    for (const std::string& usr : touched) {
        if (const IndexedSymbol* cls = lookup.classDefinition(usr)) {
            built.push_back(build(lookup, *cls));
        }
    }
    return built;
}

} // namespace cpptools
