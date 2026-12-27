#include "cpptools/projectindex.h"

#include "cpptools/compileflags.h"
#include "cpptools/log.h"
#include "cpptools/parser.h"
#include "clangunit.h"
#include "clangutil.h"

#include <clang-c/Index.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <thread>
#include <tuple>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace cpptools {

namespace fs = std::filesystem;
using detail::toStdString;

namespace {

std::string lowered(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// The key a path is compared by: case-folded, since the files are on Windows.
std::string keyOf(const std::string& normalizedPath) { return lowered(normalizedPath); }

std::uint64_t hashArgs(const std::vector<std::string>& args) {
    std::uint64_t hash = 1469598103934665603ull;   // FNV-1a
    for (const std::string& arg : args) {
        for (unsigned char c : arg) {
            hash = (hash ^ c) * 1099511628211ull;
        }
        hash = (hash ^ 0x1F) * 1099511628211ull;
    }
    return hash;
}

// FNV-1a of the file's bytes; 0 if it cannot be read.
std::uint64_t hashFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return 0;
    std::uint64_t hash = 1469598103934665603ull;
    char buffer[1 << 15];
    while (in) {
        in.read(buffer, sizeof buffer);
        const std::streamsize got = in.gcount();
        for (std::streamsize i = 0; i < got; ++i) hash = (hash ^ static_cast<unsigned char>(buffer[i])) * 1099511628211ull;
    }
    return hash == 0 ? 1 : hash;
}

// The same hash of text in memory.
std::uint64_t hashText(const std::string& text) {
    std::uint64_t hash = 1469598103934665603ull;
    for (unsigned char c : text) hash = (hash ^ c) * 1099511628211ull;
    return hash == 0 ? 1 : hash;
}

bool statFile(const std::string& path, std::int64_t& modified, std::uint64_t& size) {
    std::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    if (ec) return false;
    const auto bytes = fs::file_size(path, ec);
    if (ec) return false;
    modified = static_cast<std::int64_t>(time.time_since_epoch().count());
    size = static_cast<std::uint64_t>(bytes);
    return true;
}

SymbolKind kindOf(CXCursorKind kind) {
    switch (kind) {
        case CXCursor_Namespace: return SymbolKind::Namespace;
        case CXCursor_ClassDecl: return SymbolKind::Class;
        case CXCursor_StructDecl: return SymbolKind::Struct;
        case CXCursor_UnionDecl: return SymbolKind::Union;
        case CXCursor_EnumDecl: return SymbolKind::Enum;
        case CXCursor_ClassTemplate: return SymbolKind::ClassTemplate;
        case CXCursor_FunctionDecl:
        case CXCursor_FunctionTemplate: return SymbolKind::Function;
        case CXCursor_CXXMethod:
        case CXCursor_ConversionFunction: return SymbolKind::Method;
        case CXCursor_Constructor: return SymbolKind::Constructor;
        case CXCursor_Destructor: return SymbolKind::Destructor;
        case CXCursor_FieldDecl: return SymbolKind::Field;
        case CXCursor_VarDecl: return SymbolKind::Variable;
        case CXCursor_TypedefDecl:
        case CXCursor_TypeAliasDecl: return SymbolKind::Typedef;
        default: return SymbolKind::Other;
    }
}

bool isScope(CXCursorKind kind) {
    switch (kind) {
        case CXCursor_Namespace:
        case CXCursor_ClassDecl:
        case CXCursor_StructDecl:
        case CXCursor_UnionDecl:
        case CXCursor_ClassTemplate:
        case CXCursor_EnumDecl:
            return true;
        default:
            return false;
    }
}

// "outer::inner::name" - the enclosing namespaces and types, left out when anonymous.
std::string qualifiedNameOf(CXCursor cursor) {
    std::vector<std::string> parts;
    parts.push_back(toStdString(clang_getCursorSpelling(cursor)));
    for (CXCursor parent = clang_getCursorSemanticParent(cursor);
         !clang_Cursor_isNull(parent) && isScope(clang_getCursorKind(parent));
         parent = clang_getCursorSemanticParent(parent)) {
        const std::string name = toStdString(clang_getCursorSpelling(parent));
        if (!name.empty()) parts.push_back(name);
    }
    std::string qualified;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        if (!qualified.empty()) qualified += "::";
        qualified += *it;
    }
    return qualified;
}

struct Roots {
    std::vector<std::string> keys;   // normalized, case-folded, each ending in '/'
    ProjectIndex::FolderTest excluded;

    bool empty() const { return keys.empty(); }
    bool contains(const std::string& path) const {
        const std::string key = keyOf(ProjectIndex::normalizePath(path));
        for (const std::string& root : keys) {
            if (key.compare(0, root.size(), root) == 0) return !excludedBelow(key, root.size());
        }
        return false;
    }

private:
    // Whether a folder between the root and the file is one the caller left out.
    bool excludedBelow(const std::string& key, std::size_t from) const {
        if (!excluded) {
            return false;
        }
        for (std::size_t slash = key.find('/', from); slash != std::string::npos; slash = key.find('/', from)) {
            if (slash > from && excluded(key.substr(from, slash - from))) {
                return true;
            }
            from = slash + 1;
        }
        return false;
    }
};

struct ExtractContext {
    IndexedFile* file;
    const Roots* roots;
    std::string mainPath;
    CXTranslationUnit unit = nullptr;
    CXFile mainFile = nullptr;
    const char* contents = nullptr;      // the main file's text as parsed
    std::size_t contentsSize = 0;
    // #if ... #endif spans in the main file (byte offsets), the include guard left out.
    std::vector<std::pair<std::size_t, std::size_t>> conditionals;
    // Reference expressions found ahead of their visit (the visit is preorder): the left side of an assignment or an
    // increment, a call's callee, the operand of `&`.
    // By where the expression is (expansion and spelling offsets) and its kind: the cursors one visit gives don't
    // compare equal to another visit's.
    using CursorKey = std::tuple<unsigned, unsigned, int>;
    std::set<CursorKey> writes;
    std::set<CursorKey> calls;
    std::set<CursorKey> addressed;
};

bool referenceIsProject(const ExtractContext& context, CXCursor referenced) {
    CXSourceLocation location = clang_getCursorLocation(referenced);
    if (context.roots->empty()) {
        return clang_Location_isInSystemHeader(location) == 0;
    }
    CXFile file = nullptr;
    clang_getSpellingLocation(location, &file, nullptr, nullptr, nullptr);
    return file != nullptr && context.roots->contains(toStdString(clang_getFileName(file)));
}

// --- members: types, origins, initializers (the class model, docs/class-view-plan.md §2) ---------------------

bool isClassLike(CXCursorKind kind) {
    return kind == CXCursor_ClassDecl || kind == CXCursor_StructDecl || kind == CXCursor_UnionDecl ||
           kind == CXCursor_ClassTemplate || kind == CXCursor_ClassTemplatePartialSpecialization;
}

// A type's qualified name for the rules: like qualifiedNameOf, without inline namespaces (libc++'s std::__1).
std::string typeNameOf(CXCursor cursor) {
    std::vector<std::string> parts;
    parts.push_back(toStdString(clang_getCursorSpelling(cursor)));
    for (CXCursor parent = clang_getCursorSemanticParent(cursor);
         !clang_Cursor_isNull(parent) && (isScope(clang_getCursorKind(parent)) || isClassLike(clang_getCursorKind(parent)));
         parent = clang_getCursorSemanticParent(parent)) {
        if (clang_getCursorKind(parent) == CXCursor_Namespace && clang_Cursor_isInlineNamespace(parent) != 0) {
            continue;
        }
        const std::string name = toStdString(clang_getCursorSpelling(parent));
        if (!name.empty()) {
            parts.push_back(name);
        }
    }
    std::string qualified;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        if (!qualified.empty()) {
            qualified += "::";
        }
        qualified += *it;
    }
    return qualified;
}

// Every base of `cls`, transitively, by qualified name (a template's name for a specialization).
void collectBaseNames(CXCursor cls, std::vector<std::string>& out, int depth) {
    CXCursor definition = clang_getCursorDefinition(cls);
    if (clang_Cursor_isNull(definition) || depth > 16 || out.size() > 64) {
        return;
    }
    struct Visit {
        std::vector<std::string>* out;
        int depth;
    } visit{ &out, depth };
    clang_visitChildren(definition, [](CXCursor child, CXCursor, CXClientData data) {
        auto* v = static_cast<Visit*>(data);
        if (clang_getCursorKind(child) != CXCursor_CXXBaseSpecifier) {
            return CXChildVisit_Continue;
        }
        CXCursor base = clang_getCursorReferenced(child);
        if (clang_Cursor_isNull(base)) {
            return CXChildVisit_Continue;
        }
        CXCursor named = clang_getSpecializedCursorTemplate(base);
        const std::string name = typeNameOf(clang_Cursor_isNull(named) ? base : named);
        if (std::find(v->out->begin(), v->out->end(), name) == v->out->end()) {
            v->out->push_back(name);
            collectBaseNames(base, *v->out, v->depth + 1);
        }
        return CXChildVisit_Continue;
    }, &visit);
}

bool isBuiltin(CXTypeKind kind) {
    return kind >= CXType_FirstBuiltin && kind <= CXType_LastBuiltin;
}

IndexedType typeOf(const ExtractContext& context, CXType type, int depth) {
    IndexedType node;
    node.spelling = toStdString(clang_getTypeSpelling(type));
    node.isConst = clang_isConstQualifiedType(type) != 0;
    if (depth > 12 || type.kind == CXType_Invalid) {
        return node;
    }
    if (type.kind == CXType_Elaborated) {
        IndexedType named = typeOf(context, clang_Type_getNamedType(type), depth + 1);
        named.spelling = node.spelling;
        named.isConst = named.isConst || node.isConst;
        return named;
    }
    switch (type.kind) {
    case CXType_Pointer:
    case CXType_BlockPointer:
        node.kind = IndexedType::Kind::Pointer;
        node.arguments.push_back(typeOf(context, clang_getPointeeType(type), depth + 1));
        return node;
    case CXType_LValueReference:
        node.kind = IndexedType::Kind::LReference;
        node.arguments.push_back(typeOf(context, clang_getPointeeType(type), depth + 1));
        return node;
    case CXType_RValueReference:
        node.kind = IndexedType::Kind::RReference;
        node.arguments.push_back(typeOf(context, clang_getPointeeType(type), depth + 1));
        return node;
    case CXType_ConstantArray:
    case CXType_IncompleteArray:
    case CXType_VariableArray:
    case CXType_DependentSizedArray:
        node.kind = IndexedType::Kind::Array;
        node.arguments.push_back(typeOf(context, clang_getArrayElementType(type), depth + 1));
        return node;
    default:
        break;
    }
    if (isBuiltin(type.kind)) {
        node.kind = IndexedType::Kind::Builtin;
        return node;
    }

    CXCursor declaration = clang_getTypeDeclaration(type);
    const CXCursorKind declarationKind = clang_getCursorKind(declaration);
    if (declarationKind == CXCursor_TemplateTypeParameter) {
        node.kind = IndexedType::Kind::TemplateParameter;
        node.name = toStdString(clang_getCursorSpelling(declaration));
        return node;
    }
    if (declarationKind == CXCursor_TypedefDecl || declarationKind == CXCursor_TypeAliasDecl) {
        // A typedef says nothing the rules read: what it stands for does.
        CXType canonical = clang_getCanonicalType(type);
        if (!clang_equalTypes(canonical, type)) {
            IndexedType underlying = typeOf(context, canonical, depth + 1);
            underlying.spelling = node.spelling;
            return underlying;
        }
        return node;
    }
    const bool named = isClassLike(declarationKind) || declarationKind == CXCursor_EnumDecl ||
                       declarationKind == CXCursor_TypeAliasTemplateDecl;
    if (!named) {
        // Something dependent or unusual: the canonical type may still say what it is.
        CXType canonical = clang_getCanonicalType(type);
        if (toStdString(clang_getTypeSpelling(canonical)).compare(0, 15, "type-parameter-") == 0) {
            node.kind = IndexedType::Kind::TemplateParameter;   // clang's canonical name for a template's T
            node.name = node.spelling;
            return node;
        }
        if (!clang_equalTypes(canonical, type) && canonical.kind != CXType_Invalid) {
            IndexedType underlying = typeOf(context, canonical, depth + 1);
            underlying.spelling = node.spelling;
            return underlying;
        }
        return node;
    }

    // A class, an enum, a specialization of a class template, or an alias template (named for its template).
    CXCursor templ = clang_getSpecializedCursorTemplate(declaration);
    CXCursor nameCursor = clang_Cursor_isNull(templ) ? declaration : templ;
    node.kind = IndexedType::Kind::Named;
    node.name = typeNameOf(nameCursor);
    node.usr = toStdString(clang_getCursorUSR(nameCursor));
    // Judged by the definition when it is visible: a project header may forward-declare a framework class.
    const CXCursor definition = clang_getCursorDefinition(nameCursor);
    node.project = referenceIsProject(context, clang_Cursor_isNull(definition) ? nameCursor : definition);
    if (!node.project && isClassLike(declarationKind) && node.name.compare(0, 5, "std::") != 0) {
        collectBaseNames(declaration, node.bases, 0);   // outside the project: it can't change, record its chain
    }
    const int count = clang_Type_getNumTemplateArguments(type);
    for (int i = 0; i < count; ++i) {
        CXType argument = clang_Type_getTemplateArgumentAsType(type, static_cast<unsigned>(i));
        if (argument.kind == CXType_Invalid) {
            node.arguments.push_back(IndexedType());   // a value, not a type (std::array's N)
        } else {
            node.arguments.push_back(typeOf(context, argument, depth + 1));
        }
    }
    return node;
}

// #if/#ifdef/#ifndef ... #endif spans in the main file, by its tokens (directives and skipped code included). The
// include guard - the file's first directive an #ifndef X, the next #define X, closed by its last directive - is none.
void findConditionals(ExtractContext& context) {
    if (context.mainFile == nullptr || context.contentsSize == 0) {
        return;
    }
    CXSourceLocation begin = clang_getLocationForOffset(context.unit, context.mainFile, 0);
    CXSourceLocation end = clang_getLocationForOffset(context.unit, context.mainFile, static_cast<unsigned>(context.contentsSize));
    CXToken* tokens = nullptr;
    unsigned count = 0;
    clang_tokenize(context.unit, clang_getRange(begin, end), &tokens, &count);

    struct Directive {
        std::string word;
        std::string argument;
        std::size_t start = 0;
        std::size_t finish = 0;   // the end of its line's last token
    };
    std::vector<Directive> directives;
    unsigned previousLine = 0;
    for (unsigned i = 0; i < count; ++i) {
        unsigned line = 0;
        unsigned offset = 0;
        clang_getSpellingLocation(clang_getTokenLocation(context.unit, tokens[i]), nullptr, &line, nullptr, &offset);
        const bool firstOnLine = i == 0 || line != previousLine;
        previousLine = line;
        if (!firstOnLine || toStdString(clang_getTokenSpelling(context.unit, tokens[i])) != "#" || i + 1 >= count) {
            continue;
        }
        Directive d;
        d.word = toStdString(clang_getTokenSpelling(context.unit, tokens[i + 1]));
        d.start = offset;
        unsigned j = i + 2;
        unsigned lastEnd = 0;
        unsigned lastLine = line;
        while (j < count) {
            CXSourceRange extent = clang_getTokenExtent(context.unit, tokens[j]);
            unsigned tokenLine = 0;
            clang_getSpellingLocation(clang_getRangeStart(extent), nullptr, &tokenLine, nullptr, nullptr);
            if (tokenLine != lastLine) {
                break;   // (a continued directive line is rare here; it only shortens the span)
            }
            if (d.argument.empty()) {
                d.argument = toStdString(clang_getTokenSpelling(context.unit, tokens[j]));
            }
            clang_getSpellingLocation(clang_getRangeEnd(extent), nullptr, nullptr, nullptr, &lastEnd);
            ++j;
        }
        d.finish = lastEnd != 0 ? lastEnd : offset + 1;
        directives.push_back(std::move(d));
    }
    clang_disposeTokens(context.unit, tokens, count);

    std::vector<std::size_t> open;   // indexes of the #if directives not closed yet
    std::vector<std::pair<std::size_t, std::size_t>> spans;
    std::vector<std::size_t> spanOpeners;
    for (std::size_t i = 0; i < directives.size(); ++i) {
        const std::string& word = directives[i].word;
        if (word == "if" || word == "ifdef" || word == "ifndef") {
            open.push_back(i);
        } else if (word == "endif" && !open.empty()) {
            spans.emplace_back(directives[open.back()].start, directives[i].finish);
            spanOpeners.push_back(open.back());
            open.pop_back();
        }
    }
    for (std::size_t s = 0; s < spans.size(); ++s) {
        const std::size_t opener = spanOpeners[s];
        const bool guard = opener == 0 && directives[0].word == "ifndef" && directives.size() > 1 &&
                           directives[1].word == "define" && directives[1].argument == directives[0].argument &&
                           spans[s].second == directives.back().finish;
        if (!guard) {
            context.conditionals.push_back(spans[s]);
        }
    }
}

// Where a member's declaration came from: written in a macro's expansion, inside an #if branch, or plainly.
MemberOrigin originOf(const ExtractContext& context, CXCursor cursor) {
    CXSourceLocation location = clang_getCursorLocation(cursor);
    CXFile expansionFile = nullptr;
    unsigned expansionOffset = 0;
    clang_getExpansionLocation(location, &expansionFile, nullptr, nullptr, &expansionOffset);
    CXFile spellingFile = nullptr;
    unsigned spellingOffset = 0;
    clang_getSpellingLocation(location, &spellingFile, nullptr, nullptr, &spellingOffset);
    bool macro = spellingFile != expansionFile || spellingOffset != expansionOffset;
    if (!macro && expansionFile != nullptr) {
        // The token the declaration starts its name at must be its name (or the start of it: "operator", "~").
        CXToken* token = clang_getToken(context.unit, clang_getLocationForOffset(context.unit, expansionFile, expansionOffset));
        if (token != nullptr) {
            const std::string spelled = toStdString(clang_getTokenSpelling(context.unit, *token));
            const std::string name = toStdString(clang_getCursorSpelling(cursor));
            macro = !spelled.empty() && name.compare(0, spelled.size(), spelled) != 0;
            clang_disposeTokens(context.unit, token, 1);
        }
    }
    if (macro) {
        return MemberOrigin::Macro;
    }
    for (const auto& span : context.conditionals) {
        if (expansionOffset >= span.first && expansionOffset < span.second) {
            return MemberOrigin::Conditional;
        }
    }
    return MemberOrigin::Source;
}

// A field's default member initializer as written ("= 0", "{1, 2}"): the text after its name to the declaration's end.
bool initializerOf(const ExtractContext& context, CXCursor cursor, std::string& out) {
    if (context.contents == nullptr) {
        return false;
    }
    CXSourceRange extent = clang_getCursorExtent(cursor);
    CXFile file = nullptr;
    unsigned nameOffset = 0;
    unsigned endOffset = 0;
    clang_getSpellingLocation(clang_getCursorLocation(cursor), &file, nullptr, nullptr, &nameOffset);
    if (file != context.mainFile) {
        return false;
    }
    clang_getSpellingLocation(clang_getRangeEnd(extent), nullptr, nullptr, nullptr, &endOffset);
    if (endOffset > context.contentsSize || endOffset <= nameOffset) {
        return false;
    }
    std::size_t at = nameOffset + toStdString(clang_getCursorSpelling(cursor)).size();
    while (at < endOffset && (context.contents[at] == ' ' || context.contents[at] == '\t')) {
        ++at;
    }
    if (at >= endOffset || (context.contents[at] != '=' && context.contents[at] != '{')) {
        return false;
    }
    out.assign(context.contents + at, endOffset - at);
    return true;
}

void describeMember(const ExtractContext& context, CXCursor cursor, SymbolKind kind, IndexedSymbol& symbol) {
    if (kind == SymbolKind::Field || kind == SymbolKind::Variable) {
        CXType type = clang_getCursorType(cursor);
        symbol.type = typeOf(context, type, 0);
        symbol.typeSpelling = toStdString(clang_getTypeSpelling(type));
        symbol.canonicalType = toStdString(clang_getTypeSpelling(clang_getCanonicalType(type)));
        if (kind == SymbolKind::Variable && symbol.access != Access::None) {
            symbol.flags |= MemberStatic;   // a variable in a class is a static data member
        }
    } else {
        CXType result = clang_getCursorResultType(cursor);
        symbol.type = typeOf(context, result, 0);
        symbol.typeSpelling = toStdString(clang_getTypeSpelling(result));
        symbol.canonicalType = toStdString(clang_getTypeSpelling(clang_getCanonicalType(result)));
        if (clang_CXXMethod_isStatic(cursor) != 0) symbol.flags |= MemberStatic;
        if (clang_CXXMethod_isVirtual(cursor) != 0) symbol.flags |= MemberVirtual;
        if (clang_CXXMethod_isPureVirtual(cursor) != 0) symbol.flags |= MemberPure;
        if (clang_CXXMethod_isConst(cursor) != 0) symbol.flags |= MemberConst;
        CXCursor* overridden = nullptr;
        unsigned overriddenCount = 0;
        clang_getOverriddenCursors(cursor, &overridden, &overriddenCount);
        if (overriddenCount > 0) symbol.flags |= MemberOverride;
        clang_disposeOverriddenCursors(overridden);
    }
    if (symbol.access != Access::None) {
        symbol.origin = originOf(context, cursor);
        if ((kind == SymbolKind::Field || kind == SymbolKind::Variable) && symbol.origin != MemberOrigin::Macro) {
            symbol.hasInitializer = initializerOf(context, cursor, symbol.initializer);
        }
    }
}

// --- what a class's own methods do with its fields ------------------------------------------------------------

struct FactContext {
    std::string classUsr;
    std::vector<MemberFact>* out;
};

std::vector<CXCursor> childrenOf(CXCursor cursor) {
    std::vector<CXCursor> children;
    clang_visitChildren(cursor, [](CXCursor child, CXCursor, CXClientData data) {
        static_cast<std::vector<CXCursor>*>(data)->push_back(child);
        return CXChildVisit_Continue;
    }, &children);
    return children;
}

// `field_` or `this->field_`, not `other->field_`.
bool isOnThis(CXCursor memberRef) {
    for (CXCursor child : childrenOf(memberRef)) {
        const CXCursorKind kind = clang_getCursorKind(child);
        if (clang_isExpression(kind) == 0) {
            continue;   // template arguments and the like
        }
        if (kind == CXCursor_CXXThisExpr) {
            return true;
        }
        if (kind == CXCursor_UnexposedExpr) {
            const std::vector<CXCursor> inner = childrenOf(child);
            return !inner.empty() && clang_getCursorKind(inner.front()) == CXCursor_CXXThisExpr;
        }
        return false;
    }
    return true;   // no object written: the implicit this
}

// The first member expression in `cursor` (depth first), when it names one of the class's own fields on this.
std::string thisFieldIn(const FactContext& facts, CXCursor cursor) {
    struct Search {
        const FactContext* facts;
        std::string found;
        bool stopped = false;
    } search{ &facts };
    auto check = [](CXCursor at, Search& s) {
        if (clang_getCursorKind(at) != CXCursor_MemberRefExpr) {
            return false;
        }
        s.stopped = true;
        CXCursor field = clang_getCursorReferenced(at);
        if (clang_getCursorKind(field) == CXCursor_FieldDecl && isOnThis(at) &&
            toStdString(clang_getCursorUSR(clang_getCursorSemanticParent(field))) == s.facts->classUsr) {
            s.found = toStdString(clang_getCursorUSR(field));
        }
        return true;
    };
    if (check(cursor, search)) {
        return search.found;
    }
    clang_visitChildren(cursor, [](CXCursor child, CXCursor, CXClientData data) {
        auto* s = static_cast<Search*>(data);
        if (s->stopped) {
            return CXChildVisit_Break;
        }
        if (clang_getCursorKind(child) == CXCursor_MemberRefExpr) {
            s->stopped = true;
            CXCursor field = clang_getCursorReferenced(child);
            if (clang_getCursorKind(field) == CXCursor_FieldDecl && isOnThis(child) &&
                toStdString(clang_getCursorUSR(clang_getCursorSemanticParent(field))) == s->facts->classUsr) {
                s->found = toStdString(clang_getCursorUSR(field));
            }
            return CXChildVisit_Break;
        }
        return CXChildVisit_Recurse;
    }, &search);
    return search.found;
}

// A call to the class's own `name(...)` (on this) somewhere in `cursor`; the call itself, or a null cursor.
CXCursor callOnThis(CXCursor cursor, const char* name) {
    struct Search {
        const char* name;
        CXCursor found;
    } search{ name, clang_getNullCursor() };
    auto matches = [](CXCursor at, const char* wanted) {
        if (clang_getCursorKind(at) != CXCursor_CallExpr || toStdString(clang_getCursorSpelling(at)) != wanted) {
            return false;
        }
        for (CXCursor child : childrenOf(at)) {
            CXCursor callee = child;
            while (clang_getCursorKind(callee) == CXCursor_UnexposedExpr) {
                const std::vector<CXCursor> inner = childrenOf(callee);
                if (inner.empty()) {
                    break;
                }
                callee = inner.front();
            }
            if (clang_getCursorKind(callee) == CXCursor_MemberRefExpr) {
                return isOnThis(callee);
            }
            return false;   // a free function, or a call on something else
        }
        return false;
    };
    if (matches(cursor, name)) {
        return cursor;
    }
    clang_visitChildren(cursor, [](CXCursor child, CXCursor, CXClientData data) {
        auto* s = static_cast<Search*>(data);
        if (clang_getCursorKind(child) == CXCursor_CallExpr && toStdString(clang_getCursorSpelling(child)) == s->name) {
            s->found = child;
            return CXChildVisit_Break;
        }
        return CXChildVisit_Recurse;
    }, &search);
    if (!clang_Cursor_isNull(search.found) && matches(search.found, name)) {
        return search.found;
    }
    return clang_getNullCursor();
}

void addFact(FactContext& facts, const std::string& fieldUsr, MemberFactKind kind) {
    if (fieldUsr.empty()) {
        return;
    }
    for (const MemberFact& fact : *facts.out) {
        if (fact.fieldUsr == fieldUsr && fact.kind == kind) {
            return;
        }
    }
    facts.out->push_back({ fieldUsr, kind });
}

CXChildVisitResult collectBodyFacts(CXCursor cursor, CXCursor /*parent*/, CXClientData data) {
    auto* facts = static_cast<FactContext*>(data);
    const CXCursorKind kind = clang_getCursorKind(cursor);
    if (kind == CXCursor_CXXDeleteExpr) {
        const std::vector<CXCursor> operand = childrenOf(cursor);
        if (!operand.empty()) {
            addFact(*facts, thisFieldIn(*facts, operand.front()), FieldDeleted);
        }
    } else if (kind == CXCursor_BinaryOperator && clang_getCursorBinaryOperatorKind(cursor) == CXBinaryOperator_Assign) {
        const std::vector<CXCursor> sides = childrenOf(cursor);
        if (sides.size() == 2 && !clang_Cursor_isNull(callOnThis(sides[1], "createOwned"))) {
            addFact(*facts, thisFieldIn(*facts, sides[0]), FieldCreatedOwned);
        }
    } else if (kind == CXCursor_CallExpr) {
        const std::string name = toStdString(clang_getCursorSpelling(cursor));
        if ((name == "addComponent" || name == "addChild") && !clang_Cursor_isNull(callOnThis(cursor, name.c_str()))) {
            std::vector<CXCursor> parts = childrenOf(cursor);
            for (std::size_t i = 1; i < parts.size(); ++i) {   // [0] is the callee
                addFact(*facts, thisFieldIn(*facts, parts[i]), FieldCreatedOwned);
            }
        }
    }
    return CXChildVisit_Recurse;
}

void collectFunctionFacts(CXCursor function, const std::string& classUsr, std::vector<MemberFact>& out) {
    FactContext facts{ classUsr, &out };
    std::string initializedField;   // a constructor's `field_(...)` initializer: MemberRef, then its expression
    for (CXCursor child : childrenOf(function)) {
        const CXCursorKind kind = clang_getCursorKind(child);
        if (kind == CXCursor_MemberRef) {
            CXCursor field = clang_getCursorReferenced(child);
            initializedField = clang_getCursorKind(field) == CXCursor_FieldDecl ? toStdString(clang_getCursorUSR(field)) : std::string();
            continue;
        }
        if (!initializedField.empty() && clang_isExpression(kind) != 0 && !clang_Cursor_isNull(callOnThis(child, "createOwned"))) {
            addFact(facts, initializedField, FieldCreatedOwned);
        }
        initializedField.clear();
        collectBodyFacts(child, function, &facts);
        clang_visitChildren(child, &collectBodyFacts, &facts);
    }
}

CXChildVisitResult collectFacts(CXCursor cursor, CXCursor /*parent*/, CXClientData data) {
    auto* context = static_cast<ExtractContext*>(data);
    if (clang_Location_isFromMainFile(clang_getCursorLocation(cursor)) == 0) {
        return CXChildVisit_Continue;
    }
    const CXCursorKind kind = clang_getCursorKind(cursor);
    if (kind == CXCursor_Namespace || kind == CXCursor_LinkageSpec || isClassLike(kind)) {
        return CXChildVisit_Recurse;
    }
    const bool function = kind == CXCursor_CXXMethod || kind == CXCursor_Constructor || kind == CXCursor_Destructor ||
                          kind == CXCursor_ConversionFunction || kind == CXCursor_FunctionTemplate;
    if (function && clang_isCursorDefinition(cursor) != 0) {
        CXCursor owner = clang_getCursorSemanticParent(cursor);
        if (isClassLike(clang_getCursorKind(owner))) {
            collectFunctionFacts(cursor, toStdString(clang_getCursorUSR(owner)), context->file->memberFacts);
        }
    }
    return CXChildVisit_Continue;
}

// `template struct demo::Box<long>;`: asks for an instantiation, declares nothing, so it is no symbol of its own.
// (`template <> struct Box<bool> {...}`, an explicit specialization, is written out by hand and is one.) Both
// are specializations of a template; only the tokens after `template` tell them apart.
bool isExplicitInstantiation(CXCursor cursor) {
    if (clang_Cursor_isNull(clang_getSpecializedCursorTemplate(cursor))) {
        return false;
    }
    CXTranslationUnit unit = clang_Cursor_getTranslationUnit(cursor);
    CXToken* tokens = nullptr;
    unsigned count = 0;
    clang_tokenize(unit, clang_getCursorExtent(cursor), &tokens, &count);
    bool instantiation = false;
    if (count >= 2 && toStdString(clang_getTokenSpelling(unit, tokens[0])) == "template") {
        instantiation = toStdString(clang_getTokenSpelling(unit, tokens[1])) != "<";
    }
    clang_disposeTokens(unit, tokens, count);
    return instantiation;
}

CXChildVisitResult collectSymbols(CXCursor cursor, CXCursor /*parent*/, CXClientData data) {
    auto* context = static_cast<ExtractContext*>(data);
    // Where the declaration is expanded, not spelled: a member a macro makes (`name##_`) is spelled in clang's scratch
    // buffer but belongs to the file that uses the macro.
    CXFile expandedIn = nullptr;
    clang_getExpansionLocation(clang_getCursorLocation(cursor), &expandedIn, nullptr, nullptr, nullptr);
    if (expandedIn == nullptr || (context->mainFile != nullptr ? clang_File_isEqual(expandedIn, context->mainFile) == 0
                                                                : clang_Location_isFromMainFile(clang_getCursorLocation(cursor)) == 0)) {
        return CXChildVisit_Continue;
    }
    const CXCursorKind kind = clang_getCursorKind(cursor);
    if (kind == CXCursor_LinkageSpec) {
        return CXChildVisit_Recurse;
    }
    const SymbolKind symbolKind = kindOf(kind);
    if (symbolKind == SymbolKind::Other) {
        return CXChildVisit_Continue;
    }
    if ((symbolKind == SymbolKind::Class || symbolKind == SymbolKind::Struct || symbolKind == SymbolKind::Union) &&
        isExplicitInstantiation(cursor)) {
        return CXChildVisit_Continue;
    }

    const std::string name = toStdString(clang_getCursorSpelling(cursor));
    const std::string usr = toStdString(clang_getCursorUSR(cursor));
    if (!name.empty() && !usr.empty()) {
        IndexedSymbol symbol;
        symbol.usr = usr;
        symbol.name = name;
        symbol.qualifiedName = qualifiedNameOf(cursor);
        symbol.kind = symbolKind;
        symbol.location = detail::toSourceLocation(clang_getCursorLocation(cursor));
        CXFile spelledIn = nullptr;
        clang_getSpellingLocation(clang_getCursorLocation(cursor), &spelledIn, nullptr, nullptr, nullptr);
        if (spelledIn == nullptr || clang_File_isEqual(spelledIn, expandedIn) == 0) {
            unsigned line = 0;
            unsigned column = 0;
            unsigned offset = 0;
            clang_getExpansionLocation(clang_getCursorLocation(cursor), nullptr, &line, &column, &offset);
            symbol.location.line = line;   // made by a macro: where the macro is used
            symbol.location.column = column;
            symbol.location.offset = offset;
        }
        symbol.location.file = context->mainPath;
        // The whole declaration, where it is expanded (a macro's member: the macro's use).
        const CXSourceRange extent = clang_getCursorExtent(cursor);
        const auto inMain = [&](CXSourceLocation at, SourceLocation& out) {
            CXFile file = nullptr;
            unsigned line = 0;
            unsigned column = 0;
            unsigned offset = 0;
            clang_getExpansionLocation(at, &file, &line, &column, &offset);
            if (file == nullptr || clang_File_isEqual(file, expandedIn) == 0) {
                return false;
            }
            out.file = context->mainPath;
            out.line = line;
            out.column = column;
            out.offset = offset;
            return true;
        };
        if (!inMain(clang_getRangeStart(extent), symbol.extentStart) || symbol.extentStart.offset > symbol.location.offset) {
            symbol.extentStart = symbol.location;
        }
        if (!inMain(clang_getRangeEnd(extent), symbol.extentEnd) || symbol.extentEnd.offset < symbol.location.offset) {
            symbol.extentEnd = symbol.location;
        }
        // `= default` and `= delete` define a member too, though libclang doesn't call them definitions.
        symbol.isDefinition = clang_isCursorDefinition(cursor) != 0 || clang_CXXMethod_isDefaulted(cursor) != 0 ||
                              clang_CXXMethod_isDeleted(cursor) != 0;
        CXCursor parent = clang_getCursorSemanticParent(cursor);
        if (!clang_Cursor_isNull(parent) && isScope(clang_getCursorKind(parent))) {
            symbol.parentUsr = toStdString(clang_getCursorUSR(parent));
        }
        // An explicit specialization (explicit instantiations were left out above) is a specialization of a template:
        // its display name is "Box<bool>", the name followed by its arguments.
        const bool aType = symbolKind == SymbolKind::Class || symbolKind == SymbolKind::Struct || symbolKind == SymbolKind::Union;
        if (aType && !clang_Cursor_isNull(clang_getSpecializedCursorTemplate(cursor))) {
            const std::string display = toStdString(clang_getCursorDisplayName(cursor));
            if (display.size() > name.size() && display.compare(0, name.size(), name) == 0 && display[name.size()] == '<') {
                symbol.templateArgs = display.substr(name.size());
            }
        }
        switch (clang_getCXXAccessSpecifier(cursor)) {
        case CX_CXXPublic: symbol.access = Access::Public; break;
        case CX_CXXProtected: symbol.access = Access::Protected; break;
        case CX_CXXPrivate: symbol.access = Access::Private; break;
        default: break;
        }
        if (symbolKind == SymbolKind::Function || symbolKind == SymbolKind::Method || symbolKind == SymbolKind::Constructor ||
            symbolKind == SymbolKind::Destructor) {
            symbol.signature = detail::functionSignature(cursor);
        }
        if (symbolKind == SymbolKind::Field || symbolKind == SymbolKind::Variable || symbolKind == SymbolKind::Method ||
            symbolKind == SymbolKind::Constructor || symbolKind == SymbolKind::Destructor ||
            (symbolKind == SymbolKind::Function && symbol.access != Access::None)) {
            describeMember(*context, cursor, symbolKind, symbol);
        }
        if (symbolKind == SymbolKind::ClassTemplate || clang_getCursorKind(cursor) == CXCursor_FunctionTemplate) {
            clang_visitChildren(cursor, [](CXCursor child, CXCursor, CXClientData params) {
                const CXCursorKind k = clang_getCursorKind(child);
                if (k == CXCursor_TemplateTypeParameter || k == CXCursor_NonTypeTemplateParameter ||
                    k == CXCursor_TemplateTemplateParameter) {
                    static_cast<std::vector<std::string>*>(params)->push_back(toStdString(clang_getCursorSpelling(child)));
                }
                return CXChildVisit_Continue;
            }, &symbol.templateParams);
        }
        if (symbolKind == SymbolKind::Class || symbolKind == SymbolKind::Struct || symbolKind == SymbolKind::ClassTemplate) {
            struct BaseVisit {
                IndexedSymbol* symbol;
                ExtractContext* context;
            } baseVisit{ &symbol, context };
            clang_visitChildren(cursor, [](CXCursor child, CXCursor, CXClientData data) {
                if (clang_getCursorKind(child) == CXCursor_CXXBaseSpecifier) {
                    // The base's own declaration gives its qualified name; a base that is not a plain
                    // class (Base<int>, a dependent type) is kept as written.
                    auto* visit = static_cast<BaseVisit*>(data);
                    IndexedSymbol* s = visit->symbol;
                    // A base outside the project: record it and everything it derives from, now.
                    CXCursor baseClass = clang_getTypeDeclaration(clang_getCanonicalType(clang_getCursorType(child)));
                    if (!clang_Cursor_isNull(baseClass)) {
                        CXCursor templ = clang_getSpecializedCursorTemplate(baseClass);
                        CXCursor named = clang_Cursor_isNull(templ) ? baseClass : templ;
                        if (!referenceIsProject(*visit->context, named)) {
                            const std::string name = typeNameOf(named);
                            if (std::find(s->outsideBases.begin(), s->outsideBases.end(), name) == s->outsideBases.end()) {
                                s->outsideBases.push_back(name);
                            }
                            collectBaseNames(baseClass, s->outsideBases, 0);
                        }
                    }
                    CXCursor declaration = clang_getCursorReferenced(child);
                    const bool plain = !clang_Cursor_isNull(declaration) && isScope(clang_getCursorKind(declaration));
                    s->bases.push_back(plain
                        ? qualifiedNameOf(declaration)
                        : toStdString(clang_getTypeSpelling(clang_getCursorType(child))));
                    s->baseUsrs.push_back(plain ? toStdString(clang_getCursorUSR(declaration)) : std::string());
                }
                return CXChildVisit_Continue;
            }, &baseVisit);
        }
        context->file->symbols.push_back(std::move(symbol));
    }

    // Namespaces and types hold more declarations; nothing else is worth entering (a function's body has
    // no declarations anyone looks up).
    return (isScope(kind) && kind != CXCursor_EnumDecl) || name.empty() ? CXChildVisit_Recurse : CXChildVisit_Continue;
}

// A class named in the main file whose definition is visible and outside the project: its chain, once per file.
void recordOutsideClass(ExtractContext& context, CXCursor referenced) {
    CXCursor definition = clang_getCursorDefinition(referenced);
    if (clang_Cursor_isNull(definition) || !isClassLike(clang_getCursorKind(definition)) ||
        referenceIsProject(context, definition)) {
        return;
    }
    const std::string usr = toStdString(clang_getCursorUSR(definition));
    if (usr.empty() || context.file->outsideClasses.count(usr) != 0) {
        return;
    }
    OutsideClass outside;
    outside.name = typeNameOf(definition);
    if (outside.name.compare(0, 5, "std::") == 0) {
        return;
    }
    collectBaseNames(definition, outside.bases, 0);
    context.file->outsideClasses.emplace(usr, std::move(outside));
}

// The reference expression an expression starts with, through implicit casts and parentheses (`(x_) = 1`: x_); null
// when it starts with something else (`*p = 1`, `a[i] = 1`).
CXCursor headReference(CXCursor expression) {
    for (int depth = 0; depth < 8; ++depth) {
        const CXCursorKind kind = clang_getCursorKind(expression);
        if (kind == CXCursor_DeclRefExpr || kind == CXCursor_MemberRefExpr) {
            return expression;
        }
        if (kind != CXCursor_UnexposedExpr && kind != CXCursor_ParenExpr) {
            break;
        }
        const std::vector<CXCursor> children = childrenOf(expression);
        if (children.empty()) {
            break;
        }
        expression = children.front();
    }
    return clang_getNullCursor();
}

ExtractContext::CursorKey keyOf(CXCursor cursor) {
    unsigned expansion = 0;
    unsigned spelling = 0;
    clang_getExpansionLocation(clang_getCursorLocation(cursor), nullptr, nullptr, nullptr, &expansion);
    clang_getSpellingLocation(clang_getCursorLocation(cursor), nullptr, nullptr, nullptr, &spelling);
    return ExtractContext::CursorKey(expansion, spelling, static_cast<int>(clang_getCursorKind(cursor)));
}

void remember(std::set<ExtractContext::CursorKey>& set, CXCursor expression) {
    const CXCursor head = headReference(expression);
    if (!clang_Cursor_isNull(head)) {
        set.insert(keyOf(head));
    }
}

bool contains(const std::set<ExtractContext::CursorKey>& set, CXCursor cursor) {
    return set.count(keyOf(cursor)) != 0;
}

bool isAssignmentOperatorName(const std::string& name) {
    static const char* const names[] = { "operator=", "operator+=", "operator-=", "operator*=", "operator/=", "operator%=",
                                         "operator&=", "operator|=", "operator^=", "operator<<=", "operator>>=",
                                         "operator++", "operator--" };
    return std::any_of(std::begin(names), std::end(names), [&name](const char* n) { return name == n; });
}

// Notes what the expressions under an operator or a call do, before they are visited.
void noteUses(ExtractContext& context, CXCursor cursor, CXCursorKind kind) {
    if (kind == CXCursor_BinaryOperator || kind == CXCursor_CompoundAssignOperator) {
        const CXBinaryOperatorKind op = clang_getCursorBinaryOperatorKind(cursor);
        if (op >= CXBinaryOperator_Assign && op <= CXBinaryOperator_OrAssign) {
            const std::vector<CXCursor> children = childrenOf(cursor);
            if (!children.empty()) {
                remember(context.writes, children.front());
            }
        }
    } else if (kind == CXCursor_UnaryOperator) {
        const CXUnaryOperatorKind op = clang_getCursorUnaryOperatorKind(cursor);
        const std::vector<CXCursor> children = childrenOf(cursor);
        if (!children.empty() && op >= CXUnaryOperator_PostInc && op <= CXUnaryOperator_PreDec) {
            remember(context.writes, children.front());
        } else if (!children.empty() && op == CXUnaryOperator_AddrOf) {
            remember(context.addressed, children.front());
        }
    } else if (kind == CXCursor_CallExpr) {
        const std::vector<CXCursor> children = childrenOf(cursor);
        if (!children.empty()) {
            remember(context.calls, children.front());
        }
        // `name_ = x` on a class type is a call of its operator=: the object it is called on is written.
        const CXCursor callee = clang_getCursorReferenced(cursor);
        if (!clang_Cursor_isNull(callee) && clang_Cursor_getNumArguments(cursor) > 0 &&
            isAssignmentOperatorName(toStdString(clang_getCursorSpelling(callee)))) {
            remember(context.writes, clang_Cursor_getArgument(cursor, 0));
        }
    }
}

bool isFunctionKind(CXCursorKind kind) {
    return kind == CXCursor_FunctionDecl || kind == CXCursor_CXXMethod || kind == CXCursor_FunctionTemplate ||
           kind == CXCursor_Constructor || kind == CXCursor_Destructor || kind == CXCursor_ConversionFunction;
}

ReferenceKind referenceKindOf(const ExtractContext& context, CXCursor cursor, CXCursorKind kind, CXCursor referenced) {
    if (kind == CXCursor_TypeRef || kind == CXCursor_TemplateRef) {
        return ReferenceKind::Type;
    }
    if (kind == CXCursor_MemberRef) {
        return ReferenceKind::Write;   // `: field_(x)` in a constructor
    }
    if (kind != CXCursor_DeclRefExpr && kind != CXCursor_MemberRefExpr) {
        return ReferenceKind::Other;
    }
    if (contains(context.addressed, cursor)) {
        return ReferenceKind::Other;
    }
    const CXCursorKind target = clang_getCursorKind(referenced);
    if (isFunctionKind(target)) {
        return contains(context.calls, cursor) ? ReferenceKind::Call : ReferenceKind::Other;
    }
    if (contains(context.writes, cursor)) {
        return ReferenceKind::Write;
    }
    if (target == CXCursor_VarDecl || target == CXCursor_FieldDecl || target == CXCursor_ParmDecl ||
        target == CXCursor_EnumConstantDecl || target == CXCursor_NonTypeTemplateParameter) {
        return ReferenceKind::Read;
    }
    return ReferenceKind::Other;
}

// Whether `offset` in text is on a #define line (or a line continuing one).
bool inDefine(const char* text, std::size_t size, std::size_t offset) {
    if (text == nullptr || offset > size) {
        return false;
    }
    std::size_t start = offset;
    for (;;) {
        while (start > 0 && text[start - 1] != '\n') {
            --start;
        }
        // The line before ends in a backslash: this one continues it.
        std::size_t end = start;
        if (end >= 2 && text[end - 1] == '\n' && (text[end - 2] == '\\' || (text[end - 2] == '\r' && end >= 3 && text[end - 3] == '\\'))) {
            start = end - 1;
            continue;
        }
        break;
    }
    std::size_t at = start;
    while (at < size && (text[at] == ' ' || text[at] == '\t')) {
        ++at;
    }
    if (at >= size || text[at] != '#') {
        return false;
    }
    ++at;
    while (at < size && (text[at] == ' ' || text[at] == '\t')) {
        ++at;
    }
    return size - at >= 6 && std::string(text + at, 6) == "define";
}

// Where a reference's name is written, in the main file. False when it can't be placed there.
bool siteOf(const ExtractContext& context, CXCursor cursor, CXCursorKind kind, ReferenceSite& site) {
    const CXSourceRange range = (kind == CXCursor_DeclRefExpr || kind == CXCursor_MemberRefExpr)
                                    ? clang_getCursorReferenceNameRange(cursor, CXNameRange_WantSinglePiece, 0)
                                    : clang_getCursorExtent(cursor);
    const CXSourceLocation start = clang_getRangeStart(range);
    const CXSourceLocation end = clang_getRangeEnd(range);
    CXFile expansionFile = nullptr;
    unsigned line = 0;
    unsigned column = 0;
    unsigned offset = 0;
    clang_getExpansionLocation(start, &expansionFile, &line, &column, &offset);
    CXFile spellingFile = nullptr;
    unsigned spellingLine = 0;
    unsigned spellingColumn = 0;
    unsigned spellingOffset = 0;
    clang_getSpellingLocation(start, &spellingFile, &spellingLine, &spellingColumn, &spellingOffset);
    CXFile spellingEndFile = nullptr;
    unsigned spellingEnd = 0;
    clang_getSpellingLocation(end, &spellingEndFile, nullptr, nullptr, &spellingEnd);
    const bool spelledHere = spellingFile != nullptr && context.mainFile != nullptr && clang_File_isEqual(spellingFile, context.mainFile) != 0;
    const std::size_t length = spellingEndFile != nullptr && spellingFile != nullptr && clang_File_isEqual(spellingEndFile, spellingFile) != 0 &&
                                       spellingEnd >= spellingOffset
                                   ? spellingEnd - spellingOffset
                                   : 0;
    if (spelledHere && (spellingOffset == offset || !inDefine(context.contents, context.contentsSize, spellingOffset))) {
        // Written right here (a macro's argument included).
        site.line = spellingLine;
        site.column = spellingColumn;
        site.offset = spellingOffset;
        site.inMacro = false;
    } else if (spelledHere) {
        // In this file's own #define.
        site.line = spellingLine;
        site.column = spellingColumn;
        site.offset = spellingOffset;
        site.inMacro = true;
    } else if (expansionFile != nullptr && context.mainFile != nullptr && clang_File_isEqual(expansionFile, context.mainFile) != 0) {
        // In a macro defined elsewhere: placed at the macro's use.
        site.line = line;
        site.column = column;
        site.offset = offset;
        site.inMacro = true;
    } else {
        return false;
    }
    site.endOffset = site.offset + length;
    // A range that ends somewhere else (a macro's body: its end maps to the macro's use) is measured as the name.
    const bool odd = length == 0 || length > 256 || site.endOffset > context.contentsSize ||
                     (context.contents != nullptr && std::memchr(context.contents + site.offset, '\n', length) != nullptr);
    if (odd && context.contents != nullptr && site.offset < context.contentsSize) {
        std::size_t end = site.offset;
        while (end < context.contentsSize && (std::isalnum(static_cast<unsigned char>(context.contents[end])) != 0 ||
                                              context.contents[end] == '_' || context.contents[end] == '~')) {
            ++end;
        }
        site.endOffset = end;
    }
    return true;
}

CXChildVisitResult collectReferences(CXCursor cursor, CXCursor /*parent*/, CXClientData data) {
    auto* context = static_cast<ExtractContext*>(data);
    // Where it is expanded: code a macro wrote in this file is this file's (isFromMainFile says no to it).
    CXFile expandedIn = nullptr;
    clang_getExpansionLocation(clang_getCursorLocation(cursor), &expandedIn, nullptr, nullptr, nullptr);
    if (expandedIn == nullptr || (context->mainFile != nullptr ? clang_File_isEqual(expandedIn, context->mainFile) == 0
                                                                : clang_Location_isFromMainFile(clang_getCursorLocation(cursor)) == 0)) {
        return CXChildVisit_Continue;
    }
    const CXCursorKind kind = clang_getCursorKind(cursor);
    noteUses(*context, cursor, kind);
    if (clang_isReference(kind) != 0 || kind == CXCursor_DeclRefExpr || kind == CXCursor_MemberRefExpr) {
        CXCursor referenced = clang_getCursorReferenced(cursor);
        // A call twice(2) refers to the instantiated twice<int>, which has a USR of its own: count the template it
        // came from, the declaration someone can look up.
        const CXCursor templated = clang_getSpecializedCursorTemplate(referenced);
        if (!clang_Cursor_isNull(templated)) referenced = templated;
        if (!clang_Cursor_isNull(referenced) && referenceIsProject(*context, referenced)) {
            const std::string usr = toStdString(clang_getCursorUSR(referenced));
            if (!usr.empty()) {
                ++context->file->references[usr];
                ReferenceSite site;
                if (siteOf(*context, cursor, kind, site)) {
                    site.kind = referenceKindOf(*context, cursor, kind, clang_getCursorReferenced(cursor));
                    context->file->referenceSites[usr].push_back(site);
                }
            }
        }
        if ((kind == CXCursor_TypeRef || kind == CXCursor_TemplateRef) && !clang_Cursor_isNull(referenced)) {
            recordOutsideClass(*context, referenced);
        }
    }
    return CXChildVisit_Recurse;
}

// usesIn(): one symbol's places.
struct UseSearch {
    ExtractContext extract;
    std::string usr;
    std::vector<SymbolUse> found;
};

CXChildVisitResult collectUses(CXCursor cursor, CXCursor /*parent*/, CXClientData data) {
    auto* search = static_cast<UseSearch*>(data);
    CXFile expandedIn = nullptr;
    clang_getExpansionLocation(clang_getCursorLocation(cursor), &expandedIn, nullptr, nullptr, nullptr);
    if (expandedIn == nullptr || clang_File_isEqual(expandedIn, search->extract.mainFile) == 0) {
        return CXChildVisit_Continue;
    }
    const CXCursorKind kind = clang_getCursorKind(cursor);
    noteUses(search->extract, cursor, kind);
    SymbolUse use;
    if (clang_isDeclaration(kind) != 0) {
        if (detail::usrOf(cursor) == search->usr) {
            CXFile file = nullptr;
            unsigned line = 0;
            unsigned column = 0;
            unsigned offset = 0;
            clang_getFileLocation(clang_getCursorLocation(cursor), &file, &line, &column, &offset);
            unsigned spelled = 0;
            clang_getSpellingLocation(clang_getCursorLocation(cursor), nullptr, nullptr, nullptr, &spelled);
            use.site.line = line;
            use.site.column = column;
            use.site.offset = offset;
            use.site.endOffset = offset + toStdString(clang_getCursorSpelling(cursor)).size();
            use.site.inMacro = spelled != offset;
            use.declaration = true;
            use.definition = clang_isCursorDefinition(cursor) != 0;
            search->found.push_back(use);
        }
    } else if (clang_isReference(kind) != 0 || kind == CXCursor_DeclRefExpr || kind == CXCursor_MemberRefExpr) {
        const CXCursor referenced = clang_getCursorReferenced(cursor);
        if (!clang_Cursor_isNull(referenced) && detail::usrOf(referenced) == search->usr &&
            siteOf(search->extract, cursor, kind, use.site)) {
            use.site.kind = referenceKindOf(search->extract, cursor, kind, referenced);
            search->found.push_back(use);
        }
    }
    return CXChildVisit_Recurse;
}

struct InclusionContext {
    ExtractContext* extract;
};

void collectInclusion(CXFile included, CXSourceLocation* stack, unsigned length, CXClientData data) {
    auto* context = static_cast<InclusionContext*>(data);
    if (length != 1 || included == nullptr) {
        return;   // the main file itself, or an include made by an included file
    }
    unsigned line = 0;
    clang_getSpellingLocation(stack[0], nullptr, &line, nullptr, nullptr);
    IncludeEdge edge;
    edge.includer = context->extract->mainPath;
    edge.included = ProjectIndex::normalizePath(toStdString(clang_getFileName(included)));
    edge.line = line;
    edge.external = !context->extract->roots->empty() ? !context->extract->roots->contains(edge.included)
                                                       : false;
    context->extract->file->includes.push_back(std::move(edge));
}

constexpr std::size_t kSampleDiagnostics = 3;   // diagnostics kept per file, as examples

// Indexing is background work: while one of these is alive the calling thread runs below the normal priority, so
// a handful of heavy parses (a file pulling in all of LLVM's headers) cannot take the cores a UI thread needs.
class BelowNormalPriority {
public:
#ifdef _WIN32
    BelowNormalPriority() : thread_(::GetCurrentThread()), previous_(::GetThreadPriority(thread_)) {
        ::SetThreadPriority(thread_, THREAD_PRIORITY_BELOW_NORMAL);
    }
    ~BelowNormalPriority() { ::SetThreadPriority(thread_, previous_); }
    BelowNormalPriority(const BelowNormalPriority&) = delete;
    BelowNormalPriority& operator=(const BelowNormalPriority&) = delete;

private:
    HANDLE thread_;
    int previous_;
#endif
};

// Parses one file and reads everything the index keeps from it.
IndexedFile indexOne(CXIndex index, const std::string& path, const std::vector<std::string>& args,
                     const Roots& roots, const std::string* content) {
    IndexedFile file;
    file.path = path;
    file.flagsHash = hashArgs(args);
    statFile(path, file.modified, file.size);
    if (content == nullptr) file.contentHash = hashFile(path);
    file.textHash = content != nullptr ? hashText(*content) : file.contentHash;

    std::vector<const char*> argv;
    argv.reserve(args.size());
    for (const std::string& arg : args) argv.push_back(arg.c_str());

    CXUnsavedFile unsaved;
    unsaved.Filename = path.c_str();
    if (content != nullptr) {
        unsaved.Contents = content->c_str();
        unsaved.Length = static_cast<unsigned long>(content->size());
    }

    CXTranslationUnit unit = nullptr;
    const CXErrorCode error = clang_parseTranslationUnit2(index, path.c_str(), argv.data(), static_cast<int>(argv.size()),
        content != nullptr ? &unsaved : nullptr, content != nullptr ? 1u : 0u, CXTranslationUnit_KeepGoing, &unit);
    if (error != CXError_Success || unit == nullptr) {
        file.error = "libclang could not parse the file (error " + std::to_string(static_cast<int>(error)) + ")";
        return file;
    }

    ExtractContext context{ &file, &roots, path };
    context.unit = unit;
    context.mainFile = clang_getFile(unit, path.c_str());
    if (context.mainFile != nullptr) {
        std::size_t size = 0;
        context.contents = clang_getFileContents(unit, context.mainFile, &size);
        context.contentsSize = context.contents != nullptr ? size : 0;
    }
    findConditionals(context);
    CXCursor root = clang_getTranslationUnitCursor(unit);
    clang_visitChildren(root, &collectSymbols, &context);
    clang_visitChildren(root, &collectReferences, &context);
    for (auto& entry : file.referenceSites) {
        std::vector<ReferenceSite>& sites = entry.second;
        std::stable_sort(sites.begin(), sites.end(), [](const ReferenceSite& a, const ReferenceSite& b) { return a.offset < b.offset; });
        sites.erase(std::unique(sites.begin(), sites.end(), [](const ReferenceSite& a, const ReferenceSite& b) {
            return a.offset == b.offset && a.endOffset == b.endOffset;
        }), sites.end());
    }
    clang_visitChildren(root, &collectFacts, &context);
    InclusionContext inclusions{ &context };
    clang_getInclusions(unit, &collectInclusion, &inclusions);

    // Errors and warnings are counted for this file when they are located in it (a header's own problems belong to
    // the header's entry). A "file not found" is the exception: it counts for this file wherever in its includes it
    // happened, because it leaves names undeclared in everything that includes the file, so the errors it causes
    // show up here, not at the include.
    const unsigned diagnosticCount = clang_getNumDiagnostics(unit);
    for (unsigned i = 0; i < diagnosticCount; ++i) {
        CXDiagnostic diagnostic = clang_getDiagnostic(unit, i);
        const CXDiagnosticSeverity severity = clang_getDiagnosticSeverity(diagnostic);
        if (severity == CXDiagnostic_Warning || severity == CXDiagnostic_Error || severity == CXDiagnostic_Fatal) {
            const std::string message = toStdString(clang_getDiagnosticSpelling(diagnostic));
            const bool notFound = severity != CXDiagnostic_Warning && message.find("file not found") != std::string::npos;

            CXFile where = nullptr;
            unsigned line = 0;
            clang_getSpellingLocation(clang_getDiagnosticLocation(diagnostic), &where, &line, nullptr, nullptr);
            std::string whereName;
            if (where != nullptr) {
                CXString name = clang_getFileName(where);
                if (const char* text = clang_getCString(name)) whereName = ProjectIndex::normalizePath(text);
                clang_disposeString(name);
            }

            bool counted = false;
            if (notFound) {
                ++file.unresolvedIncludes;   // the include path is missing: the flags' problem, not the code's
                counted = true;
            } else if (!whereName.empty() && keyOf(whereName) == keyOf(path)) {
                if (severity == CXDiagnostic_Warning) ++file.warnings; else ++file.errors;
                counted = true;
            }
            if (counted && file.samples.size() < kSampleDiagnostics) {
                file.samples.push_back({ whereName, line, message });
            }
        }
        clang_disposeDiagnostic(diagnostic);
    }
    clang_disposeTranslationUnit(unit);
    file.parsed = true;
    return file;
}

// --- persistence helpers -------------------------------------------------------------------------

constexpr char kMagic[8] = { 'C', 'P', 'T', 'O', 'O', 'L', 'I', 'X' };
constexpr std::uint32_t kFormatVersion = 16;   // 16: a function template's parameters (member templates); 15: declaration extents, and each reference's place and kind; 14: `= default` / `= delete` members are definitions; 13: folders under a root can be left out of the project (the explorer leaves out 3rdparty/, build output), so what counts as the project changed; 12: bases recorded for classes outside the project (a class's outsideBases, a member type's chain, each file's outsideClasses: the ones its code names), which can't change while the project is edited; 11: a member's type no longer copies its class's bases (they are read from the class at classify time); 10: members for the class model (types as trees, initializers, method flags, origins, base USRs, template parameters, member facts); 9: member access and function signatures; 8: an explicit instantiation is no symbol; 7: a use of a template specialization counts for the template; 6: content hash; 2: per-file error and warning counts; 3: and unresolved includes; 4: those counted through headers; 5: sample diagnostics

void put(std::ostream& out, std::uint64_t value) { out.write(reinterpret_cast<const char*>(&value), sizeof value); }
void put(std::ostream& out, const std::string& text) {
    put(out, static_cast<std::uint64_t>(text.size()));
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

// A place in a file: two numbers (offset; line and column).
void putPlace(std::ostream& out, const SourceLocation& place) {
    put(out, static_cast<std::uint64_t>(place.offset));
    put(out, static_cast<std::uint64_t>(place.line) | (static_cast<std::uint64_t>(place.column) << 32));
}

// A reference site: two numbers (offset, name length, kind, in-macro; line and column). Every site of a project is
// kept, so it is packed.
void putSite(std::ostream& out, const ReferenceSite& site) {
    const std::uint64_t length = site.endOffset > site.offset ? site.endOffset - site.offset : 0;
    put(out, (static_cast<std::uint64_t>(site.offset) & 0xFFFFFFFFull) | ((length < 0xFFFF ? length : 0xFFFF) << 32) |
                 (static_cast<std::uint64_t>(site.kind) << 48) | (static_cast<std::uint64_t>(site.inMacro ? 1 : 0) << 56));
    put(out, static_cast<std::uint64_t>(site.line) | (static_cast<std::uint64_t>(site.column) << 32));
}

void put(std::ostream& out, const IndexedType& type) {
    put(out, static_cast<std::uint64_t>(type.kind));
    put(out, type.spelling);
    put(out, type.name);
    put(out, type.usr);
    put(out, static_cast<std::uint64_t>((type.project ? 1u : 0u) | (type.isConst ? 2u : 0u)));
    put(out, static_cast<std::uint64_t>(type.bases.size()));
    for (const std::string& base : type.bases) put(out, base);
    put(out, static_cast<std::uint64_t>(type.arguments.size()));
    for (const IndexedType& argument : type.arguments) put(out, argument);
}

struct Reader {
    std::istream& in;
    bool good = true;

    IndexedType type(int depth = 0) {
        IndexedType t;
        const std::uint64_t kind = number();
        if (!good || depth > 32 || kind > static_cast<std::uint64_t>(IndexedType::Kind::Other)) {
            good = false;
            return t;
        }
        t.kind = static_cast<IndexedType::Kind>(kind);
        t.spelling = text();
        t.name = text();
        t.usr = text();
        const std::uint64_t bits = number();
        t.project = (bits & 1u) != 0;
        t.isConst = (bits & 2u) != 0;
        const std::uint64_t bases = number();
        for (std::uint64_t i = 0; i < bases && good; ++i) t.bases.push_back(text());
        const std::uint64_t arguments = number();
        for (std::uint64_t i = 0; i < arguments && good; ++i) t.arguments.push_back(type(depth + 1));
        return t;
    }

    std::uint64_t number() {
        std::uint64_t value = 0;
        in.read(reinterpret_cast<char*>(&value), sizeof value);
        if (!in) good = false;
        return value;
    }

    SourceLocation place(const std::string& file) {
        SourceLocation p;
        p.file = file;
        p.offset = static_cast<std::size_t>(number());
        const std::uint64_t lineColumn = number();
        p.line = static_cast<std::size_t>(lineColumn & 0xFFFFFFFFull);
        p.column = static_cast<std::size_t>(lineColumn >> 32);
        return p;
    }

    ReferenceSite site() {
        ReferenceSite s;
        const std::uint64_t packed = number();
        const std::uint64_t lineColumn = number();
        s.offset = static_cast<std::size_t>(packed & 0xFFFFFFFFull);
        s.endOffset = s.offset + static_cast<std::size_t>((packed >> 32) & 0xFFFFull);
        const std::uint64_t kind = (packed >> 48) & 0xFFull;
        s.kind = kind <= static_cast<std::uint64_t>(ReferenceKind::Other) ? static_cast<ReferenceKind>(kind) : ReferenceKind::Other;
        s.inMacro = ((packed >> 56) & 1ull) != 0;
        s.line = static_cast<std::size_t>(lineColumn & 0xFFFFFFFFull);
        s.column = static_cast<std::size_t>(lineColumn >> 32);
        return s;
    }
    std::string text() {
        const std::uint64_t length = number();
        if (!good || length > (1u << 28)) { good = false; return std::string(); }
        std::string value(static_cast<std::size_t>(length), '\0');
        in.read(value.data(), static_cast<std::streamsize>(length));
        if (!in) good = false;
        return value;
    }
};

} // namespace

struct ProjectIndex::Impl {
    mutable std::mutex mutex;
    // keyOf(path) -> file; changed only through put() and drop(). Shared and never changed in place: a snapshot copies
    // the pointers.
    std::map<std::string, std::shared_ptr<const IndexedFile>> files;
    Roots roots;
    FlagsProvider flags = [](const std::string& file) { return compileFlagsFor(file).args; };
    std::uint64_t maxFileSize = 0;   // 0: no limit

    // Which files hold what, so a lookup reads those files and not every one (the class model's updates).
    std::map<std::string, std::set<std::string>> byUsr;         // symbol USR -> file keys
    std::map<std::string, std::set<std::string>> byParent;      // parent USR -> files declaring its members
    std::map<std::string, std::set<std::string>> byFactField;   // field USR -> files with facts about it
    std::map<std::string, std::set<std::string>> byOutside;     // outside class USR -> files that recorded it

    // Under the lock.
    void put(const std::string& key, IndexedFile file) {
        drop(key);
        link(key, file, true);
        files[key] = std::make_shared<const IndexedFile>(std::move(file));
    }
    void drop(const std::string& key) {
        auto it = files.find(key);
        if (it == files.end()) {
            return;
        }
        link(key, *it->second, false);
        files.erase(it);
    }
    void relinkAll() {
        byUsr.clear();
        byParent.clear();
        byFactField.clear();
        byOutside.clear();
        for (const auto& entry : files) {
            link(entry.first, *entry.second, true);
        }
    }

private:
    static void mark(std::map<std::string, std::set<std::string>>& lookup, const std::string& id, const std::string& key,
                     bool add) {
        if (id.empty()) {
            return;
        }
        if (add) {
            lookup[id].insert(key);
            return;
        }
        auto it = lookup.find(id);
        if (it != lookup.end()) {
            it->second.erase(key);
            if (it->second.empty()) {
                lookup.erase(it);
            }
        }
    }
    void link(const std::string& key, const IndexedFile& file, bool add) {
        for (const IndexedSymbol& symbol : file.symbols) {
            mark(byUsr, symbol.usr, key, add);
            mark(byParent, symbol.parentUsr, key, add);
        }
        for (const MemberFact& fact : file.memberFacts) {
            mark(byFactField, fact.fieldUsr, key, add);
        }
        for (const auto& outside : file.outsideClasses) {
            mark(byOutside, outside.first, key, add);
        }
    }
};

std::string detail::usrOf(CXCursor declaration) {
    const CXCursor templated = clang_getSpecializedCursorTemplate(declaration);
    return toStdString(clang_getCursorUSR(clang_Cursor_isNull(templated) ? declaration : templated));
}

std::vector<SymbolUse> detail::usesIn(CXTranslationUnit unit, const std::string& path, const std::string& usr) {
    IndexedFile file;
    const Roots roots;
    UseSearch search{ ExtractContext{ &file, &roots, path }, usr, {} };
    search.extract.unit = unit;
    search.extract.mainFile = clang_getFile(unit, path.c_str());
    if (search.extract.mainFile == nullptr || usr.empty()) {
        return {};
    }
    std::size_t size = 0;
    search.extract.contents = clang_getFileContents(unit, search.extract.mainFile, &size);
    search.extract.contentsSize = search.extract.contents != nullptr ? size : 0;
    clang_visitChildren(clang_getTranslationUnitCursor(unit), &collectUses, &search);
    std::stable_sort(search.found.begin(), search.found.end(), [](const SymbolUse& a, const SymbolUse& b) {
        return a.site.offset != b.site.offset ? a.site.offset < b.site.offset : a.declaration && !b.declaration;
    });
    search.found.erase(std::unique(search.found.begin(), search.found.end(), [](const SymbolUse& a, const SymbolUse& b) {
        return a.site.offset == b.site.offset;
    }), search.found.end());
    return std::move(search.found);
}

ProjectIndex::ProjectIndex() : impl_(std::make_unique<Impl>()) {}
ProjectIndex::~ProjectIndex() = default;

std::string ProjectIndex::normalizePath(const std::string& path) {
    std::error_code ec;
    fs::path absolute = fs::absolute(fs::path(path), ec);
    if (ec) absolute = fs::path(path);
    return absolute.lexically_normal().generic_string();
}

void ProjectIndex::setRoots(std::vector<std::string> roots, FolderTest excluded) {
    Roots built;
    built.excluded = std::move(excluded);
    for (const std::string& root : roots) {
        std::string key = keyOf(normalizePath(root));
        if (!key.empty() && key.back() != '/') key += '/';
        built.keys.push_back(std::move(key));
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->roots = std::move(built);
}

void ProjectIndex::setFlagsProvider(FlagsProvider provider) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->flags = provider ? std::move(provider) : [](const std::string& file) { return compileFlagsFor(file).args; };
}

void ProjectIndex::setMaxFileSize(std::uint64_t bytes) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->maxFileSize = bytes;
}

IndexProgress ProjectIndex::indexFiles(const std::vector<std::string>& requested, const ProgressCallback& progress, unsigned threads) {
    std::vector<std::string> paths;
    {
        std::set<std::string> seen;
        for (const std::string& file : requested) {
            std::string path = normalizePath(file);
            if (seen.insert(keyOf(path)).second) paths.push_back(std::move(path));
        }
    }

    Roots roots;
    FlagsProvider flags;
    std::uint64_t maxSize = 0;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        roots = impl_->roots;
        flags = impl_->flags;
        maxSize = impl_->maxFileSize;
    }

    IndexProgress summary;
    summary.total = paths.size();
    if (threads == 0) {
        const unsigned cores = std::thread::hardware_concurrency();
        threads = cores > 1 ? cores - 1 : 1;
    }
    threads = std::max(1u, std::min<unsigned>(threads, static_cast<unsigned>(std::max<std::size_t>(paths.size(), 1))));

    std::atomic<std::size_t> next{0};
    std::atomic<bool> stop{false};
    std::mutex reportMutex;

    auto worker = [&]() {
        BelowNormalPriority yieldToTheUi;
        ClangIndex index;
        for (;;) {
            const std::size_t at = next.fetch_add(1);
            if (at >= paths.size() || stop.load()) return;
            const std::string& path = paths[at];

            enum class Outcome { Parsed, Skipped, Failed } outcome = Outcome::Skipped;
            bool dropped = false;
            std::int64_t modified = 0;
            std::uint64_t size = 0;
            const bool exists = statFile(path, modified, size);
            std::vector<std::string> args;
            if (exists) {
                try { args = flags(path); } catch (...) { args = defaultCompileArgs(); }
                const std::uint64_t flagsHash = hashArgs(args);
                bool fresh = false;
                {
                    std::lock_guard<std::mutex> lock(impl_->mutex);
                    auto it = impl_->files.find(keyOf(path));
                    fresh = it != impl_->files.end() && it->second->parsed && it->second->modified == modified
                            && it->second->size == size && it->second->flagsHash == flagsHash;
                }
                if (!fresh) {
                    // Touched but not changed (a checkout, a formatter that wrote the same text): the bytes say so.
                    std::uint64_t known = 0;
                    {
                        std::lock_guard<std::mutex> lock(impl_->mutex);
                        auto it = impl_->files.find(keyOf(path));
                        if (it != impl_->files.end() && it->second->parsed && it->second->flagsHash == flagsHash) known = it->second->contentHash;
                    }
                    if (known != 0 && hashFile(path) == known) {
                        std::lock_guard<std::mutex> lock(impl_->mutex);
                        auto it = impl_->files.find(keyOf(path));
                        if (it != impl_->files.end()) {
                            auto copy = std::make_shared<IndexedFile>(*it->second);   // never changed in place
                            copy->modified = modified;
                            copy->size = size;
                            it->second = std::move(copy);
                            fresh = true;
                        }
                    }
                }
                if (!fresh && maxSize != 0 && size > maxSize) {
                    std::lock_guard<std::mutex> lock(impl_->mutex);
                    dropped = impl_->files.count(keyOf(path)) != 0;
                    impl_->drop(keyOf(path));
                } else if (!fresh) {
                    IndexedFile result = indexOne(index.get(), path, args, roots, nullptr);
                    outcome = result.parsed ? Outcome::Parsed : Outcome::Failed;
                    std::lock_guard<std::mutex> lock(impl_->mutex);
                    impl_->put(keyOf(path), std::move(result));
                }
            } else {
                outcome = Outcome::Failed;
                std::lock_guard<std::mutex> lock(impl_->mutex);
                impl_->drop(keyOf(path));   // gone from disk
            }

            std::lock_guard<std::mutex> report(reportMutex);
            ++summary.done;
            summary.current = path;
            if (outcome == Outcome::Parsed) ++summary.parsed;
            else if (outcome == Outcome::Skipped) ++summary.skipped;
            else ++summary.failed;
            if (outcome != Outcome::Skipped || dropped) summary.reread.push_back(path);
            if (progress && !progress(summary)) stop.store(true);
        }
    };

    std::vector<std::thread> pool;
    for (unsigned i = 1; i < threads; ++i) pool.emplace_back(worker);
    worker();
    for (std::thread& t : pool) t.join();
    return summary;
}

bool ProjectIndex::updateFile(const std::string& rawPath, const std::string* content) {
    const std::string path = normalizePath(rawPath);
    Roots roots;
    FlagsProvider flags;
    std::int64_t modified = 0;
    std::uint64_t size = 0;
    const bool exists = statFile(path, modified, size);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->maxFileSize != 0 && (content != nullptr ? content->size() : size) > impl_->maxFileSize) {
            const auto known = impl_->files.find(keyOf(path));
            if (content == nullptr && exists && known != impl_->files.end() && known->second->parsed && known->second->modified == modified &&
                known->second->size == size) {
                return true;
            }
            impl_->drop(keyOf(path));
            return false;
        }
        roots = impl_->roots;
        flags = impl_->flags;
    }
    std::vector<std::string> args;
    try { args = flags(path); } catch (...) { args = defaultCompileArgs(); }

    ClangIndex index;
    IndexedFile result = indexOne(index.get(), path, args, roots, content);
    if (content != nullptr) {
        result.modified = 0;   // not what is on disk: the next indexFiles() parses it again
        result.size = 0;
    }
    const bool parsed = result.parsed;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->put(keyOf(path), std::move(result));
    return parsed;
}

void ProjectIndex::removeFile(const std::string& path) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->drop(keyOf(normalizePath(path)));
}

std::size_t ProjectIndex::fileCount() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->files.size();
}

std::vector<std::string> ProjectIndex::files() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    std::vector<std::string> paths;
    for (const auto& entry : impl_->files) paths.push_back(entry.second->path);
    return paths;
}

bool ProjectIndex::hasFile(const std::string& path) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->files.count(keyOf(normalizePath(path))) != 0;
}

std::vector<IndexedSymbol> ProjectIndex::symbolsIn(const std::string& path) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto it = impl_->files.find(keyOf(normalizePath(path)));
    return it == impl_->files.end() ? std::vector<IndexedSymbol>() : it->second->symbols;
}

ProjectIndex::Problems ProjectIndex::problemsIn(const std::string& path) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto it = impl_->files.find(keyOf(normalizePath(path)));
    Problems problems;
    if (it != impl_->files.end()) {
        problems.errors = it->second->errors;
        problems.warnings = it->second->warnings;
        problems.unresolvedIncludes = it->second->unresolvedIncludes;
        problems.samples = it->second->samples;
    }
    return problems;
}

std::vector<IncludeEdge> ProjectIndex::includesOf(const std::string& path) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto it = impl_->files.find(keyOf(normalizePath(path)));
    return it == impl_->files.end() ? std::vector<IncludeEdge>() : it->second->includes;
}

std::map<std::string, std::uint32_t> ProjectIndex::referencesOf(const std::string& path) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto it = impl_->files.find(keyOf(normalizePath(path)));
    return it == impl_->files.end() ? std::map<std::string, std::uint32_t>() : it->second->references;
}

std::map<std::string, std::vector<std::string>> ProjectIndex::declaringFiles() const {
    std::map<std::string, std::vector<std::string>> found;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (const auto& entry : impl_->files) {
        for (const IndexedSymbol& symbol : entry.second->symbols) {
            // Every header that opens a namespace declares it, so naming one says nothing about which header is used.
            if (symbol.kind == SymbolKind::Namespace) continue;
            std::vector<std::string>& files = found[symbol.usr];
            if (std::find(files.begin(), files.end(), entry.second->path) == files.end()) files.push_back(entry.second->path);
        }
    }
    return found;
}

std::vector<IndexedSymbol> ProjectIndex::findClasses(const std::string& filter) const {
    const std::string needle = lowered(filter);
    std::map<std::string, IndexedSymbol> byUsr;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        for (const auto& entry : impl_->files) {
            for (const IndexedSymbol& symbol : entry.second->symbols) {
                if (!symbol.isDefinition) continue;
                if (symbol.kind != SymbolKind::Class && symbol.kind != SymbolKind::Struct && symbol.kind != SymbolKind::ClassTemplate) continue;
                if (!needle.empty() && lowered(symbol.qualifiedName).find(needle) == std::string::npos) continue;
                byUsr.emplace(symbol.usr, symbol);
            }
        }
    }
    std::vector<IndexedSymbol> found;
    for (auto& entry : byUsr) found.push_back(std::move(entry.second));
    std::sort(found.begin(), found.end(), [&needle](const IndexedSymbol& a, const IndexedSymbol& b) {
        const bool aPrefix = !needle.empty() && lowered(a.name).compare(0, needle.size(), needle) == 0;
        const bool bPrefix = !needle.empty() && lowered(b.name).compare(0, needle.size(), needle) == 0;
        if (aPrefix != bPrefix) return aPrefix;
        return a.qualifiedName < b.qualifiedName;
    });
    return found;
}

std::vector<IndexedSymbol> ProjectIndex::findSymbols(const std::string& filter, std::size_t limit) const {
    const std::string needle = lowered(filter);
    std::vector<IndexedSymbol> found;
    if (needle.empty() || limit == 0) return found;
    std::map<std::string, IndexedSymbol> byUsr;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        for (const auto& entry : impl_->files) {
            for (const IndexedSymbol& symbol : entry.second->symbols) {
                if (symbol.kind == SymbolKind::Namespace || symbol.usr.empty()) continue;
                if (lowered(symbol.name).find(needle) == std::string::npos) continue;
                auto it = byUsr.find(symbol.usr);
                if (it == byUsr.end()) {
                    byUsr.emplace(symbol.usr, symbol);
                } else if (symbol.isDefinition && !it->second.isDefinition) {
                    it->second = symbol;
                }
            }
        }
    }
    for (auto& entry : byUsr) found.push_back(std::move(entry.second));
    std::sort(found.begin(), found.end(), [&needle](const IndexedSymbol& a, const IndexedSymbol& b) {
        const bool aPrefix = lowered(a.name).compare(0, needle.size(), needle) == 0;
        const bool bPrefix = lowered(b.name).compare(0, needle.size(), needle) == 0;
        if (aPrefix != bPrefix) return aPrefix;
        if (a.qualifiedName.size() != b.qualifiedName.size()) return a.qualifiedName.size() < b.qualifiedName.size();
        return a.qualifiedName < b.qualifiedName;
    });
    if (found.size() > limit) found.resize(limit);
    return found;
}

std::vector<IndexedSymbol> ProjectIndex::declarationsOf(const std::string& usr) const {
    std::vector<IndexedSymbol> found;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto keys = impl_->byUsr.find(usr);
    if (keys == impl_->byUsr.end()) return found;
    for (const std::string& key : keys->second) {
        auto file = impl_->files.find(key);
        if (file == impl_->files.end()) continue;
        for (const IndexedSymbol& symbol : file->second->symbols) {
            if (symbol.usr == usr) found.push_back(symbol);
        }
    }
    return found;
}

std::vector<IndexedSymbol> ProjectIndex::membersOf(const std::string& parentUsr) const {
    std::vector<IndexedSymbol> found;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto keys = impl_->byParent.find(parentUsr);
    if (keys == impl_->byParent.end()) return found;
    for (const std::string& key : keys->second) {   // file keys in order: a stable order for the same index
        auto file = impl_->files.find(key);
        if (file == impl_->files.end()) continue;
        for (const IndexedSymbol& symbol : file->second->symbols) {
            if (symbol.parentUsr == parentUsr) found.push_back(symbol);
        }
    }
    return found;
}

std::uint32_t ProjectIndex::memberFactsFor(const std::string& fieldUsr) const {
    std::uint32_t kinds = 0;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto keys = impl_->byFactField.find(fieldUsr);
    if (keys == impl_->byFactField.end()) return kinds;
    for (const std::string& key : keys->second) {
        auto file = impl_->files.find(key);
        if (file == impl_->files.end()) continue;
        for (const MemberFact& fact : file->second->memberFacts) {
            if (fact.fieldUsr == fieldUsr) kinds |= fact.kind;
        }
    }
    return kinds;
}

bool ProjectIndex::outsideClass(const std::string& usr, OutsideClass& out) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto keys = impl_->byOutside.find(usr);
    if (keys == impl_->byOutside.end()) return false;
    for (const std::string& key : keys->second) {
        auto file = impl_->files.find(key);
        if (file == impl_->files.end()) continue;
        auto found = file->second->outsideClasses.find(usr);
        if (found != file->second->outsideClasses.end()) {
            out = found->second;
            return true;
        }
    }
    return false;
}

std::map<std::string, std::uint32_t> ProjectIndex::memberFacts() const {
    std::map<std::string, std::uint32_t> facts;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (const auto& entry : impl_->files) {
        for (const MemberFact& fact : entry.second->memberFacts) {
            facts[fact.fieldUsr] |= fact.kind;
        }
    }
    return facts;
}

std::map<std::string, OutsideClass> ProjectIndex::outsideClasses() const {
    std::map<std::string, OutsideClass> all;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (const auto& entry : impl_->files) {
        for (const auto& cls : entry.second->outsideClasses) {
            all.emplace(cls.first, cls.second);
        }
    }
    return all;
}

std::vector<MemberFact> ProjectIndex::memberFactsIn(const std::string& path) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto it = impl_->files.find(keyOf(normalizePath(path)));
    return it == impl_->files.end() ? std::vector<MemberFact>() : it->second->memberFacts;
}

std::vector<std::string> ProjectIndex::includers(const std::string& path, bool transitive) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    // included file -> the files that include it directly
    std::map<std::string, std::vector<std::string>> directly;
    for (const auto& entry : impl_->files) {
        for (const IncludeEdge& edge : entry.second->includes) {
            directly[keyOf(edge.included)].push_back(entry.second->path);
        }
    }
    std::vector<std::string> found;
    std::set<std::string> seen;
    std::vector<std::string> pending{ keyOf(normalizePath(path)) };
    while (!pending.empty()) {
        const std::string current = pending.back();
        pending.pop_back();
        auto it = directly.find(current);
        if (it == directly.end()) continue;
        for (const std::string& includer : it->second) {
            if (!seen.insert(keyOf(includer)).second) continue;
            found.push_back(includer);
            if (transitive) pending.push_back(keyOf(includer));
        }
    }
    std::sort(found.begin(), found.end());
    return found;
}

std::size_t ProjectIndex::referenceCount(const std::string& usr) const {
    std::size_t total = 0;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (const auto& entry : impl_->files) {
        auto it = entry.second->references.find(usr);
        if (it != entry.second->references.end()) total += it->second;
    }
    return total;
}

const char* referenceKindName(ReferenceKind kind) {
    switch (kind) {
    case ReferenceKind::Read: return "read";
    case ReferenceKind::Write: return "write";
    case ReferenceKind::Call: return "call";
    case ReferenceKind::Type: return "type";
    default: return "other";
    }
}

std::vector<Reference> ProjectIndex::referencesTo(const std::string& usr) const {
    std::vector<Reference> found;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (const auto& entry : impl_->files) {   // by key: sorted by path
        auto it = entry.second->referenceSites.find(usr);
        if (it == entry.second->referenceSites.end()) {
            continue;
        }
        for (const ReferenceSite& site : it->second) {
            found.push_back(Reference{ entry.second->path, site });
        }
    }
    return found;
}

std::shared_ptr<const IndexSnapshot> ProjectIndex::snapshot() const {
    auto view = std::make_shared<IndexSnapshot>();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    view->files_ = impl_->files;
    return view;
}

std::vector<std::string> IndexSnapshot::files() const {
    std::vector<std::string> paths;
    for (const auto& entry : files_) {
        paths.push_back(entry.second->path);
    }
    return paths;
}

const IndexedFile* IndexSnapshot::file(const std::string& path) const {
    auto it = files_.find(keyOf(ProjectIndex::normalizePath(path)));
    return it == files_.end() ? nullptr : it->second.get();
}

std::vector<IndexedSymbol> IndexSnapshot::symbolsIn(const std::string& path) const {
    const IndexedFile* found = file(path);
    return found != nullptr ? found->symbols : std::vector<IndexedSymbol>();
}

std::vector<IndexedSymbol> IndexSnapshot::symbolsOf(const std::string& usr) const {
    std::vector<IndexedSymbol> found;
    for (const auto& entry : files_) {   // every file: a snapshot keeps no lookups
        for (const IndexedSymbol& symbol : entry.second->symbols) {
            if (symbol.usr == usr) {
                found.push_back(symbol);
            }
        }
    }
    return found;
}

std::vector<IndexedSymbol> IndexSnapshot::memberSymbolsOf(const std::string& parentUsr) const {
    std::vector<IndexedSymbol> found;
    for (const auto& entry : files_) {
        for (const IndexedSymbol& symbol : entry.second->symbols) {
            if (symbol.parentUsr == parentUsr) {
                found.push_back(symbol);
            }
        }
    }
    return found;
}

std::vector<Reference> IndexSnapshot::referenceSitesTo(const std::string& usr) const {
    std::vector<Reference> found;
    for (const auto& entry : files_) {
        auto it = entry.second->referenceSites.find(usr);
        if (it == entry.second->referenceSites.end()) {
            continue;
        }
        for (const ReferenceSite& site : it->second) {
            found.push_back(Reference{ entry.second->path, site });
        }
    }
    return found;
}

classmodel::CodeDeclaration IndexSnapshot::declarationOf(const IndexedSymbol& symbol) {
    classmodel::CodeDeclaration d;
    d.id = symbol.usr;
    d.name = symbol.name;
    d.qualifiedName = symbol.qualifiedName;
    switch (symbol.kind) {
    case SymbolKind::Class:
    case SymbolKind::Struct:
    case SymbolKind::Union:
    case SymbolKind::Enum:
    case SymbolKind::ClassTemplate:
        d.kind = classmodel::DeclarationKind::Type;
        break;
    case SymbolKind::Method:
    case SymbolKind::Constructor:
    case SymbolKind::Destructor:
        d.kind = classmodel::DeclarationKind::Method;
        break;
    case SymbolKind::Function:
        d.kind = classmodel::DeclarationKind::Function;
        break;
    case SymbolKind::Field:
        d.kind = classmodel::DeclarationKind::Field;
        break;
    case SymbolKind::Variable:
        d.kind = classmodel::DeclarationKind::Variable;
        break;
    case SymbolKind::Namespace:
        d.kind = classmodel::DeclarationKind::Namespace;
        break;
    default:
        d.kind = classmodel::DeclarationKind::Other;
        break;
    }
    d.parentId = symbol.parentUsr;
    d.file = symbol.location.file;
    d.line = symbol.location.line;
    d.column = symbol.location.column;
    d.startLine = symbol.extentStart.line;
    d.startOffset = symbol.extentStart.offset;
    d.endLine = symbol.extentEnd.line;
    d.endOffset = symbol.extentEnd.offset;
    d.isDefinition = symbol.isDefinition;
    return d;
}

std::vector<classmodel::CodeReference> IndexSnapshot::referencesTo(const std::string& id) const {
    std::vector<classmodel::CodeReference> out;
    for (const Reference& r : referenceSitesTo(id)) {
        classmodel::CodeReference c;
        c.file = r.file;
        c.line = r.site.line;
        c.column = r.site.column;
        c.offset = r.site.offset;
        c.endOffset = r.site.endOffset;
        switch (r.site.kind) {
        case ReferenceKind::Read: c.use = classmodel::ReferenceUse::Read; break;
        case ReferenceKind::Write: c.use = classmodel::ReferenceUse::Write; break;
        case ReferenceKind::Call: c.use = classmodel::ReferenceUse::Call; break;
        case ReferenceKind::Type: c.use = classmodel::ReferenceUse::Type; break;
        default: c.use = classmodel::ReferenceUse::Other; break;
        }
        c.inMacro = r.site.inMacro;
        out.push_back(std::move(c));
    }
    return out;
}

std::vector<classmodel::CodeDeclaration> IndexSnapshot::declarationsOf(const std::string& id) const {
    std::vector<classmodel::CodeDeclaration> out;
    for (const IndexedSymbol& s : symbolsOf(id)) {
        out.push_back(declarationOf(s));
    }
    return out;
}

std::vector<classmodel::CodeDeclaration> IndexSnapshot::membersOf(const std::string& classId) const {
    std::vector<classmodel::CodeDeclaration> out;
    for (const IndexedSymbol& s : memberSymbolsOf(classId)) {
        out.push_back(declarationOf(s));
    }
    return out;
}

std::vector<classmodel::CodeDeclaration> IndexSnapshot::declarationsIn(const std::string& file) const {
    std::vector<classmodel::CodeDeclaration> out;
    for (const IndexedSymbol& s : symbolsIn(file)) {
        out.push_back(declarationOf(s));
    }
    return out;
}

bool IndexSnapshot::reaches(const std::string& path, const std::string& header) const {
    const std::string target = keyOf(ProjectIndex::normalizePath(header));
    std::vector<std::string> pending{ keyOf(ProjectIndex::normalizePath(path)) };
    std::set<std::string> seen;
    for (std::size_t i = 0; i < pending.size(); ++i) {
        if (!seen.insert(pending[i]).second) continue;
        auto it = files_.find(pending[i]);
        if (it == files_.end()) continue;
        for (const IncludeEdge& edge : it->second->includes) {
            const std::string included = keyOf(edge.included);
            if (included == target) return true;
            pending.push_back(included);
        }
    }
    return false;
}

bool IndexSnapshot::readText(const std::string& path, const std::string& text) const {
    const IndexedFile* found = file(path);
    if (found == nullptr) return false;
    const std::uint64_t read = found->textHash != 0 ? found->textHash : found->contentHash;
    return read != 0 && read == hashText(text);
}

bool IndexSnapshot::sameAs(const classmodel::CodeIndex& other) const {
    const IndexSnapshot* cpp = dynamic_cast<const IndexSnapshot*>(&other);
    return cpp != nullptr && sameAs(*cpp);
}

std::size_t ProjectIndex::referencingFileCount(const std::string& usr) const {
    std::size_t files = 0;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (const auto& entry : impl_->files) {
        files += entry.second->references.count(usr);
    }
    return files;
}

bool ProjectIndex::save(const std::string& cachePath) const {
    // Written beside the cache and moved over it, so a save cut short never leaves half a file in the way.
    const std::string partial = cachePath + ".tmp";
    if (!write(partial)) {
        std::error_code ec;
        fs::remove(partial, ec);
        return false;
    }
    std::error_code ec;
    fs::rename(partial, cachePath, ec);   // replaces an existing file on Windows and POSIX alike
    if (ec) fs::remove(partial, ec);
    return !ec;
}

bool ProjectIndex::write(const std::string& cachePath) const {
    std::ofstream out(cachePath, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(kMagic, sizeof kMagic);
    put(out, kFormatVersion);
    std::lock_guard<std::mutex> lock(impl_->mutex);
    put(out, static_cast<std::uint64_t>(impl_->files.size()));
    for (const auto& entry : impl_->files) {
        const IndexedFile& file = *entry.second;
        put(out, file.path);
        put(out, static_cast<std::uint64_t>(file.modified));
        put(out, file.size);
        put(out, file.flagsHash);
        put(out, file.contentHash);
        put(out, static_cast<std::uint64_t>(file.parsed ? 1 : 0));
        put(out, file.error);
        put(out, static_cast<std::uint64_t>(file.errors));
        put(out, static_cast<std::uint64_t>(file.warnings));
        put(out, static_cast<std::uint64_t>(file.unresolvedIncludes));
        put(out, static_cast<std::uint64_t>(file.samples.size()));
        for (const IndexedDiagnostic& sample : file.samples) {
            put(out, sample.file);
            put(out, static_cast<std::uint64_t>(sample.line));
            put(out, sample.message);
        }
        put(out, static_cast<std::uint64_t>(file.symbols.size()));
        for (const IndexedSymbol& s : file.symbols) {
            put(out, s.usr);
            put(out, s.name);
            put(out, s.qualifiedName);
            put(out, static_cast<std::uint64_t>(s.kind));
            put(out, s.location.file);
            put(out, static_cast<std::uint64_t>(s.location.line));
            put(out, static_cast<std::uint64_t>(s.location.column));
            put(out, static_cast<std::uint64_t>(s.location.offset));
            putPlace(out, s.extentStart);
            putPlace(out, s.extentEnd);
            put(out, static_cast<std::uint64_t>(s.isDefinition ? 1 : 0));
            put(out, s.parentUsr);
            put(out, s.templateArgs);
            put(out, static_cast<std::uint64_t>(s.bases.size()));
            for (const std::string& base : s.bases) put(out, base);
            put(out, static_cast<std::uint64_t>(s.access));
            put(out, s.signature);
            put(out, static_cast<std::uint64_t>(s.baseUsrs.size()));
            for (const std::string& base : s.baseUsrs) put(out, base);
            put(out, static_cast<std::uint64_t>(s.templateParams.size()));
            for (const std::string& param : s.templateParams) put(out, param);
            put(out, static_cast<std::uint64_t>(s.outsideBases.size()));
            for (const std::string& base : s.outsideBases) put(out, base);
            put(out, s.type);
            put(out, s.typeSpelling);
            put(out, s.canonicalType);
            put(out, static_cast<std::uint64_t>(s.hasInitializer ? 1 : 0));
            put(out, s.initializer);
            put(out, static_cast<std::uint64_t>(s.flags));
            put(out, static_cast<std::uint64_t>(s.origin));
        }
        put(out, static_cast<std::uint64_t>(file.includes.size()));
        for (const IncludeEdge& e : file.includes) {
            put(out, e.includer);
            put(out, e.included);
            put(out, static_cast<std::uint64_t>(e.line));
            put(out, static_cast<std::uint64_t>(e.external ? 1 : 0));
        }
        put(out, static_cast<std::uint64_t>(file.references.size()));
        for (const auto& ref : file.references) {
            put(out, ref.first);
            put(out, static_cast<std::uint64_t>(ref.second));
        }
        put(out, static_cast<std::uint64_t>(file.referenceSites.size()));
        for (const auto& ref : file.referenceSites) {
            put(out, ref.first);
            put(out, static_cast<std::uint64_t>(ref.second.size()));
            for (const ReferenceSite& site : ref.second) {
                putSite(out, site);
            }
        }
        put(out, static_cast<std::uint64_t>(file.memberFacts.size()));
        for (const MemberFact& fact : file.memberFacts) {
            put(out, fact.fieldUsr);
            put(out, static_cast<std::uint64_t>(fact.kind));
        }
        put(out, static_cast<std::uint64_t>(file.outsideClasses.size()));
        for (const auto& entry : file.outsideClasses) {
            put(out, entry.first);
            put(out, entry.second.name);
            put(out, static_cast<std::uint64_t>(entry.second.bases.size()));
            for (const std::string& base : entry.second.bases) put(out, base);
        }
    }
    return static_cast<bool>(out);
}

bool ProjectIndex::load(const std::string& cachePath) {
    std::ifstream in(cachePath, std::ios::binary);
    if (!in) return false;
    char magic[sizeof kMagic] = {};
    in.read(magic, sizeof magic);
    if (!in || !std::equal(std::begin(magic), std::end(magic), std::begin(kMagic))) return false;
    Reader reader{ in };
    if (reader.number() != kFormatVersion) return false;

    std::map<std::string, std::shared_ptr<const IndexedFile>> loaded;
    const std::uint64_t fileCount = reader.number();
    for (std::uint64_t f = 0; f < fileCount && reader.good; ++f) {
        IndexedFile file;
        file.path = reader.text();
        file.modified = static_cast<std::int64_t>(reader.number());
        file.size = reader.number();
        file.flagsHash = reader.number();
        file.contentHash = reader.number();
        file.parsed = reader.number() != 0;
        file.error = reader.text();
        file.errors = static_cast<std::uint32_t>(reader.number());
        file.warnings = static_cast<std::uint32_t>(reader.number());
        file.unresolvedIncludes = static_cast<std::uint32_t>(reader.number());
        const std::uint64_t samples = reader.number();
        for (std::uint64_t i = 0; i < samples && reader.good; ++i) {
            IndexedDiagnostic sample;
            sample.file = reader.text();
            sample.line = static_cast<std::uint32_t>(reader.number());
            sample.message = reader.text();
            file.samples.push_back(std::move(sample));
        }
        const std::uint64_t symbols = reader.number();
        for (std::uint64_t i = 0; i < symbols && reader.good; ++i) {
            IndexedSymbol s;
            s.usr = reader.text();
            s.name = reader.text();
            s.qualifiedName = reader.text();
            s.kind = static_cast<SymbolKind>(reader.number());
            s.location.file = reader.text();
            s.location.line = static_cast<std::size_t>(reader.number());
            s.location.column = static_cast<std::size_t>(reader.number());
            s.location.offset = static_cast<std::size_t>(reader.number());
            s.extentStart = reader.place(s.location.file);
            s.extentEnd = reader.place(s.location.file);
            s.isDefinition = reader.number() != 0;
            s.parentUsr = reader.text();
            s.templateArgs = reader.text();
            const std::uint64_t bases = reader.number();
            for (std::uint64_t b = 0; b < bases && reader.good; ++b) s.bases.push_back(reader.text());
            const std::uint64_t access = reader.number();
            s.access = access <= static_cast<std::uint64_t>(Access::Private) ? static_cast<Access>(access) : Access::None;
            s.signature = reader.text();
            const std::uint64_t baseUsrs = reader.number();
            for (std::uint64_t b = 0; b < baseUsrs && reader.good; ++b) s.baseUsrs.push_back(reader.text());
            const std::uint64_t params = reader.number();
            for (std::uint64_t p = 0; p < params && reader.good; ++p) s.templateParams.push_back(reader.text());
            const std::uint64_t outside = reader.number();
            for (std::uint64_t b = 0; b < outside && reader.good; ++b) s.outsideBases.push_back(reader.text());
            s.type = reader.type();
            s.typeSpelling = reader.text();
            s.canonicalType = reader.text();
            s.hasInitializer = reader.number() != 0;
            s.initializer = reader.text();
            s.flags = static_cast<std::uint32_t>(reader.number());
            const std::uint64_t origin = reader.number();
            s.origin = origin <= static_cast<std::uint64_t>(MemberOrigin::Conditional) ? static_cast<MemberOrigin>(origin)
                                                                                       : MemberOrigin::Source;
            file.symbols.push_back(std::move(s));
        }
        const std::uint64_t includes = reader.number();
        for (std::uint64_t i = 0; i < includes && reader.good; ++i) {
            IncludeEdge e;
            e.includer = reader.text();
            e.included = reader.text();
            e.line = static_cast<std::size_t>(reader.number());
            e.external = reader.number() != 0;
            file.includes.push_back(std::move(e));
        }
        const std::uint64_t references = reader.number();
        for (std::uint64_t i = 0; i < references && reader.good; ++i) {
            std::string usr = reader.text();
            file.references[usr] = static_cast<std::uint32_t>(reader.number());
        }
        const std::uint64_t referenced = reader.number();
        for (std::uint64_t i = 0; i < referenced && reader.good; ++i) {
            std::vector<ReferenceSite>& sites = file.referenceSites[reader.text()];
            const std::uint64_t count = reader.number();
            for (std::uint64_t s = 0; s < count && reader.good; ++s) {
                sites.push_back(reader.site());
            }
        }
        const std::uint64_t facts = reader.number();
        for (std::uint64_t i = 0; i < facts && reader.good; ++i) {
            MemberFact fact;
            fact.fieldUsr = reader.text();
            fact.kind = static_cast<MemberFactKind>(reader.number());
            file.memberFacts.push_back(std::move(fact));
        }
        const std::uint64_t outside = reader.number();
        for (std::uint64_t i = 0; i < outside && reader.good; ++i) {
            std::string usr = reader.text();
            OutsideClass cls;
            cls.name = reader.text();
            const std::uint64_t bases = reader.number();
            for (std::uint64_t b = 0; b < bases && reader.good; ++b) cls.bases.push_back(reader.text());
            file.outsideClasses[usr] = std::move(cls);
        }
        const std::string key = keyOf(file.path);   // before the move: the right side of = runs first
        loaded[key] = std::make_shared<const IndexedFile>(std::move(file));
    }
    if (!reader.good) return false;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->files = std::move(loaded);
    impl_->relinkAll();
    return true;
}

} // namespace cpptools
