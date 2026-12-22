#include "cpptools/parser.h"
#include "cpptools/log.h"
#include "clangutil.h"

#include <clang-c/Index.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace cpptools {

void TranslationUnitDeleter::operator()(CXTranslationUnitImpl* tu) const {
    clang_disposeTranslationUnit(tu);
}

namespace {

using UniqueTranslationUnit = std::unique_ptr<CXTranslationUnitImpl, TranslationUnitDeleter>;

using detail::collectDiagnostics;
using detail::toSourceLocation;
using detail::toStdString;

// Kinds worth surfacing in a symbol outline - a filter over libclang's own cursor kinds, not a
// reclassification of them (mirrors CppNativeEditorVsix's CppParser::IsOutlineWorthy).
bool isOutlineWorthy(CXCursorKind kind) {
    switch (kind) {
        case CXCursor_Namespace:
        case CXCursor_ClassDecl:
        case CXCursor_StructDecl:
        case CXCursor_UnionDecl:
        case CXCursor_EnumDecl:
        case CXCursor_ClassTemplate:
        case CXCursor_FunctionDecl:
        case CXCursor_CXXMethod:
        case CXCursor_Constructor:
        case CXCursor_Destructor:
        case CXCursor_FieldDecl:
        case CXCursor_VarDecl:
        case CXCursor_TypedefDecl:
            return true;
        default:
            return false;
    }
}

SymbolKind toSymbolKind(CXCursorKind kind) {
    switch (kind) {
        case CXCursor_Namespace: return SymbolKind::Namespace;
        case CXCursor_ClassDecl: return SymbolKind::Class;
        case CXCursor_StructDecl: return SymbolKind::Struct;
        case CXCursor_UnionDecl: return SymbolKind::Union;
        case CXCursor_EnumDecl: return SymbolKind::Enum;
        case CXCursor_ClassTemplate: return SymbolKind::ClassTemplate;
        case CXCursor_FunctionDecl: return SymbolKind::Function;
        case CXCursor_CXXMethod: return SymbolKind::Method;
        case CXCursor_Constructor: return SymbolKind::Constructor;
        case CXCursor_Destructor: return SymbolKind::Destructor;
        case CXCursor_FieldDecl: return SymbolKind::Field;
        case CXCursor_VarDecl: return SymbolKind::Variable;
        case CXCursor_TypedefDecl: return SymbolKind::Typedef;
        default: return SymbolKind::Other;
    }
}

// Cursor kinds worth renaming - the same idea as isOutlineWorthy, plus the local/parameter kinds
// that never show up there but are common rename targets.
bool isRenamableCursorKind(CXCursorKind kind) {
    switch (kind) {
        case CXCursor_Namespace:
        case CXCursor_ClassDecl:
        case CXCursor_StructDecl:
        case CXCursor_UnionDecl:
        case CXCursor_EnumDecl:
        case CXCursor_ClassTemplate:
        case CXCursor_FunctionDecl:
        case CXCursor_CXXMethod:
        case CXCursor_Constructor:
        case CXCursor_Destructor:
        case CXCursor_FieldDecl:
        case CXCursor_VarDecl:
        case CXCursor_ParmDecl:
        case CXCursor_TypedefDecl:
        case CXCursor_TypeAliasDecl:
        case CXCursor_EnumConstantDecl:
        case CXCursor_NonTypeTemplateParameter:
        case CXCursor_TemplateTypeParameter:
        case CXCursor_TemplateTemplateParameter:
            return true;
        default:
            return false;
    }
}

// What cursor stands for the same symbol everywhere it's spelled: a reference's target, or the
// cursor itself when it isn't a reference (clang_getCursorReferenced already returns a declaration
// cursor unchanged).
CXCursor resolveReferenced(CXCursor cursor) {
    CXCursor referenced = clang_getCursorReferenced(cursor);
    return clang_Cursor_isNull(referenced) ? cursor : referenced;
}

struct OccurrenceContext {
    CXCursor target;   // canonical
    std::vector<Occurrence>* result;
    CXFile mainFile;
    std::string_view mainText;   // the main file's buffer
};

// Whether mainText has name at [start, start + name.size()) inside a #define directive.
bool isInMacroDefinition(std::string_view mainText, std::size_t start, std::string_view name) {
    if (start + name.size() > mainText.size() || mainText.substr(start, name.size()) != name) {
        return false;
    }
    // Back to the directive's first line: a line break escaped by '\' continues it.
    std::size_t lineStart = start;
    while (lineStart > 0) {
        const std::size_t newline = mainText.rfind('\n', lineStart - 1);
        if (newline == std::string_view::npos) {
            lineStart = 0;
            break;
        }
        std::size_t before = newline;
        if (before > 0 && mainText[before - 1] == '\r') {
            --before;
        }
        if (before == 0 || mainText[before - 1] != '\\') {
            lineStart = newline + 1;
            break;
        }
        lineStart = before - 1;
    }
    auto skipBlanks = [&](std::size_t at) {
        while (at < start && (mainText[at] == ' ' || mainText[at] == '\t')) {
            ++at;
        }
        return at;
    };
    std::size_t at = skipBlanks(lineStart);
    if (at >= start || mainText[at] != '#') {
        return false;
    }
    at = skipBlanks(at + 1);
    return mainText.substr(at, 6) == "define";
}

CXChildVisitResult visitForOccurrences(CXCursor cursor, CXCursor /*parent*/, CXClientData clientData) {
    auto* context = static_cast<OccurrenceContext*>(clientData);
    // Only the main file's occurrences count, and nothing expanded in a header contains any (a
    // header macro expanded here is expanded here, so its arguments are still visited).
    CXFile expandedIn = nullptr;
    clang_getExpansionLocation(clang_getCursorLocation(cursor), &expandedIn, nullptr, nullptr, nullptr);
    if (expandedIn != nullptr && context->mainFile != nullptr && clang_File_isEqual(expandedIn, context->mainFile) == 0) {
        return CXChildVisit_Continue;
    }
    CXCursor referenced = resolveReferenced(cursor);
    if (!clang_Cursor_isNull(referenced) && clang_equalCursors(clang_getCanonicalCursor(referenced), context->target)) {
        // Just the name, not (say) a VarDecl's whole "int x = 1" extent.
        CXSourceRange nameRange = clang_Cursor_getSpellingNameRange(cursor, 0, 0);
        unsigned start = 0;
        unsigned end = 0;
        clang_getSpellingLocation(clang_getRangeStart(nameRange), nullptr, nullptr, nullptr, &start);
        clang_getSpellingLocation(clang_getRangeEnd(nameRange), nullptr, nullptr, nullptr, &end);
        // Written in this file. A macro argument's file location is its spelling. A token in a macro
        // body is filed under the expansion, and libclang names this file with the body's own start
        // offset (and the expansion's end) even when the body is in a header - so it counts only if
        // this file has the name there, in a #define.
        CXFile file = nullptr;
        unsigned fileOffset = 0;
        clang_getFileLocation(clang_getRangeStart(nameRange), &file, nullptr, nullptr, &fileOffset);
        bool written = file != nullptr && clang_File_isEqual(file, context->mainFile) != 0 && end > start;
        if (written && fileOffset != start) {
            const std::string name = toStdString(clang_getCursorSpelling(cursor));
            written = !name.empty() && isInMacroDefinition(context->mainText, start, name);
            end = start + static_cast<unsigned>(name.size());
        }
        if (written) {
            context->result->push_back(Occurrence{ start, end - start });
        }
    }
    // Always recurse: a match can be nested inside another (e.g. a call's callee reference).
    return CXChildVisit_Recurse;
}

struct VisitContext {
    std::vector<Symbol>* symbols;
};

CXChildVisitResult visitCursor(CXCursor cursor, CXCursor /*parent*/, CXClientData clientData) {
    auto* context = static_cast<VisitContext*>(clientData);
    CXSourceLocation location = clang_getCursorLocation(cursor);

    // Skip anything pulled in from #include'd headers - only symbols physically in the parsed
    // file itself. And don't look inside it: a declaration written in a header can't contain
    // anything written in this file, and walking all of <vector>, <string>, ... on every parse was
    // most of what parsing a file with heavy includes cost.
    if (clang_Location_isFromMainFile(location) == 0) {
        return CXChildVisit_Continue;
    }

    CXCursorKind kind = clang_getCursorKind(cursor);
    if (!isOutlineWorthy(kind)) {
        return CXChildVisit_Recurse;
    }

    std::string name = toStdString(clang_getCursorSpelling(cursor));
    if (name.empty()) {
        return CXChildVisit_Recurse;
    }

    Symbol symbol;
    symbol.name = name;
    symbol.kind = toSymbolKind(kind);
    symbol.location = toSourceLocation(location);

    VisitContext childContext{&symbol.children};
    clang_visitChildren(cursor, &visitCursor, &childContext);

    context->symbols->push_back(std::move(symbol));
    return CXChildVisit_Continue;
}

std::vector<const char*> toCStrings(const std::vector<std::string>& args) {
    std::vector<const char*> result;
    result.reserve(args.size());
    for (const std::string& arg : args) {
        result.push_back(arg.c_str());
    }
    return result;
}

} // namespace

ClangIndex::ClangIndex() {
    index_ = clang_createIndex(/*excludeDeclarationsFromPCH*/ 0, /*displayDiagnostics*/ 0);
    if (!index_) {
        throw std::runtime_error("ClangIndex::ClangIndex: clang_createIndex returned null");
    }
}

ClangIndex::~ClangIndex() {
    if (index_) {
        clang_disposeIndex(index_);
    }
}

ClangIndex::ClangIndex(ClangIndex&& other) noexcept : index_(other.index_) {
    other.index_ = nullptr;
}

ClangIndex& ClangIndex::operator=(ClangIndex&& other) noexcept {
    if (this != &other) {
        if (index_) {
            clang_disposeIndex(index_);
        }
        index_ = other.index_;
        other.index_ = nullptr;
    }
    return *this;
}

std::vector<std::string> defaultCompileArgs() {
    std::vector<std::string> args{"-std=c++17", "-xc++"};
#ifdef _WIN32
    // The MSVC STL refuses a compiler it doesn't know (VS 2026's wants Clang 20; this libclang may
    // be older) with a static_assert in <yvals_core.h> - this is its own switch for that.
    args.push_back("-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH");
#endif
    // A header is the main file here: don't warn about "#pragma once" in it.
    args.push_back("-Wno-pragma-once-outside-header");
    return args;
}

namespace {

// Editing options (which include the precompiled preamble a reparse reuses). KeepGoing: carry on after
// a fatal error (a missing #include is one), like an IDE - or every diagnostic after the first missing
// header would be lost.
unsigned parseOptions() {
    // Not clang_defaultEditingTranslationUnitOptions(): that includes CacheCompletionResults, which
    // rebuilds a code-completion cache over every top-level declaration - all of <vector>, <string>, ...
    // - on every reparse, and nothing here completes code. The preamble (the includes at the top) is
    // precompiled on the first parse and reused by every reparse, with the bodies of the functions
    // in it skipped (nobody looks at those).
    return CXTranslationUnit_PrecompiledPreamble | CXTranslationUnit_CreatePreambleOnFirstParse |
           CXTranslationUnit_SkipFunctionBodies | CXTranslationUnit_LimitSkipFunctionBodiesToPreamble |
           CXTranslationUnit_KeepGoing;
}

// A parse that produced no translation unit, as a result.
ParseResult failedParse(const std::string& filePath, int errorCode) {
    ParseResult result;
    Diagnostic diagnostic;
    diagnostic.severity = Severity::Fatal;
    diagnostic.message = "failed to parse translation unit (libclang error code " + std::to_string(errorCode) + ")";
    diagnostic.location.file = filePath;
    log(Severity::Fatal, diagnostic.message + " [" + filePath + "]");
    result.diagnostics.push_back(std::move(diagnostic));
    return result;
}

ParseResult readTranslationUnit(CXTranslationUnit tu) {
    ParseResult result;
    result.diagnostics = collectDiagnostics(tu);

    VisitContext context{&result.symbols};
    CXCursor rootCursor = clang_getTranslationUnitCursor(tu);
    clang_visitChildren(rootCursor, &visitCursor, &context);
    return result;
}

CXUnsavedFile unsavedFileFor(const std::string& filePath, const std::string& content) {
    CXUnsavedFile unsavedFile;
    unsavedFile.Filename = filePath.c_str();
    unsavedFile.Contents = content.c_str();
    unsavedFile.Length = static_cast<unsigned long>(content.size());
    return unsavedFile;
}

// Parses from scratch; null (and *error set) when libclang gives nothing back.
UniqueTranslationUnit parseFresh(CXIndex index, const std::string& filePath, const std::string& content,
                                 const std::vector<std::string>& compileArgs, CXErrorCode* error) {
    CXUnsavedFile unsavedFile = unsavedFileFor(filePath, content);
    std::vector<const char*> args = toCStrings(compileArgs);
    CXTranslationUnit rawTu = nullptr;
    *error = clang_parseTranslationUnit2(index, filePath.c_str(), args.data(), static_cast<int>(args.size()),
                                         &unsavedFile, 1, parseOptions(), &rawTu);
    if (*error != CXError_Success || !rawTu) {
        return nullptr;
    }
    return UniqueTranslationUnit(rawTu);
}

} // namespace

Parser::Parser() = default;

ParseResult Parser::parseBuffer(const std::string& filePath, const std::string& content,
                                 const std::vector<std::string>& compileArgs) {
    CXErrorCode error = CXError_Success;
    UniqueTranslationUnit tu = parseFresh(index_.get(), filePath, content, compileArgs, &error);
    if (!tu) {
        return failedParse(filePath, static_cast<int>(error));
    }
    return readTranslationUnit(tu.get());
}

std::vector<Diagnostic> Parser::diagnose(const std::string& filePath, const std::vector<UnsavedFile>& buffers,
                                         const std::vector<std::string>& compileArgs) {
    std::vector<CXUnsavedFile> unsaved;
    unsaved.reserve(buffers.size());
    for (const UnsavedFile& b : buffers) {
        unsaved.push_back(unsavedFileFor(b.path, b.text));
    }
    std::vector<const char*> args = toCStrings(compileArgs);
    CXTranslationUnit raw = nullptr;
    const CXErrorCode error = clang_parseTranslationUnit2(index_.get(), filePath.c_str(), args.data(), static_cast<int>(args.size()),
                                                          unsaved.empty() ? nullptr : unsaved.data(),
                                                          static_cast<unsigned>(unsaved.size()), CXTranslationUnit_KeepGoing, &raw);
    if (error != CXError_Success || raw == nullptr) {
        return failedParse(filePath, static_cast<int>(error)).diagnostics;
    }
    UniqueTranslationUnit tu(raw);
    return collectDiagnostics(tu.get());
}

Session::Session() = default;

ParseResult Session::update(const std::string& filePath, const std::string& content,
                            const std::vector<std::string>& compileArgs) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (unit_ && path_ == filePath && args_ == compileArgs) {
        CXUnsavedFile unsavedFile = unsavedFileFor(filePath, content);
        if (clang_reparseTranslationUnit(unit_.get(), 1, &unsavedFile, clang_defaultReparseOptions(unit_.get())) == 0) {
            ++reparses_;
            return readTranslationUnit(unit_.get());
        }
        unit_.reset();   // a failed reparse leaves the unit unusable: start over
    }

    unit_.reset();
    CXErrorCode error = CXError_Success;
    unit_ = parseFresh(index_.get(), filePath, content, compileArgs, &error);
    if (!unit_) {
        return failedParse(filePath, static_cast<int>(error));
    }
    path_ = filePath;
    args_ = compileArgs;
    ++parses_;
    return readTranslationUnit(unit_.get());
}

std::size_t Session::parseCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return parses_;
}

std::size_t Session::reparseCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return reparses_;
}

namespace {

// The declaration the name spelled at byte `offset` stands for (or is), or a null cursor when the offset isn't on a name.
CXCursor referencedAt(CXTranslationUnit unit, const std::string& path, std::size_t offset) {
    const CXCursor none = clang_getNullCursor();
    CXFile file = clang_getFile(unit, path.c_str());
    if (file == nullptr) {
        return none;
    }
    CXSourceLocation location = clang_getLocationForOffset(unit, file, static_cast<unsigned>(offset));
    CXCursor cursor = clang_getCursor(unit, location);
    if (clang_Cursor_isNull(cursor) || clang_isInvalid(clang_getCursorKind(cursor))) {
        return none;
    }
    // clang_getCursor snaps to the cursor whose EXTENT contains the location, which for a
    // declaration is the whole "int count = 0;" - so also require offset be within the symbol's
    // own spelling name range (just "count"), not merely somewhere inside its declaration.
    CXSourceRange ownName = clang_Cursor_getSpellingNameRange(cursor, 0, 0);
    CXFile ownFile = nullptr;
    unsigned ownStart = 0;
    unsigned ownEnd = 0;
    clang_getSpellingLocation(clang_getRangeStart(ownName), &ownFile, nullptr, nullptr, &ownStart);
    clang_getSpellingLocation(clang_getRangeEnd(ownName), nullptr, nullptr, nullptr, &ownEnd);
    if (ownFile == nullptr || offset < ownStart || offset >= ownEnd) {
        return none;
    }
    CXCursor referenced = resolveReferenced(cursor);
    if (clang_Cursor_isNull(referenced) || clang_isInvalid(clang_getCursorKind(referenced))) {
        return none;
    }
    return referenced;
}

// The same, for a symbol a rename can change; a null cursor otherwise.
CXCursor renamableTargetAt(CXTranslationUnit unit, const std::string& path, std::size_t offset) {
    const CXCursor referenced = referencedAt(unit, path, offset);
    if (clang_Cursor_isNull(referenced) || !isRenamableCursorKind(clang_getCursorKind(referenced))) {
        return clang_getNullCursor();
    }
    return referenced;
}

bool isScopeKind(CXCursorKind kind) {
    return kind == CXCursor_Namespace || kind == CXCursor_ClassDecl || kind == CXCursor_StructDecl ||
           kind == CXCursor_UnionDecl || kind == CXCursor_EnumDecl || kind == CXCursor_ClassTemplate ||
           kind == CXCursor_ClassTemplatePartialSpecialization;
}

// "ns::Outer::" for a declaration inside those scopes; "" at file scope or inside a function.
std::string scopePrefixOf(CXCursor cursor) {
    std::string prefix;
    for (CXCursor parent = clang_getCursorSemanticParent(cursor);
         !clang_Cursor_isNull(parent) && isScopeKind(clang_getCursorKind(parent));
         parent = clang_getCursorSemanticParent(parent)) {
        std::string name = toStdString(clang_getCursorSpelling(parent));
        if (name.empty()) {
            name = "(anonymous)";
        }
        prefix = name + "::" + prefix;
    }
    return prefix;
}

bool isInFunction(CXCursor cursor) {
    const CXCursorKind parent = clang_getCursorKind(clang_getCursorSemanticParent(cursor));
    return parent == CXCursor_FunctionDecl || parent == CXCursor_CXXMethod || parent == CXCursor_Constructor ||
           parent == CXCursor_Destructor || parent == CXCursor_FunctionTemplate || parent == CXCursor_ConversionFunction ||
           parent == CXCursor_LambdaExpr;
}

std::string typeOf(CXCursor cursor) {
    return toStdString(clang_getTypeSpelling(clang_getCursorType(cursor)));
}

std::string describe(CXCursor cursor) {
    const CXCursorKind kind = clang_getCursorKind(cursor);
    const std::string name = toStdString(clang_getCursorSpelling(cursor));
    const std::string qualified = scopePrefixOf(cursor) + name;
    std::string text;
    switch (kind) {
        case CXCursor_VarDecl:
            text = (isInFunction(cursor) ? "local " : "variable ") + typeOf(cursor) + " " + (isInFunction(cursor) ? name : qualified);
            break;
        case CXCursor_ParmDecl:
            text = "parameter " + typeOf(cursor) + " " + name;
            break;
        case CXCursor_FieldDecl:
            text = "field " + typeOf(cursor) + " " + qualified;
            break;
        case CXCursor_EnumConstantDecl:
            text = "enumerator " + qualified + " = " + std::to_string(clang_getEnumConstantDeclValue(cursor));
            break;
        case CXCursor_FunctionDecl:
        case CXCursor_CXXMethod:
        case CXCursor_FunctionTemplate:
        case CXCursor_ConversionFunction: {
            const std::string result = toStdString(clang_getTypeSpelling(clang_getCursorResultType(cursor)));
            const bool member = kind == CXCursor_CXXMethod || kind == CXCursor_ConversionFunction ||
                                (kind == CXCursor_FunctionTemplate && isScopeKind(clang_getCursorKind(clang_getCursorSemanticParent(cursor))) &&
                                 clang_getCursorKind(clang_getCursorSemanticParent(cursor)) != CXCursor_Namespace);
            text = std::string(clang_CXXMethod_isStatic(cursor) ? "static " : "") + (member ? "method " : "function ") +
                   (result.empty() ? "" : result + " ") + scopePrefixOf(cursor) + toStdString(clang_getCursorDisplayName(cursor)) +
                   (clang_CXXMethod_isConst(cursor) ? " const" : "");
            break;
        }
        case CXCursor_Constructor:
        case CXCursor_Destructor:
            text = std::string(kind == CXCursor_Constructor ? "constructor " : "destructor ") + scopePrefixOf(cursor) +
                   toStdString(clang_getCursorDisplayName(cursor));
            break;
        case CXCursor_ClassDecl:
        case CXCursor_ClassTemplate:
            text = "class " + qualified;
            break;
        case CXCursor_StructDecl:
            text = "struct " + qualified;
            break;
        case CXCursor_UnionDecl:
            text = "union " + qualified;
            break;
        case CXCursor_EnumDecl:
            text = std::string(clang_EnumDecl_isScoped(cursor) ? "enum class " : "enum ") + qualified;
            break;
        case CXCursor_TypedefDecl:
        case CXCursor_TypeAliasDecl:
            text = "type " + qualified + " = " + toStdString(clang_getTypeSpelling(clang_getTypedefDeclUnderlyingType(cursor)));
            break;
        case CXCursor_Namespace:
            text = "namespace " + qualified;
            break;
        case CXCursor_TemplateTypeParameter:
            text = "template parameter " + name;
            break;
        default:
            if (name.empty()) {
                return std::string();
            }
            text = qualified;
            break;
    }
    const std::string brief = toStdString(clang_Cursor_getBriefCommentText(cursor));
    if (!brief.empty()) {
        text += "\n" + brief;
    }
    return text;
}

bool locationOf(CXCursor cursor, SymbolLocation& out) {
    CXFile file = nullptr;
    unsigned line = 0;
    unsigned column = 0;
    unsigned offset = 0;
    clang_getSpellingLocation(clang_getCursorLocation(cursor), &file, &line, &column, &offset);
    if (file == nullptr || line == 0) {
        return false;
    }
    out.path = toStdString(clang_getFileName(file));
    out.line = line;
    out.column = column;
    out.offset = offset;
    return true;
}

bool isFunctionLike(CXCursorKind kind) {
    return kind == CXCursor_FunctionDecl || kind == CXCursor_CXXMethod || kind == CXCursor_FunctionTemplate ||
           kind == CXCursor_Constructor || kind == CXCursor_Destructor;
}

// Two functions whose parameter types (and method const-ness) match: an overload with the same
// signature is a redefinition, not an overload. Templates are left alone (their parameters can differ).
bool sameSignature(CXCursor a, CXCursor b) {
    if (clang_getCursorKind(a) == CXCursor_FunctionTemplate || clang_getCursorKind(b) == CXCursor_FunctionTemplate) {
        return false;
    }
    const CXType typeA = clang_getCursorType(a);
    const CXType typeB = clang_getCursorType(b);
    const int count = clang_getNumArgTypes(typeA);
    if (count < 0 || count != clang_getNumArgTypes(typeB)) {
        return false;
    }
    if (clang_CXXMethod_isConst(a) != clang_CXXMethod_isConst(b) ||
        clang_Type_getCXXRefQualifier(typeA) != clang_Type_getCXXRefQualifier(typeB)) {
        return false;
    }
    for (int i = 0; i < count; ++i) {
        const CXType argA = clang_getCanonicalType(clang_getArgType(typeA, static_cast<unsigned>(i)));
        const CXType argB = clang_getCanonicalType(clang_getArgType(typeB, static_cast<unsigned>(i)));
        if (!clang_equalTypes(argA, argB)) {
            return false;
        }
    }
    return true;
}

bool isClassLike(CXCursorKind kind) {
    return kind == CXCursor_StructDecl || kind == CXCursor_ClassDecl || kind == CXCursor_UnionDecl ||
           kind == CXCursor_ClassTemplate || kind == CXCursor_ClassTemplatePartialSpecialization;
}

struct ConflictContext {
    CXCursor target;   // canonical
    std::string name;
    bool targetIsFunction;
    bool found;
    bool sameSignature;
};

CXChildVisitResult visitForConflict(CXCursor cursor, CXCursor /*parent*/, CXClientData clientData) {
    auto* context = static_cast<ConflictContext*>(clientData);
    if (toStdString(clang_getCursorSpelling(cursor)) != context->name) {
        return CXChildVisit_Continue;
    }
    if (clang_equalCursors(clang_getCanonicalCursor(cursor), context->target)) {
        return CXChildVisit_Continue;
    }
    // Functions may share a name (overloads) unless the parameters match too; anything else with the name is a clash.
    if (context->targetIsFunction && isFunctionLike(clang_getCursorKind(cursor))) {
        if (!sameSignature(cursor, context->target)) {
            return CXChildVisit_Continue;
        }
        context->sameSignature = true;
    }
    context->found = true;
    return CXChildVisit_Break;
}

// ---- locals and parameters: a scan of the main file's block scopes ----

bool opensScope(CXCursorKind kind) {
    return isFunctionLike(kind) || kind == CXCursor_ConversionFunction || kind == CXCursor_LambdaExpr ||
           kind == CXCursor_CompoundStmt || kind == CXCursor_ForStmt || kind == CXCursor_CXXForRangeStmt ||
           kind == CXCursor_IfStmt || kind == CXCursor_WhileStmt || kind == CXCursor_SwitchStmt ||
           kind == CXCursor_CXXCatchStmt;
}

bool isReferenceKind(CXCursorKind kind) {
    return kind == CXCursor_DeclRefExpr || kind == CXCursor_MemberRefExpr || kind == CXCursor_TypeRef ||
           kind == CXCursor_TemplateRef || kind == CXCursor_NamespaceRef || kind == CXCursor_OverloadedDeclRef ||
           kind == CXCursor_MemberRef || kind == CXCursor_VariableRef;
}

struct BlockScope {
    int parent;
    unsigned end;
    bool attached;   // a function's or for/if/while's own block: same scope as its parent's parameters / init
};

struct ScopedName {
    std::string name;
    CXCursor canonical;
    unsigned offset;
    unsigned line;
    int scope;
    bool isDeclaration;
    bool qualified;   // written after ".", "->" or "::", so a local of the same name can't capture it
};

struct ScopeScan {
    std::vector<BlockScope> scopes;
    std::vector<ScopedName> names;
    const char* text = nullptr;
    std::size_t size = 0;

    bool isWithin(int scope, int ancestor) const {
        while (scope >= 0) {
            if (scope == ancestor) {
                return true;
            }
            scope = scopes[static_cast<std::size_t>(scope)].parent;
        }
        return false;
    }

    // Two declarations here can't share a name: the same block, or a function's parameters and its body.
    bool sameScope(int a, int b) const {
        if (a == b) {
            return true;
        }
        auto attachedTo = [this](int child, int parent) {
            return child >= 0 && scopes[static_cast<std::size_t>(child)].attached &&
                   scopes[static_cast<std::size_t>(child)].parent == parent;
        };
        return attachedTo(a, b) || attachedTo(b, a);
    }

    // Where a name declared in `scope` stops being visible: the end of its block, or of the
    // function / for / if it is attached to.
    unsigned scopeEnd(int scope) const {
        const BlockScope& block = scopes[static_cast<std::size_t>(scope)];
        if (block.attached && block.parent >= 0) {
            return scopes[static_cast<std::size_t>(block.parent)].end;
        }
        return block.end;
    }

    bool qualifiedAt(unsigned offset) const {
        std::size_t i = std::min<std::size_t>(offset, size);
        while (i > 0 && std::isspace(static_cast<unsigned char>(text[i - 1]))) {
            --i;
        }
        if (i == 0) {
            return false;
        }
        const char previous = text[i - 1];
        if (previous == '.') {
            return true;
        }
        if (i >= 2 && ((previous == '>' && text[i - 2] == '-') || (previous == ':' && text[i - 2] == ':'))) {
            return true;
        }
        return false;
    }
};

struct ScanFrame {
    ScopeScan* scan;
    int scope;
    bool blockOwner;   // the cursor being visited opens a non-block scope (function, for, if, ...)
};

unsigned nameOffset(CXCursor cursor, unsigned* line) {
    CXSourceRange name = clang_Cursor_getSpellingNameRange(cursor, 0, 0);
    unsigned offset = 0;
    clang_getSpellingLocation(clang_getRangeStart(name), nullptr, line, nullptr, &offset);
    return offset;
}

CXChildVisitResult visitScopes(CXCursor cursor, CXCursor /*parent*/, CXClientData clientData) {
    auto* frame = static_cast<ScanFrame*>(clientData);
    ScopeScan& scan = *frame->scan;
    if (!clang_Location_isFromMainFile(clang_getCursorLocation(cursor))) {
        return CXChildVisit_Continue;
    }
    const CXCursorKind kind = clang_getCursorKind(cursor);

    if (clang_isDeclaration(kind) || isReferenceKind(kind)) {
        ScopedName entry;
        entry.isDeclaration = clang_isDeclaration(kind) != 0;
        CXCursor referenced = entry.isDeclaration ? cursor : clang_getCursorReferenced(cursor);
        const bool hasTarget = !clang_Cursor_isNull(referenced) && !clang_isInvalid(clang_getCursorKind(referenced));
        entry.name = toStdString(clang_getCursorSpelling(hasTarget ? referenced : cursor));
        entry.canonical = hasTarget ? clang_getCanonicalCursor(referenced) : clang_getNullCursor();
        entry.line = 0;
        entry.offset = nameOffset(cursor, &entry.line);
        entry.scope = frame->scope;
        entry.qualified = !entry.isDeclaration && scan.qualifiedAt(entry.offset);
        if (!entry.name.empty()) {
            scan.names.push_back(std::move(entry));
        }
    }

    ScanFrame child{ &scan, frame->scope, false };
    if (opensScope(kind)) {
        unsigned end = 0;
        clang_getSpellingLocation(clang_getRangeEnd(clang_getCursorExtent(cursor)), nullptr, nullptr, nullptr, &end);
        const bool attached = kind == CXCursor_CompoundStmt && frame->blockOwner;
        scan.scopes.push_back(BlockScope{ frame->scope, end, attached });
        child.scope = static_cast<int>(scan.scopes.size()) - 1;
        child.blockOwner = kind != CXCursor_CompoundStmt;
    }
    clang_visitChildren(cursor, &visitScopes, &child);
    return CXChildVisit_Continue;
}

std::string quoted(const std::string& name) {
    return "\"" + name + "\"";
}

// A rename of a local or parameter onto `newName` that would not compile or would quietly change
// which variable a use refers to.
std::string localRenameConflict(CXTranslationUnit unit, const std::string& path, CXCursor target, const std::string& newName) {
    ScopeScan scan;
    CXFile file = clang_getFile(unit, path.c_str());
    if (file == nullptr) {
        return std::string();
    }
    scan.text = clang_getFileContents(unit, file, &scan.size);
    if (scan.text == nullptr) {
        return std::string();
    }
    ScanFrame root{ &scan, -1, false };
    clang_visitChildren(clang_getTranslationUnitCursor(unit), &visitScopes, &root);

    const CXCursor canonicalTarget = clang_getCanonicalCursor(target);
    const ScopedName* declaration = nullptr;
    for (const ScopedName& entry : scan.names) {
        if (entry.isDeclaration && clang_equalCursors(entry.canonical, canonicalTarget)) {
            declaration = &entry;
            break;
        }
    }
    if (declaration == nullptr || declaration->scope < 0) {
        return std::string();
    }
    const int scope = declaration->scope;
    const unsigned regionStart = declaration->offset;
    const unsigned regionEnd = scan.scopeEnd(scope);
    auto inRegion = [&](unsigned offset) { return offset > regionStart && offset <= regionEnd; };

    for (const ScopedName& other : scan.names) {
        if (other.name != newName || clang_equalCursors(other.canonical, canonicalTarget)) {
            continue;
        }
        if (other.isDeclaration && other.scope >= 0) {
            if (scan.sameScope(other.scope, scope)) {
                return quoted(newName) + " is already declared in this scope (line " + std::to_string(other.line) + ")";
            }
            // Declared in a nested block: a use of the renamed variable after it, inside that block, would bind to it instead.
            if (scan.isWithin(other.scope, scope) && inRegion(other.offset)) {
                const unsigned hiddenEnd = scan.scopeEnd(other.scope);
                for (const ScopedName& use : scan.names) {
                    if (!use.isDeclaration && clang_equalCursors(use.canonical, canonicalTarget) && use.offset > other.offset &&
                        use.offset <= hiddenEnd) {
                        return "the " + quoted(newName) + " declared at line " + std::to_string(other.line) +
                               " would hide this variable at line " + std::to_string(use.line);
                    }
                }
            }
            continue;
        }
        if (other.isDeclaration || other.qualified || !inRegion(other.offset)) {
            continue;
        }
        // A use of some other `newName` inside the renamed variable's scope - unless that one is itself
        // declared inside the scope (then the use still finds it, handled above).
        bool declaredInside = false;
        for (const ScopedName& entry : scan.names) {
            if (entry.isDeclaration && clang_equalCursors(entry.canonical, other.canonical) && entry.scope >= 0 &&
                scan.isWithin(entry.scope, scope) && entry.offset >= regionStart) {
                declaredInside = true;
                break;
            }
        }
        if (!declaredInside) {
            return quoted(newName) + " is used at line " + std::to_string(other.line) + " and would be hidden by the rename";
        }
    }
    return std::string();
}

} // namespace

bool Session::isReservedWord(const std::string& name) {
    static constexpr const char* words[] = {
        "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "bool", "break", "case", "catch",
        "char", "char8_t", "char16_t", "char32_t", "class", "co_await", "co_return", "co_yield", "compl", "concept",
        "const", "const_cast", "consteval", "constexpr", "constinit", "continue", "decltype", "default", "delete",
        "do", "double", "dynamic_cast", "else", "enum", "explicit", "export", "extern", "false", "float", "for",
        "friend", "goto", "if", "inline", "int", "long", "mutable", "namespace", "new", "noexcept", "not", "not_eq",
        "nullptr", "operator", "or", "or_eq", "private", "protected", "public", "register", "reinterpret_cast",
        "requires", "return", "short", "signed", "sizeof", "static", "static_assert", "static_cast", "struct",
        "switch", "template", "this", "thread_local", "throw", "true", "try", "typedef", "typeid", "typename",
        "union", "unsigned", "using", "virtual", "void", "volatile", "wchar_t", "while", "xor", "xor_eq",
    };
    for (const char* word : words) {
        if (name == word) {
            return true;
        }
    }
    return false;
}

std::string Session::renameConflict(std::size_t offset, const std::string& newName) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!unit_) {
        return std::string();
    }
    const bool validName = !newName.empty() && (std::isalpha(static_cast<unsigned char>(newName[0])) || newName[0] == '_') &&
                           std::all_of(newName.begin(), newName.end(), [](char c) {
                               return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
                           });
    if (!validName) {
        return "\"" + newName + "\" is not a valid name";
    }
    if (isReservedWord(newName)) {
        return "\"" + newName + "\" is a C++ keyword";
    }
    const CXCursor target = renamableTargetAt(unit_.get(), path_, offset);
    if (clang_Cursor_isNull(target)) {
        return std::string();
    }
    if (toStdString(clang_getCursorSpelling(target)) == newName) {
        return std::string();
    }
    const CXCursorKind kind = clang_getCursorKind(target);
    const CXCursor scope = clang_getCursorSemanticParent(target);
    if (clang_Cursor_isNull(scope) || clang_isInvalid(clang_getCursorKind(scope))) {
        return std::string();
    }
    const CXCursorKind scopeKind = clang_getCursorKind(scope);
    // A local or a parameter: its function's block scopes decide.
    if ((kind == CXCursor_VarDecl || kind == CXCursor_ParmDecl) && (isFunctionLike(scopeKind) || scopeKind == CXCursor_ConversionFunction)) {
        return localRenameConflict(unit_.get(), path_, target, newName);
    }
    const std::string scopeName = toStdString(clang_getCursorSpelling(scope));
    if (isClassLike(scopeKind) && scopeName == newName) {
        return "\"" + newName + "\" is the name of the class";
    }
    ConflictContext context{ clang_getCanonicalCursor(target), newName, isFunctionLike(kind), false, false };
    clang_visitChildren(scope, &visitForConflict, &context);
    if (context.found) {
        const std::string where = scopeName.empty() ? std::string() : " in " + scopeName;
        if (context.sameSignature) {
            return "\"" + newName + "\" with the same parameters already exists" + where;
        }
        return "\"" + newName + "\" already exists" + where;
    }
    return std::string();
}

std::string Session::describeAt(std::size_t offset) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!unit_) {
        return std::string();
    }
    const CXCursor referenced = referencedAt(unit_.get(), path_, offset);
    return clang_Cursor_isNull(referenced) ? std::string() : describe(referenced);
}

namespace {

const char* completionKind(CXCursorKind kind) {
    switch (kind) {
    case CXCursor_CXXMethod: return "method";
    case CXCursor_FunctionDecl:
    case CXCursor_FunctionTemplate: return "function";
    case CXCursor_Constructor: return "constructor";
    case CXCursor_FieldDecl: return "field";
    case CXCursor_VarDecl:
    case CXCursor_ParmDecl: return "variable";
    case CXCursor_ClassDecl:
    case CXCursor_StructDecl:
    case CXCursor_UnionDecl:
    case CXCursor_ClassTemplate: return "class";
    case CXCursor_EnumDecl: return "enum";
    case CXCursor_EnumConstantDecl: return "member";
    case CXCursor_Namespace: return "namespace";
    case CXCursor_TypedefDecl:
    case CXCursor_TypeAliasDecl: return "type";
    case CXCursor_MacroDefinition: return "macro";
    case CXCursor_NotImplemented: return "keyword";
    default: return "name";
    }
}

} // namespace

std::vector<Completion> Session::completeAt(const std::string& content, std::size_t offset) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Completion> out;
    if (!unit_) {
        return out;
    }
    unsigned line = 1;
    unsigned column = 1;
    for (std::size_t i = 0; i < offset && i < content.size(); ++i) {
        if (content[i] == '\n') {
            ++line;
            column = 1;
        }
        else {
            ++column;
        }
    }
    CXUnsavedFile unsaved{path_.c_str(), content.data(), static_cast<unsigned long>(content.size())};
    CXCodeCompleteResults* results =
        clang_codeCompleteAt(unit_.get(), path_.c_str(), line, column, &unsaved, 1, clang_defaultCodeCompleteOptions());
    if (results == nullptr) {
        return out;
    }
    struct Ranked {
        unsigned priority = 0;
        Completion completion;
    };
    std::vector<Ranked> ranked;
    for (unsigned i = 0; i < results->NumResults; ++i) {
        const CXCompletionResult& result = results->Results[i];
        const CXCompletionString string = result.CompletionString;
        if (clang_getCompletionAvailability(string) == CXAvailability_NotAvailable ||
            clang_getCompletionAvailability(string) == CXAvailability_NotAccessible) {
            continue;
        }
        Completion completion;
        std::string type;
        std::string signature;
        const unsigned chunks = clang_getNumCompletionChunks(string);
        for (unsigned c = 0; c < chunks; ++c) {
            const CXCompletionChunkKind kind = clang_getCompletionChunkKind(string, c);
            const std::string text = toStdString(clang_getCompletionChunkText(string, c));
            if (kind == CXCompletionChunk_TypedText) {
                completion.name = text;
            }
            if (kind == CXCompletionChunk_ResultType) {
                type = text;
            }
            else if (kind == CXCompletionChunk_Comma) {
                signature += ", ";
            }
            else if (kind != CXCompletionChunk_Optional) {
                signature += text;   // name, parentheses, parameters, " const"
            }
        }
        if (completion.name.empty()) {
            continue;
        }
        completion.kind = completionKind(result.CursorKind);
        completion.detail = type.empty() ? signature : type + " " + signature;
        ranked.push_back({clang_getCompletionPriority(string), std::move(completion)});
    }
    clang_disposeCodeCompleteResults(results);
    std::stable_sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
        return a.priority != b.priority ? a.priority < b.priority : a.completion.name < b.completion.name;
    });
    std::set<std::pair<std::string, std::string>> seen;
    for (Ranked& entry : ranked) {
        if (seen.insert({entry.completion.name, entry.completion.detail}).second) {
            out.push_back(std::move(entry.completion));
        }
    }
    return out;
}

bool Session::holds(const std::string& content) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!unit_) {
        return false;
    }
    CXFile file = clang_getFile(unit_.get(), path_.c_str());
    std::size_t size = 0;
    const char* text = file != nullptr ? clang_getFileContents(unit_.get(), file, &size) : nullptr;
    return text != nullptr && std::string_view(text, size) == content;
}

bool Session::definitionAt(std::size_t offset, SymbolLocation& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!unit_) {
        return false;
    }
    const CXCursor referenced = referencedAt(unit_.get(), path_, offset);
    if (clang_Cursor_isNull(referenced)) {
        return false;
    }
    const CXCursor definition = clang_getCursorDefinition(referenced);
    SymbolLocation target;
    if (!locationOf(clang_Cursor_isNull(definition) ? referenced : definition, target)) {
        return false;
    }
    // Already on the definition's name: go to the first declaration instead, when that is somewhere else.
    if (target.offset <= offset && offset < target.offset + toStdString(clang_getCursorSpelling(referenced)).size() &&
        clang_File_isEqual(clang_getFile(unit_.get(), target.path.c_str()), clang_getFile(unit_.get(), path_.c_str()))) {
        SymbolLocation declaration;
        if (locationOf(clang_getCanonicalCursor(referenced), declaration) &&
            (declaration.path != target.path || declaration.offset != target.offset)) {
            target = declaration;
        }
    }
    out = target;
    return true;
}

std::vector<Occurrence> Session::findOccurrences(std::size_t offset) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Occurrence> result;
    if (!unit_) {
        return result;
    }
    const CXCursor referenced = renamableTargetAt(unit_.get(), path_, offset);
    if (clang_Cursor_isNull(referenced)) {
        return result;
    }

    CXFile mainFile = clang_getFile(unit_.get(), path_.c_str());
    std::size_t mainSize = 0;
    const char* mainText = mainFile != nullptr ? clang_getFileContents(unit_.get(), mainFile, &mainSize) : nullptr;
    OccurrenceContext context{ clang_getCanonicalCursor(referenced), &result, mainFile,
                               mainText != nullptr ? std::string_view(mainText, mainSize) : std::string_view() };
    CXCursor rootCursor = clang_getTranslationUnitCursor(unit_.get());
    clang_visitChildren(rootCursor, &visitForOccurrences, &context);

    std::sort(result.begin(), result.end(),
              [](const Occurrence& a, const Occurrence& b) { return a.offset < b.offset; });
    result.erase(std::unique(result.begin(), result.end(),
                             [](const Occurrence& a, const Occurrence& b) { return a.offset == b.offset; }),
                 result.end());
    return result;
}

namespace {

CXChildVisitResult visitForFunctions(CXCursor cursor, CXCursor /*parent*/, CXClientData clientData) {
    auto* out = static_cast<std::vector<FunctionExtent>*>(clientData);
    if (!clang_Location_isFromMainFile(clang_getCursorLocation(cursor))) {
        return CXChildVisit_Continue;
    }
    const CXCursorKind kind = clang_getCursorKind(cursor);
    if ((isFunctionLike(kind) || kind == CXCursor_ConversionFunction) && clang_isCursorDefinition(cursor)) {
        FunctionExtent extent;
        extent.name = toStdString(clang_getCursorSpelling(cursor));
        const CXCursor owner = clang_getCursorSemanticParent(cursor);
        if (isClassLike(clang_getCursorKind(owner))) {
            extent.name = toStdString(clang_getCursorSpelling(owner)) + "::" + extent.name;
        }
        unsigned start = 0;
        unsigned end = 0;
        const CXSourceRange range = clang_getCursorExtent(cursor);
        clang_getSpellingLocation(clang_getRangeStart(range), nullptr, nullptr, nullptr, &start);
        clang_getSpellingLocation(clang_getRangeEnd(range), nullptr, nullptr, nullptr, &end);
        if (end > start) {
            extent.start = start;
            extent.end = end;
            out->push_back(std::move(extent));
        }
        return CXChildVisit_Continue;   // what's inside belongs to this function
    }
    if (kind == CXCursor_Namespace || kind == CXCursor_LinkageSpec || kind == CXCursor_UnexposedDecl || isClassLike(kind)) {
        return CXChildVisit_Recurse;
    }
    return CXChildVisit_Continue;
}

} // namespace

std::vector<FunctionExtent> Session::functionDefinitions() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<FunctionExtent> result;
    if (!unit_) {
        return result;
    }
    clang_visitChildren(clang_getTranslationUnitCursor(unit_.get()), &visitForFunctions, &result);
    std::sort(result.begin(), result.end(), [](const FunctionExtent& a, const FunctionExtent& b) { return a.start < b.start; });
    return result;
}

bool Session::isLocalAt(std::size_t offset) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!unit_) {
        return false;
    }
    const CXCursor target = renamableTargetAt(unit_.get(), path_, offset);
    if (clang_Cursor_isNull(target)) {
        return false;
    }
    const CXCursorKind kind = clang_getCursorKind(target);
    if (kind != CXCursor_VarDecl && kind != CXCursor_ParmDecl) {
        return false;
    }
    const CXCursorKind parentKind = clang_getCursorKind(clang_getCursorSemanticParent(target));
    return isFunctionLike(parentKind) || parentKind == CXCursor_ConversionFunction;
}

ParseResult Parser::parseFile(const std::string& filePath,
                               const std::vector<std::string>& compileArgs) {
    // A thin wrapper: read the file ourselves and forward to parseBuffer, which stays the one
    // place that actually talks to libclang - keeps both entry points independently testable.
    std::ifstream stream(filePath, std::ios::binary);
    if (!stream) {
        ParseResult result;
        Diagnostic diagnostic;
        diagnostic.severity = Severity::Fatal;
        diagnostic.message = "failed to open file";
        diagnostic.location.file = filePath;
        log(Severity::Fatal, diagnostic.message + " [" + filePath + "]");
        result.diagnostics.push_back(std::move(diagnostic));
        return result;
    }

    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return parseBuffer(filePath, buffer.str(), compileArgs);
}


} // namespace cpptools
