#include "cpptools/parser.h"

#include <clang-c/Index.h>

#include <algorithm>
#include <optional>
#include <string_view>

#include "clangutil.h"
#include "clangunit.h"

namespace cpptools {

namespace {

using detail::toStdString;

bool isNameStart(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || static_cast<unsigned char>(c) >= 0x80;
}

bool isNameChar(char c) {
    return isNameStart(c) || (c >= '0' && c <= '9');
}

std::string_view wordAt(std::string_view text, std::size_t offset) {
    std::size_t end = offset;
    while (end < text.size() && isNameChar(text[end])) {
        ++end;
    }
    return end > offset && isNameStart(text[offset]) ? text.substr(offset, end - offset) : std::string_view();
}

bool isClassKind(CXCursorKind kind) {
    return kind == CXCursor_ClassDecl || kind == CXCursor_StructDecl || kind == CXCursor_UnionDecl || kind == CXCursor_ClassTemplate ||
           kind == CXCursor_ClassTemplatePartialSpecialization;
}

// Where the walk looks for a name.
bool namesSomething(CXCursorKind kind) {
    switch (kind) {
        case CXCursor_DeclRefExpr:
        case CXCursor_MemberRefExpr:
        case CXCursor_TypeRef:
        case CXCursor_TemplateRef:
        case CXCursor_NamespaceRef:
        case CXCursor_MemberRef:
        case CXCursor_VariableRef:
        case CXCursor_OverloadedDeclRef:
        case CXCursor_LabelRef:
        case CXCursor_LabelStmt:
        case CXCursor_ConceptSpecializationExpr:
            return true;
        case CXCursor_CXXAccessSpecifier:
            return false;
        default:
            return clang_isDeclaration(kind) != 0;
    }
}

bool isConst(CXType type) {
    if (type.kind == CXType_LValueReference || type.kind == CXType_RValueReference) {
        type = clang_getPointeeType(type);
    }
    while (type.kind == CXType_ConstantArray || type.kind == CXType_IncompleteArray) {
        type = clang_getArrayElementType(type);
    }
    return clang_isConstQualifiedType(type) != 0 || clang_isConstQualifiedType(clang_getCanonicalType(type)) != 0;
}

struct Meaning {
    SemanticKind kind = SemanticKind::Local;
    std::uint8_t modifiers = 0;
};

// What a declaration is. Null for one with no kind of its own.
std::optional<Meaning> meaningOf(CXCursor declaration) {
    Meaning meaning;
    const CXCursorKind parent = clang_getCursorKind(clang_getCursorSemanticParent(declaration));
    const bool member = isClassKind(parent);
    switch (clang_getCursorKind(declaration)) {
        case CXCursor_Namespace:
        case CXCursor_NamespaceAlias:
            meaning.kind = SemanticKind::Namespace;
            return meaning;
        case CXCursor_ClassDecl:
        case CXCursor_StructDecl:
        case CXCursor_UnionDecl:
        case CXCursor_ClassTemplate:
        case CXCursor_ClassTemplatePartialSpecialization:
            meaning.kind = SemanticKind::Class;
            break;
        case CXCursor_EnumDecl:
            meaning.kind = SemanticKind::Enum;
            break;
        case CXCursor_EnumConstantDecl:
            meaning.kind = SemanticKind::Enumerator;
            break;
        case CXCursor_TypedefDecl:
        case CXCursor_TypeAliasDecl:
        case CXCursor_TypeAliasTemplateDecl:
            meaning.kind = SemanticKind::TypeAlias;
            break;
        case CXCursor_TemplateTypeParameter:
        case CXCursor_NonTypeTemplateParameter:
        case CXCursor_TemplateTemplateParameter:
            meaning.kind = SemanticKind::TemplateParameter;
            return meaning;
        case CXCursor_ConceptDecl:
            meaning.kind = SemanticKind::Concept;
            return meaning;
        case CXCursor_FunctionDecl:
        case CXCursor_FunctionTemplate:
        case CXCursor_CXXMethod:
        case CXCursor_Constructor:
        case CXCursor_Destructor:
        case CXCursor_ConversionFunction:
            meaning.kind = member ? SemanticKind::Method : SemanticKind::Function;
            if (member) {
                meaning.modifiers |= clang_CXXMethod_isStatic(declaration) != 0 ? SemanticStatic : 0;
                meaning.modifiers |= clang_CXXMethod_isVirtual(declaration) != 0 ? SemanticVirtual : 0;
                meaning.modifiers |= clang_CXXMethod_isConst(declaration) != 0 ? SemanticReadonly : 0;
            }
            break;
        case CXCursor_FieldDecl:
            meaning.kind = SemanticKind::Field;
            meaning.modifiers |= isConst(clang_getCursorType(declaration)) ? SemanticReadonly : 0;
            break;
        case CXCursor_VarDecl:
            meaning.kind = member ? SemanticKind::Field
                : parent == CXCursor_Namespace || parent == CXCursor_TranslationUnit || parent == CXCursor_LinkageSpec ? SemanticKind::Global
                                                                                                                      : SemanticKind::Local;
            meaning.modifiers |= member ? SemanticStatic : 0;
            meaning.modifiers |= isConst(clang_getCursorType(declaration)) ? SemanticReadonly : 0;
            break;
        case CXCursor_ParmDecl:
            meaning.kind = SemanticKind::Parameter;
            meaning.modifiers |= isConst(clang_getCursorType(declaration)) ? SemanticReadonly : 0;
            return meaning;
        case CXCursor_LabelStmt:
            meaning.kind = SemanticKind::Label;
            return meaning;
        default:
            return std::nullopt;
    }
    if (clang_getCursorAvailability(declaration) == CXAvailability_Deprecated) {
        meaning.modifiers |= SemanticDeprecated;
    }
    return meaning;
}

struct Walk {
    CXFile file = nullptr;
    std::string_view text;
    std::size_t from = 0;
    std::size_t to = 0;
    std::vector<SemanticToken> found;
    std::set<std::string> aliases;   // of the types met: see noteAlias()
};

// libclang has no cursor for the name in "std::size_t n", a typedef reached through a using declaration, and no declaration
// for the type: only its spelling says there is one.
void noteAlias(CXType type, std::set<std::string>& aliases, int depth = 0) {
    while (type.kind == CXType_Pointer || type.kind == CXType_LValueReference || type.kind == CXType_RValueReference) {
        type = clang_getPointeeType(type);
    }
    if (type.kind == CXType_Invalid || depth > 3) {
        return;
    }
    const int arguments = clang_Type_getNumTemplateArguments(type);
    for (int i = 0; i < arguments; ++i) {
        noteAlias(clang_Type_getTemplateArgumentAsType(type, static_cast<unsigned>(i)), aliases, depth + 1);
    }
    if (arguments <= 0 && type.kind == CXType_Unexposed && clang_isInvalid(clang_getCursorKind(clang_getTypeDeclaration(type))) != 0) {
        const std::string spelling = toStdString(clang_getTypeSpelling(type));
        const std::size_t scope = spelling.rfind("::");
        if (scope != std::string::npos && wordAt(spelling, scope + 2).size() == spelling.size() - scope - 2) {
            aliases.insert(spelling.substr(scope + 2));
        }
    }
}

CXChildVisitResult visitName(CXCursor cursor, CXCursor /*parent*/, CXClientData data) {
    auto& walk = *static_cast<Walk*>(data);
    const CXCursorKind kind = clang_getCursorKind(cursor);
    const bool declares = clang_isDeclaration(kind) != 0;
    const CXSourceLocation location = clang_getCursorLocation(cursor);
    if (declares) {
        // By where it is expanded: what a macro of a header makes here still has this file's names in it.
        CXFile file = nullptr;
        clang_getExpansionLocation(location, &file, nullptr, nullptr, nullptr);
        if (file == nullptr || clang_File_isEqual(file, walk.file) == 0) {
            return CXChildVisit_Continue;
        }
        const CXSourceRange extent = clang_getCursorExtent(cursor);
        unsigned start = 0;
        unsigned end = 0;
        clang_getExpansionLocation(clang_getRangeStart(extent), nullptr, nullptr, nullptr, &start);
        clang_getExpansionLocation(clang_getRangeEnd(extent), nullptr, nullptr, nullptr, &end);
        // Its end is where its last token starts, for one a macro ends.
        if (start >= walk.to || (end < walk.from && end > start)) {
            return CXChildVisit_Continue;
        }
        if (kind == CXCursor_VarDecl || kind == CXCursor_ParmDecl || kind == CXCursor_FieldDecl) {
            noteAlias(clang_getCursorType(cursor), walk.aliases);
        } else if (kind == CXCursor_FunctionDecl || kind == CXCursor_CXXMethod) {
            noteAlias(clang_getCursorResultType(cursor), walk.aliases);
        }
    } else if (kind == CXCursor_CXXStaticCastExpr || kind == CXCursor_CXXFunctionalCastExpr) {
        noteAlias(clang_getCursorType(cursor), walk.aliases);
    }
    if (!namesSomething(kind)) {
        return CXChildVisit_Recurse;
    }

    CXFile file = nullptr;
    unsigned at = 0;
    clang_getFileLocation(location, &file, nullptr, nullptr, &at);
    std::size_t offset = at;
    if (file == nullptr || clang_File_isEqual(file, walk.file) == 0 || offset >= walk.text.size()) {
        return CXChildVisit_Recurse;
    }
    if (walk.text[offset] == '~') {   // a destructor
        ++offset;
        while (offset < walk.text.size() && (walk.text[offset] == ' ' || walk.text[offset] == '\t')) {
            ++offset;
        }
    }
    const std::string_view word = wordAt(walk.text, offset);
    if (word.empty() || offset < walk.from || offset >= walk.to) {
        return CXChildVisit_Recurse;
    }
    CXCursor target = declares || kind == CXCursor_LabelStmt ? cursor : clang_getCursorReferenced(cursor);
    if (clang_getCursorKind(target) == CXCursor_OverloadedDeclRef && clang_getNumOverloadedDecls(target) > 0) {
        target = clang_getOverloadedDecl(target, 0);
    }
    if (clang_Cursor_isNull(target)) {
        return CXChildVisit_Recurse;
    }
    // What is written there has to be its name: not a macro's that expands to it, "auto", "operator".
    std::string name = toStdString(clang_getCursorSpelling(target));
    const std::size_t nameStart = !name.empty() && name[0] == '~' ? 1 : 0;
    if (word != wordAt(name, nameStart) || word == "operator") {
        return CXChildVisit_Recurse;
    }
    std::optional<Meaning> meaning = meaningOf(target);
    if (!meaning && clang_getCursorKind(target) == CXCursor_UnexposedDecl) {
        meaning = Meaning{};   // a structured binding's name
    }
    if (meaning) {
        if (declares || kind == CXCursor_LabelStmt) {
            meaning->modifiers |= SemanticDeclaration;
        }
        walk.found.push_back(SemanticToken{ offset, word.size(), meaning->kind, meaning->modifiers });
    }
    return CXChildVisit_Recurse;
}

// The names nothing was found for: macros, and typedefs written with their namespace.
void addLeftOver(CXTranslationUnit unit, const Walk& walk, const MacroPlaces& macros, std::vector<SemanticToken>& tokens) {
    CXToken* read = nullptr;
    unsigned count = 0;
    clang_tokenize(unit, clang_getRange(clang_getLocationForOffset(unit, walk.file, static_cast<unsigned>(walk.from)),
                                        clang_getLocationForOffset(unit, walk.file, static_cast<unsigned>(walk.to))), &read, &count);
    std::size_t next = 0;
    std::vector<SemanticToken> more;
    std::string_view before;
    for (unsigned i = 0; i < count; ++i) {
        unsigned at = 0;
        clang_getSpellingLocation(clang_getTokenLocation(unit, read[i]), nullptr, nullptr, nullptr, &at);
        if (clang_getTokenKind(read[i]) != CXToken_Identifier) {
            before = clang_getTokenKind(read[i]) == CXToken_Punctuation && at < walk.text.size() ? walk.text.substr(at, 2) : std::string_view();
            continue;
        }
        while (next < tokens.size() && tokens[next].offset < at) {
            ++next;
        }
        const std::string_view word = wordAt(walk.text, at);
        if (word.empty() || at >= walk.to || (next < tokens.size() && tokens[next].offset == at)) {
            before = {};
            continue;
        }
        const std::string name(word);
        if (macros.at.count(at) == 0 && macros.names.count(name) != 0) {
            more.push_back(SemanticToken{ at, word.size(), SemanticKind::Macro, 0 });
        } else if (before == "::" && walk.aliases.count(name) != 0) {
            more.push_back(SemanticToken{ at, word.size(), SemanticKind::TypeAlias, 0 });
        }
        before = {};
    }
    clang_disposeTokens(unit, read, count);
    const std::size_t middle = tokens.size();
    tokens.insert(tokens.end(), more.begin(), more.end());
    std::inplace_merge(tokens.begin(), tokens.begin() + static_cast<std::ptrdiff_t>(middle), tokens.end(),
                       [](const SemanticToken& a, const SemanticToken& b) { return a.offset < b.offset; });
}

} // namespace

std::vector<SemanticToken> Session::semanticTokens(std::size_t from, std::size_t to, const MacroPlaces& macros) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!unit_) {
        return {};
    }
    Walk walk;
    walk.file = clang_getFile(unit_.get(), path_.c_str());
    std::size_t size = 0;
    const char* text = walk.file != nullptr ? clang_getFileContents(unit_.get(), walk.file, &size) : nullptr;
    if (text == nullptr || from >= to || from >= size) {
        return {};
    }
    walk.text = std::string_view(text, size);
    walk.from = from;
    walk.to = to < size ? to : size;
    for (auto at = macros.at.lower_bound(from); at != macros.at.end() && at->first < walk.to; ++at) {
        const std::string_view word = wordAt(walk.text, at->first);
        if (!word.empty()) {
            walk.found.push_back(SemanticToken{ at->first, word.size(), SemanticKind::Macro,
                                                static_cast<std::uint8_t>(at->second ? SemanticDeclaration : 0) });
        }
    }
    clang_visitChildren(clang_getTranslationUnitCursor(unit_.get()), &visitName, &walk);
    // The first found at a place stands: a declaration before what is in it, a class's name before its constructor's use.
    std::stable_sort(walk.found.begin(), walk.found.end(), [](const SemanticToken& a, const SemanticToken& b) { return a.offset < b.offset; });
    std::vector<SemanticToken> tokens = std::move(walk.found);
    tokens.erase(std::unique(tokens.begin(), tokens.end(), [](const SemanticToken& a, const SemanticToken& b) { return a.offset == b.offset; }),
                 tokens.end());
    addLeftOver(unit_.get(), walk, macros, tokens);
    return tokens;
}

} // namespace cpptools
