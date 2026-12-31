#include "cpptools/parser.h"
#include "cpptools/log.h"
#include "clangunit.h"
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

using detail::UniqueTranslationUnit;
using detail::collectDiagnostics;
using detail::parseFresh;
using detail::sessionParseOptions;
using detail::toSourceLocation;
using detail::toStdString;
using detail::unsavedFileFor;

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

// A parse that produced no translation unit, as a result.
ParseResult failedParse(const std::string& filePath, int errorCode) {
    ParseResult result;
    if (errorCode == CXError_Crashed) {
        result.stopped = true;   // said by the quarantine
        return result;
    }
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

} // namespace

Parser::Parser() = default;

ParseResult Parser::parseBuffer(const std::string& filePath, const std::string& content,
                                 const std::vector<std::string>& compileArgs) {
    CXErrorCode error = CXError_Success;
    UniqueTranslationUnit tu = parseFresh(index_.get(), filePath, content, compileArgs, sessionParseOptions(), &error);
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
    CXTranslationUnit raw = nullptr;
    const CXErrorCode error = detail::parseUnit(index_.get(), "check", filePath, compileArgs, unsaved, CXTranslationUnit_KeepGoing, &raw);
    if (error != CXError_Success || raw == nullptr) {
        std::vector<Diagnostic> failed = failedParse(filePath, static_cast<int>(error)).diagnostics;
        if (error == CXError_Crashed) {   // an empty list would say the code is fine
            Diagnostic crashed;
            crashed.severity = Severity::Fatal;
            crashed.message = "not checked: libclang crashed on this file";
            crashed.location.file = filePath;
            failed.push_back(std::move(crashed));
        }
        return failed;
    }
    UniqueTranslationUnit tu(raw);
    return collectDiagnostics(tu.get());
}

Session::Session() = default;

ParseResult Session::update(const std::string& filePath, const std::string& content,
                            const std::vector<std::string>& compileArgs) {
    std::lock_guard<std::mutex> lock(mutex_);

    std::vector<std::string> spelled = compileArgs;
    spelled.push_back("-fspell-checking");   // "did you mean" and its fix: libclang leaves it out unless asked
    if (unit_ && path_ == filePath && args_ == spelled) {
        const CXErrorCode error = detail::reparseUnit(unit_.get(), "reparse", filePath, content, spelled);
        if (error == CXError_Success) {
            ++reparses_;
            return readTranslationUnit(unit_.get());
        }
        unit_.reset();   // a failed reparse leaves the unit unusable: start over
    }

    unit_.reset();
    CXErrorCode error = CXError_Success;
    unit_ = parseFresh(index_.get(), filePath, content, spelled, sessionParseOptions(), &error);
    if (!unit_) {
        return failedParse(filePath, static_cast<int>(error));
    }
    path_ = filePath;
    args_ = std::move(spelled);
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

// "18 (0x12)"; a negative number's hex is its bits in `bytes` bytes.
std::string integerText(unsigned long long bits, bool isSigned, long long bytes) {
    const unsigned long long mask = bytes > 0 && bytes < 8 ? (1ull << (bytes * 8)) - 1 : ~0ull;
    char hex[32];
    std::snprintf(hex, sizeof(hex), " (0x%llX)", bits & mask);
    return (isSigned ? std::to_string(static_cast<long long>(bits)) : std::to_string(bits)) + hex;
}

bool isUnsignedKind(CXTypeKind kind) {
    return kind >= CXType_Bool && kind <= CXType_UInt128;
}

std::string enumeratorValue(CXCursor enumerator) {
    const CXType type = clang_getCanonicalType(clang_getEnumDeclIntegerType(clang_getCursorSemanticParent(enumerator)));
    const bool isSigned = !isUnsignedKind(type.kind);
    const unsigned long long bits = isSigned ? static_cast<unsigned long long>(clang_getEnumConstantDeclValue(enumerator))
                                             : clang_getEnumConstantDeclUnsignedValue(enumerator);
    return integerText(bits, isSigned, clang_Type_getSizeOf(type));
}

// Whether the declaration is in a template, where a value may depend on its parameters.
bool isInTemplate(CXCursor cursor) {
    for (; !clang_Cursor_isNull(cursor) && !clang_isInvalid(clang_getCursorKind(cursor)) && !clang_isTranslationUnit(clang_getCursorKind(cursor));
         cursor = clang_getCursorSemanticParent(cursor)) {
        const CXCursorKind kind = clang_getCursorKind(cursor);
        if (kind == CXCursor_ClassTemplate || kind == CXCursor_ClassTemplatePartialSpecialization || kind == CXCursor_FunctionTemplate) {
            return true;
        }
    }
    return false;
}

// The value of a const or constexpr variable; "" for one that isn't, or that only running the program can tell.
std::string constantValue(CXCursor variable) {
    const CXType type = clang_getCanonicalType(clang_getCursorType(variable));
    const long long bytes = clang_Type_getSizeOf(type);
    if (!clang_isConstQualifiedType(type) || bytes <= 0 || isInTemplate(variable)) {
        return std::string();
    }
    const std::unique_ptr<void, void (*)(CXEvalResult)> result(clang_Cursor_Evaluate(variable), [](CXEvalResult r) { clang_EvalResult_dispose(r); });
    if (result == nullptr) {
        return std::string();
    }
    switch (clang_EvalResult_getKind(result.get())) {
        case CXEval_Int: {
            const bool isUnsigned = clang_EvalResult_isUnsignedInt(result.get()) != 0;
            const unsigned long long bits = isUnsigned ? clang_EvalResult_getAsUnsigned(result.get())
                                                       : static_cast<unsigned long long>(clang_EvalResult_getAsLongLong(result.get()));
            if (type.kind == CXType_Bool) {
                return bits != 0 ? "true" : "false";
            }
            return bytes > 8 ? std::string() : integerText(bits, !isUnsigned, bytes);
        }
        case CXEval_Float: {
            char text[64];
            std::snprintf(text, sizeof(text), type.kind == CXType_Float ? "%.7g" : "%.15g", clang_EvalResult_getAsDouble(result.get()));
            return text;
        }
        default:
            return std::string();
    }
}

std::string bytesText(long long bytes) {
    return std::to_string(bytes) + (bytes == 1 ? " byte" : " bytes");
}

// What the compiler knows beyond the declaration: a type's size and alignment, a field's place, a constant's value.
// "" when it knows nothing (an incomplete type, one that depends on a template's parameters).
std::string factsOf(CXCursor cursor) {
    const CXType type = clang_getCursorType(cursor);
    const long long size = clang_Type_getSizeOf(type);
    switch (clang_getCursorKind(cursor)) {
        case CXCursor_ClassDecl:
        case CXCursor_StructDecl:
        case CXCursor_UnionDecl:
        case CXCursor_EnumDecl:
        case CXCursor_TypedefDecl:
        case CXCursor_TypeAliasDecl: {
            const long long align = clang_Type_getAlignOf(type);
            return size < 0 || align < 0 ? std::string() : "size " + bytesText(size) + ", alignment " + std::to_string(align);
        }
        case CXCursor_FieldDecl: {
            const long long offset = clang_Cursor_getOffsetOfField(cursor);   // in bits
            if (offset < 0) {
                return std::string();
            }
            std::string text = "offset " + bytesText(offset / 8);
            if (clang_Cursor_isBitField(cursor)) {
                const int width = clang_getFieldDeclBitWidth(cursor);
                return text + ", bit " + std::to_string(offset % 8) + (width < 0 ? "" : ", " + std::to_string(width) + (width == 1 ? " bit" : " bits") + " wide");
            }
            // For a reference libclang gives the size of what it refers to, not of the field.
            const CXTypeKind kind = clang_getCanonicalType(type).kind;
            return size < 0 || kind == CXType_LValueReference || kind == CXType_RValueReference ? text : text + ", size " + bytesText(size);
        }
        case CXCursor_VarDecl: {
            const std::string value = constantValue(cursor);
            return value.empty() ? value : "value " + value;
        }
        default:
            return std::string();
    }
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
            text = "enumerator " + qualified + " = " + enumeratorValue(cursor);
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
    const std::string facts = factsOf(cursor);
    if (!facts.empty()) {
        text += "\n" + facts;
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

std::vector<Completion> Session::completeAt(const std::string& content, std::size_t offset) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return unit_ ? detail::completionsAt(unit_, path_, content, args_, offset) : std::vector<Completion>();
}

std::vector<Signature> Session::signaturesAt(const std::string& content, std::size_t offset) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return unit_ ? detail::signaturesAt(unit_, path_, content, args_, offset) : std::vector<Signature>();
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

namespace {

// The file an #include names, by its line; "" when the text at `offset` isn't one's file name.
struct IncludeSearch {
    CXFile file = nullptr;     // the one the #include is written in
    unsigned line = 0;
    std::string name;          // as written, with forward slashes
    std::string exact;         // the file that line brought in
    std::string similar;       // one brought in elsewhere (an include guard leaves the second out) with that name
};

std::string includedAt(CXTranslationUnit unit, const std::string& path, std::size_t offset) {
    IncludeSearch search;
    search.file = clang_getFile(unit, path.c_str());
    std::size_t size = 0;
    const char* contents = search.file != nullptr ? clang_getFileContents(unit, search.file, &size) : nullptr;
    const std::string_view text(contents != nullptr ? contents : "", contents != nullptr ? size : 0);
    if (offset >= text.size()) {
        return std::string();
    }
    const std::size_t before = offset == 0 ? std::string_view::npos : text.rfind('\n', offset - 1);
    const std::size_t start = before == std::string_view::npos ? 0 : before + 1;
    const std::size_t end = text.find('\n', offset);
    const std::string_view line = text.substr(start, end == std::string_view::npos ? end : end - start);
    std::size_t at = line.find_first_not_of(" \t");
    if (at == std::string_view::npos || line[at] != '#') {
        return std::string();
    }
    at = line.find_first_not_of(" \t", at + 1);
    if (at == std::string_view::npos || line.substr(at, 7) != "include") {
        return std::string();
    }
    const std::size_t open = line.find_first_of("\"<", at);
    const std::size_t close = open == std::string_view::npos ? open : line.find(line[open] == '<' ? '>' : '"', open + 1);
    if (close == std::string_view::npos || offset - start < open || offset - start > close) {
        return std::string();
    }
    search.name = std::string(line.substr(open + 1, close - open - 1));
    std::replace(search.name.begin(), search.name.end(), '\\', '/');
    clang_getSpellingLocation(clang_getLocationForOffset(unit, search.file, static_cast<unsigned>(offset)), nullptr, &search.line, nullptr, nullptr);
    clang_getInclusions(unit, [](CXFile included, CXSourceLocation* stack, unsigned depth, CXClientData data) {
        auto* wanted = static_cast<IncludeSearch*>(data);
        if (depth == 0) {
            return;   // the file itself
        }
        CXFile from = nullptr;
        unsigned line = 0;
        clang_getSpellingLocation(stack[0], &from, &line, nullptr, nullptr);
        const std::string file = toStdString(clang_getFileName(included));
        std::string slashed = file;
        std::replace(slashed.begin(), slashed.end(), '\\', '/');
        if (line == wanted->line && from != nullptr && clang_File_isEqual(from, wanted->file) != 0) {
            wanted->exact = file;
        }
        else if (wanted->similar.empty() && slashed.size() > wanted->name.size() &&
                 slashed.compare(slashed.size() - wanted->name.size(), std::string::npos, wanted->name) == 0 &&
                 slashed[slashed.size() - wanted->name.size() - 1] == '/') {
            wanted->similar = file;
        }
    }, &search);
    return search.exact.empty() ? search.similar : search.exact;
}

}  // namespace

bool Session::definitionAt(std::size_t offset, SymbolLocation& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!unit_) {
        return false;
    }
    if (const std::string included = includedAt(unit_.get(), path_, offset); !included.empty()) {
        out = SymbolLocation();
        out.path = included;
        out.line = 1;
        out.column = 1;
        return true;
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

namespace {

bool isWordChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || static_cast<unsigned char>(c) >= 0x80;
}

// The identifier around `offset`: where it starts, and its text ("" when there is none).
std::string wordAt(std::string_view text, std::size_t offset, std::size_t& start) {
    start = offset;
    if (offset >= text.size() || !isWordChar(text[offset])) {
        return std::string();
    }
    while (start > 0 && isWordChar(text[start - 1])) {
        --start;
    }
    std::size_t end = offset;
    while (end < text.size() && isWordChar(text[end])) {
        ++end;
    }
    return std::isdigit(static_cast<unsigned char>(text[start])) != 0 ? std::string() : std::string(text.substr(start, end - start));
}

// Every method `method` overrides, at any distance, each once.
void addOverridden(CXCursor method, std::vector<SymbolAt::Overridden>& out) {
    CXCursor* list = nullptr;
    unsigned count = 0;
    clang_getOverriddenCursors(method, &list, &count);
    const std::vector<CXCursor> found(list, list + count);
    clang_disposeOverriddenCursors(list);
    for (const CXCursor& base : found) {
        const std::string usr = detail::usrOf(base);
        if (std::any_of(out.begin(), out.end(), [&usr](const SymbolAt::Overridden& known) { return known.usr == usr; })) {
            continue;
        }
        SymbolAt::Overridden entry;
        entry.usr = usr;
        entry.name = scopePrefixOf(base) + toStdString(clang_getCursorSpelling(base));
        locationOf(base, entry.location);
        out.push_back(std::move(entry));
        addOverridden(base, out);
    }
}

bool isWithinFunction(CXCursor cursor) {
    for (CXCursor parent = clang_getCursorSemanticParent(cursor);
         !clang_Cursor_isNull(parent) && clang_isInvalid(clang_getCursorKind(parent)) == 0 &&
         clang_getCursorKind(parent) != CXCursor_TranslationUnit;
         parent = clang_getCursorSemanticParent(parent)) {
        if (isInFunction(parent) || isFunctionLike(clang_getCursorKind(parent)) || clang_getCursorKind(parent) == CXCursor_ConversionFunction) {
            return true;
        }
    }
    return false;
}

struct MacroSearch {
    CXTranslationUnit unit;
    std::string name;
    bool found = false;
};

// Whether the text has a `#define name`.
bool defines(std::string_view text, const std::string& name) {
    for (std::size_t at = text.find("define"); at != std::string_view::npos; at = text.find("define", at + 6)) {
        std::size_t before = at;
        while (before > 0 && (text[before - 1] == ' ' || text[before - 1] == '\t')) {
            --before;
        }
        std::size_t after = at + 6;
        if (before == 0 || text[before - 1] != '#' || after >= text.size() || (text[after] != ' ' && text[after] != '\t')) {
            continue;
        }
        while (after < text.size() && (text[after] == ' ' || text[after] == '\t')) {
            ++after;
        }
        if (text.compare(after, name.size(), name) == 0 && (after + name.size() >= text.size() || !isWordChar(text[after + name.size()]))) {
            return true;
        }
    }
    return false;
}

} // namespace

bool Session::symbolAt(std::size_t offset, SymbolAt& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!unit_) {
        return false;
    }
    CXCursor symbol = referencedAt(unit_.get(), path_, offset);
    if (!clang_Cursor_isNull(symbol) && clang_getCursorKind(symbol) == CXCursor_OverloadedDeclRef) {
        symbol = clang_getNumOverloadedDecls(symbol) > 0 ? clang_getOverloadedDecl(symbol, 0) : clang_getNullCursor();
    }
    if (clang_Cursor_isNull(symbol)) {
        return false;
    }
    out = SymbolAt();
    CXCursorKind kind = clang_getCursorKind(symbol);
    if (kind == CXCursor_Constructor || kind == CXCursor_Destructor) {
        symbol = clang_getCursorSemanticParent(symbol);
        kind = clang_getCursorKind(symbol);
    }
    out.usr = detail::usrOf(symbol);
    out.name = toStdString(clang_getCursorSpelling(symbol));
    if (out.usr.empty() || out.name.empty()) {
        return false;
    }
    CXFile file = clang_getFile(unit_.get(), path_.c_str());
    std::size_t size = 0;
    const char* text = clang_getFileContents(unit_.get(), file, &size);
    const std::string word = text != nullptr ? wordAt(std::string_view(text, size), offset, out.nameOffset) : std::string();
    const bool anOperator = kind == CXCursor_ConversionFunction || (isFunctionLike(kind) && out.name.compare(0, 8, "operator") == 0 &&
                                                                   (out.name.size() == 8 || !isWordChar(out.name[8])));
    if (!anOperator && word != out.name) {
        // `~Shape`, asked about at its '~'.
        if (text != nullptr && offset < size && text[offset] == '~' && wordAt(std::string_view(text, size), offset + 1, out.nameOffset) == out.name) {
            out.nameOffset = offset + 1;
        } else {
            return false;   // what a macro stands for, or `auto`
        }
    }
    out.canRename = !anOperator && (isRenamableCursorKind(kind) || kind == CXCursor_FunctionTemplate ||
                                    kind == CXCursor_ClassTemplatePartialSpecialization || kind == CXCursor_TypeAliasTemplateDecl);
    out.description = describe(symbol);
    out.isClass = isClassLike(kind);
    out.local = kind == CXCursor_ParmDecl || kind == CXCursor_TemplateTypeParameter || kind == CXCursor_NonTypeTemplateParameter ||
                kind == CXCursor_TemplateTemplateParameter || isWithinFunction(symbol) || isInFunction(symbol);
    const CXCursor definition = clang_getCursorDefinition(symbol);
    for (const CXCursor& declaration : { clang_getCanonicalCursor(symbol), clang_Cursor_isNull(definition) ? symbol : definition }) {
        SymbolLocation at;
        if (locationOf(declaration, at) && (out.declarations.empty() || out.declarations.front().path != at.path ||
                                            out.declarations.front().offset != at.offset)) {
            out.declarations.push_back(at);
        }
    }
    if (kind == CXCursor_CXXMethod) {
        addOverridden(symbol, out.overrides);
    }
    return true;
}

std::vector<SymbolUse> Session::usesOf(const std::string& usr) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return unit_ ? detail::usesIn(unit_.get(), path_, usr) : std::vector<SymbolUse>();
}

std::string Session::macroAt(std::size_t offset) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!unit_) {
        return std::string();
    }
    CXFile file = clang_getFile(unit_.get(), path_.c_str());
    std::size_t size = 0;
    const char* text = file != nullptr ? clang_getFileContents(unit_.get(), file, &size) : nullptr;
    std::size_t start = 0;
    MacroSearch search{ unit_.get(), text != nullptr ? wordAt(std::string_view(text, size), offset, start) : std::string() };
    if (search.name.empty()) {
        return std::string();
    }
    // The file itself is among them. (The unit has no preprocessing record: the texts are looked through.)
    clang_getInclusions(unit_.get(), [](CXFile included, CXSourceLocation*, unsigned, CXClientData data) {
        auto* wanted = static_cast<MacroSearch*>(data);
        std::size_t length = 0;
        const char* contents = wanted->found ? nullptr : clang_getFileContents(wanted->unit, included, &length);
        wanted->found = wanted->found || (contents != nullptr && defines(std::string_view(contents, length), wanted->name));
    }, &search);
    return search.found ? search.name : std::string();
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

namespace {

struct FoundLoop {
    LoopExtent extent;
    unsigned start = 0;
    unsigned end = 0;
};

struct LoopSearch {
    CXFile file;
    std::vector<FoundLoop> found;
};

const char* loopKind(CXCursorKind kind) {
    switch (kind) {
        case CXCursor_ForStmt: return "for";
        case CXCursor_CXXForRangeStmt: return "range-for";
        case CXCursor_WhileStmt: return "while";
        case CXCursor_DoStmt: return "do";
        default: return nullptr;
    }
}

CXChildVisitResult visitForLoops(CXCursor cursor, CXCursor parent, CXClientData data) {
    auto* search = static_cast<LoopSearch*>(data);
    if (clang_getCursorKind(parent) == CXCursor_TranslationUnit && !clang_Location_isFromMainFile(clang_getCursorLocation(cursor))) {
        return CXChildVisit_Continue;   // all of a header's
    }
    const char* kind = loopKind(clang_getCursorKind(cursor));
    if (kind != nullptr) {
        const CXSourceRange range = clang_getCursorExtent(cursor);
        CXFile startFile = nullptr;
        CXFile endFile = nullptr;
        unsigned line = 0;
        unsigned endLine = 0;
        FoundLoop loop;
        clang_getExpansionLocation(clang_getRangeStart(range), &startFile, &line, nullptr, &loop.start);
        clang_getExpansionLocation(clang_getRangeEnd(range), &endFile, &endLine, nullptr, &loop.end);
        if (startFile != nullptr && endFile != nullptr && clang_File_isEqual(startFile, search->file) && clang_File_isEqual(endFile, search->file)) {
            loop.extent.kind = kind;
            loop.extent.line = line;
            loop.extent.endLine = endLine;
            search->found.push_back(std::move(loop));
        }
    }
    return CXChildVisit_Recurse;
}

} // namespace

std::vector<LoopExtent> Session::loops() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<LoopExtent> result;
    if (!unit_) {
        return result;
    }
    LoopSearch search{ clang_getFile(unit_.get(), path_.c_str()), {} };
    if (search.file == nullptr) {
        return result;
    }
    clang_visitChildren(clang_getTranslationUnitCursor(unit_.get()), &visitForLoops, &search);
    std::stable_sort(search.found.begin(), search.found.end(),
                     [](const FoundLoop& a, const FoundLoop& b) { return a.start != b.start ? a.start < b.start : a.end > b.end; });
    std::vector<unsigned> open;   // the ends of the loops around
    unsigned lastStart = 0;
    unsigned lastEnd = 0;
    for (FoundLoop& loop : search.found) {
        if (loop.start == lastStart && loop.end == lastEnd) {
            continue;   // several from one macro
        }
        lastStart = loop.start;
        lastEnd = loop.end;
        while (!open.empty() && open.back() <= loop.start) {
            open.pop_back();
        }
        open.push_back(loop.end);
        loop.extent.depth = open.size();
        result.push_back(std::move(loop.extent));
    }
    return result;
}

namespace {

const char* outlineKind(CXCursorKind kind) {
    switch (kind) {
        case CXCursor_Namespace: return "namespace";
        case CXCursor_ClassDecl:
        case CXCursor_ClassTemplate:
        case CXCursor_ClassTemplatePartialSpecialization: return "class";
        case CXCursor_StructDecl:
        case CXCursor_UnionDecl: return "struct";
        case CXCursor_EnumDecl: return "enum";
        case CXCursor_EnumConstantDecl: return "member";
        case CXCursor_FunctionDecl:
        case CXCursor_FunctionTemplate: return "function";
        case CXCursor_CXXMethod:
        case CXCursor_ConversionFunction: return "method";
        case CXCursor_Constructor:
        case CXCursor_Destructor: return "constructor";
        case CXCursor_FieldDecl: return "field";
        case CXCursor_VarDecl: return "variable";
        case CXCursor_TypedefDecl:
        case CXCursor_TypeAliasDecl:
        case CXCursor_TypeAliasTemplateDecl: return "type";
        default: return nullptr;
    }
}

bool isOutlineScope(const std::string& kind) {
    return kind == "namespace" || kind == "class" || kind == "struct" || kind == "enum";
}

CXChildVisitResult visitForOutline(CXCursor cursor, CXCursor /*parent*/, CXClientData data) {
    if (clang_Location_isFromMainFile(clang_getCursorLocation(cursor)) == 0) {
        return CXChildVisit_Continue;
    }
    const CXCursorKind cursorKind = clang_getCursorKind(cursor);
    const char* kindName = outlineKind(cursorKind);
    if (kindName == nullptr) {
        return cursorKind == CXCursor_LinkageSpec ? CXChildVisit_Recurse : CXChildVisit_Continue;
    }
    OutlineSymbol symbol;
    symbol.kind = kindName;
    symbol.name = toStdString(clang_getCursorSpelling(cursor));
    CXCursor scope = clang_getCursorSemanticParent(cursor);   // of a member defined outside its class: the class
    while (!clang_Cursor_isNull(scope)) {
        const char* scopeKind = outlineKind(clang_getCursorKind(scope));
        if (scopeKind == nullptr || !isOutlineScope(scopeKind)) {
            break;
        }
        const std::string name = toStdString(clang_getCursorSpelling(scope));
        if (!name.empty() && clang_Cursor_isAnonymous(scope) == 0) {
            symbol.container = symbol.container.empty() ? name : name + "::" + symbol.container;
        }
        scope = clang_getCursorSemanticParent(scope);
    }
    const bool named = !symbol.name.empty() && clang_Cursor_isAnonymous(cursor) == 0;
    if (named) {
        unsigned line = 0;
        unsigned column = 0;
        clang_getExpansionLocation(clang_getCursorLocation(cursor), nullptr, &line, &column, nullptr);
        symbol.line = line;
        symbol.column = column;
    }
    const bool inside = isOutlineScope(symbol.kind);
    if (named) {
        static_cast<std::vector<OutlineSymbol>*>(data)->push_back(std::move(symbol));
    }
    return inside ? CXChildVisit_Recurse : CXChildVisit_Continue;
}

} // namespace

std::vector<OutlineSymbol> Session::outline() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<OutlineSymbol> result;
    if (unit_) {
        clang_visitChildren(clang_getTranslationUnitCursor(unit_.get()), &visitForOutline, &result);
    }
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
