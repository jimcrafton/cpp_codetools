#include "clangunit.h"
#include "clangutil.h"
#include "cpptools/localfiles.h"
#include "cpptools/log.h"
#include "cpptools/quarantine.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <numeric>
#include <set>
#include <sstream>
#include <unordered_set>
#include <utility>

namespace cpptools::detail {

// Editing options (which include the precompiled preamble a reparse reuses). KeepGoing: carry on after
// a fatal error (a missing #include is one), like an IDE - or every diagnostic after the first missing
// header would be lost.
unsigned sessionParseOptions() {
    // Not clang_defaultEditingTranslationUnitOptions(): that includes CacheCompletionResults, which
    // rebuilds a code-completion cache over every top-level declaration - all of <vector>, <string>, ...
    // - on every reparse; completion has a unit of its own with it (CompletionSession). The preamble (the
    // includes at the top) is precompiled on the first parse and reused by every reparse, with the bodies of
    // the functions in it skipped (nobody looks at those).
    return CXTranslationUnit_PrecompiledPreamble | CXTranslationUnit_CreatePreambleOnFirstParse |
           CXTranslationUnit_SkipFunctionBodies | CXTranslationUnit_LimitSkipFunctionBodiesToPreamble |
           CXTranslationUnit_KeepGoing;
}

CXUnsavedFile unsavedFileFor(const std::string& filePath, const std::string& content) {
    CXUnsavedFile unsavedFile;
    unsavedFile.Filename = filePath.c_str();
    unsavedFile.Contents = content.c_str();
    unsavedFile.Length = static_cast<unsigned long>(content.size());
    return unsavedFile;
}

namespace {

// What the parse of `path` will read: its unsaved text, else the file's.
std::string textOf(const std::string& path, const std::vector<CXUnsavedFile>& unsaved) {
    for (const CXUnsavedFile& file : unsaved) {
        if (path == file.Filename) {
            return std::string(file.Contents, file.Length);
        }
    }
    std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// What libclang's parse calls take.
struct ParseInput {
    const char* path;
    const std::vector<const char*>& args;
    std::vector<CXUnsavedFile>& unsaved;

    int argCount() const { return static_cast<int>(args.size()); }
    CXUnsavedFile* files() const { return unsaved.empty() ? nullptr : unsaved.data(); }
    unsigned fileCount() const { return static_cast<unsigned>(unsaved.size()); }
};

CXErrorCode parseWhole(CXIndex index, const ParseInput& input, unsigned options, CXTranslationUnit* unit) {
    return clang_parseTranslationUnit2(index, input.path, input.args.data(), input.argCount(), input.files(), input.fileCount(),
                                       options, unit);
}

// Makes `parse` (a CXErrorCode(const ParseInput&)) between the checks every parse needs: see parseUnit().
template <typename Parse>
CXErrorCode guardedParse(const char* call, const std::string& path, const std::vector<std::string>& args,
                         const std::vector<CXUnsavedFile>& unsaved, CXTranslationUnit* unit, const Parse& parse) {
    *unit = nullptr;
    Quarantine& quarantine = Quarantine::instance();
    if (quarantine.knows(path) && quarantine.holds(path, textOf(path, unsaved), args, !unsaved.empty())) {
        return CXError_Crashed;
    }
    std::vector<std::string> guarded;
    try {
        guarded = LocalFiles::instance().guard(path, args);
    }
    catch (const std::exception& e) {
        log(Severity::Error, std::string("Not parsed: ") + path + ": " + e.what());
        return CXError_Failure;
    }
    std::vector<const char*> argv;
    argv.reserve(guarded.size());
    for (const std::string& arg : guarded) {
        argv.push_back(arg.c_str());
    }
    std::vector<CXUnsavedFile> files = unsaved;
    const CXErrorCode error = quarantine.testFault(call, path, unsaved.empty() ? std::string() : textOf(path, unsaved))
        ? CXError_Crashed
        : parse(ParseInput{path.c_str(), argv, files});
    if (error == CXError_Crashed) {
        quarantine.add(call, path, textOf(path, unsaved), args);
    }
    else if (error == CXError_Success) {
        quarantine.parsed(path);
    }
    return error;
}

// A fatal error, after which a session reports nothing more.
bool hasFatalError(CXTranslationUnit unit) {
    const unsigned count = clang_getNumDiagnostics(unit);
    for (unsigned i = 0; i < count; ++i) {
        CXDiagnostic diagnostic = clang_getDiagnostic(unit, i);
        const bool fatal = clang_getDiagnosticSeverity(diagnostic) == CXDiagnostic_Fatal;
        clang_disposeDiagnostic(diagnostic);
        if (fatal) {
            return true;
        }
    }
    return false;
}

} // namespace

CXErrorCode parseUnit(CXIndex index, const char* call, const std::string& path, const std::vector<std::string>& args,
                      const std::vector<CXUnsavedFile>& unsaved, unsigned options, CXTranslationUnit* unit) {
    return guardedParse(call, path, args, unsaved, unit,
                        [&](const ParseInput& input) { return parseWhole(index, input, options, unit); });
}

IndexSession::~IndexSession() {
    disposeAction();
}

void IndexSession::disposeAction() {
    if (action_ != nullptr) {
        clang_IndexAction_dispose(action_);
        action_ = nullptr;
    }
}

CXErrorCode IndexSession::parse(const std::string& path, const std::vector<std::string>& args,
                                const std::vector<CXUnsavedFile>& unsaved, CXTranslationUnit* unit) {
    return guardedParse("index", path, args, unsaved, unit, [&](const ParseInput& given) {
        // For MSVC Clang leaves a template's body unread until something uses the template: in a header read on its own,
        // nothing does. First, so that the file's own flags win.
        std::vector<const char*> flags{"-fno-delayed-template-parsing"};
        flags.insert(flags.end(), given.args.begin(), given.args.end());
        const ParseInput input{given.path, flags, given.unsaved};
        if (input.fileCount() != 0) {
            // clang_indexSourceFile() frees its copy of an unsaved text before it returns the unit that reads it.
            return parseWhole(index_.get(), input, CXTranslationUnit_KeepGoing, unit);
        }
        if (action_ == nullptr) {
            action_ = clang_IndexAction_create(index_.get());
        }
        // Without the implicit instantiations libclang stops before the end of the file: no errors from inside templates.
        constexpr unsigned kOptions = CXIndexOpt_SkipParsedBodiesInSession | CXIndexOpt_IndexImplicitTemplateInstantiations;
        IndexerCallbacks none{};   // only the unit is wanted
        const int error = clang_indexSourceFile(action_, nullptr, &none, sizeof none, kOptions, input.path, input.args.data(),
                                                input.argCount(), input.files(), input.fileCount(), unit, CXTranslationUnit_KeepGoing);
        if (error == 0 && *unit != nullptr && !hasFatalError(*unit)) {
            return CXError_Success;
        }
        if (error != 0) {
            disposeAction();   // it may have crashed, which this call reports as any failure; the parse below says which
        }
        else if (*unit != nullptr) {
            clang_disposeTranslationUnit(*unit);
        }
        *unit = nullptr;
        return parseWhole(index_.get(), input, CXTranslationUnit_KeepGoing, unit);
    });
}

CXErrorCode reparseUnit(CXTranslationUnit unit, const char* call, const std::string& path, const std::string& content,
                        const std::vector<std::string>& args) {
    Quarantine& quarantine = Quarantine::instance();
    if (quarantine.holds(path, content, args)) {
        return CXError_Crashed;
    }
    CXUnsavedFile unsaved = unsavedFileFor(path, content);
    const int error = quarantine.testFault(call, path, content) ? CXError_Crashed
                                                                : clang_reparseTranslationUnit(unit, 1, &unsaved, clang_defaultReparseOptions(unit));
    if (error == CXError_Crashed) {
        quarantine.add(call, path, content, args);
    }
    else if (error == 0) {
        quarantine.parsed(path);
    }
    return static_cast<CXErrorCode>(error);
}

UniqueTranslationUnit parseFresh(CXIndex index, const std::string& filePath, const std::string& content,
                                 const std::vector<std::string>& compileArgs, unsigned options, CXErrorCode* error, const char* call) {
    CXTranslationUnit unit = nullptr;
    *error = parseUnit(index, call, filePath, compileArgs, {unsavedFileFor(filePath, content)}, options, &unit);
    return UniqueTranslationUnit(*error == CXError_Success ? unit : nullptr);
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

struct ResultsDeleter {
    void operator()(CXCodeCompleteResults* results) const { clang_disposeCodeCompleteResults(results); }
};
using UniqueResults = std::unique_ptr<CXCodeCompleteResults, ResultsDeleter>;

// clang_codeCompleteAt() at a byte offset of `content`; null when it gives nothing.
UniqueResults codeCompleteAt(UniqueTranslationUnit& unit, const std::string& path, const std::string& content,
                             const std::vector<std::string>& args, std::size_t offset) {
    if (Quarantine::instance().holds(path, content, args)) {
        return nullptr;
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
    CXUnsavedFile unsaved = unsavedFileFor(path, content);
    UniqueResults results(Quarantine::instance().testFault("completion", path, content)
        ? nullptr : clang_codeCompleteAt(unit.get(), path.c_str(), line, column, &unsaved, 1, clang_defaultCodeCompleteOptions()));
    if (results == nullptr) {
        Quarantine::instance().add("completion", path, content, args);   // for a usable unit libclang gives none only after a crash
        unit.reset();
    }
    return results;
}

// Adds an overload's chunks to its text. Parameters with a default value are nested in Optional chunks.
void appendSignature(CXCompletionString string, Signature& signature) {
    const unsigned chunks = clang_getNumCompletionChunks(string);
    for (unsigned c = 0; c < chunks; ++c) {
        const CXCompletionChunkKind kind = clang_getCompletionChunkKind(string, c);
        if (kind == CXCompletionChunk_Optional) {
            appendSignature(clang_getCompletionChunkCompletionString(string, c), signature);
            continue;
        }
        const std::string text = toStdString(clang_getCompletionChunkText(string, c));
        if (kind == CXCompletionChunk_CurrentParameter) {
            signature.parameterStart = signature.text.size();
            signature.parameterLength = text.size();
        }
        signature.text += kind == CXCompletionChunk_Comma ? ", " : text;
        if (kind == CXCompletionChunk_ResultType) {
            signature.text += " ";
        }
    }
}

} // namespace

std::vector<Signature> signaturesAt(UniqueTranslationUnit& unit, const std::string& path, const std::string& content,
                                    const std::vector<std::string>& args, std::size_t offset) {
    std::vector<Signature> out;
    const UniqueResults results = codeCompleteAt(unit, path, content, args, offset);
    if (!results) {
        return out;
    }
    std::set<std::string> seen;
    for (unsigned i = 0; i < results->NumResults; ++i) {
        const CXCompletionResult& result = results->Results[i];
        if (result.CursorKind != CXCursor_OverloadCandidate) {
            continue;
        }
        Signature signature;
        appendSignature(result.CompletionString, signature);
        if (seen.insert(signature.text).second) {
            out.push_back(std::move(signature));
        }
    }
    return out;
}

std::vector<Completion> completionsAt(UniqueTranslationUnit& unit, const std::string& path, const std::string& content,
                                      const std::vector<std::string>& args, std::size_t offset) {
    std::vector<Completion> out;
    const UniqueResults results = codeCompleteAt(unit, path, content, args, offset);
    if (!results) {
        return out;
    }
    // A large file has 60,000 results, so this avoids copies: strings are built once, in place, and only indices are sorted.
    std::vector<Completion> found;
    std::vector<unsigned> priorities;
    found.reserve(results->NumResults);
    priorities.reserve(results->NumResults);
    std::string type;
    for (unsigned i = 0; i < results->NumResults; ++i) {
        const CXCompletionResult& result = results->Results[i];
        const CXCompletionString string = result.CompletionString;
        const CXAvailabilityKind availability = clang_getCompletionAvailability(string);
        if (availability == CXAvailability_NotAvailable || availability == CXAvailability_NotAccessible) {
            continue;
        }
        Completion completion;
        type.clear();
        std::string& signature = completion.detail;
        const unsigned chunks = clang_getNumCompletionChunks(string);
        for (unsigned c = 0; c < chunks; ++c) {
            const CXCompletionChunkKind kind = clang_getCompletionChunkKind(string, c);
            if (kind == CXCompletionChunk_Comma) {
                signature += ", ";
                continue;
            }
            if (kind == CXCompletionChunk_Optional) {
                continue;
            }
            const CXString text = clang_getCompletionChunkText(string, c);
            const char* chars = clang_getCString(text);
            if (chars != nullptr) {
                if (kind == CXCompletionChunk_ResultType) {
                    type = chars;
                }
                else {
                    if (kind == CXCompletionChunk_TypedText) {
                        completion.name = chars;
                    }
                    signature += chars;   // name, parentheses, parameters, " const"
                }
            }
            clang_disposeString(text);
        }
        if (completion.name.empty()) {
            continue;
        }
        if (!type.empty()) {
            type += ' ';
            signature.insert(0, type);
        }
        completion.kind = completionKind(result.CursorKind);
        found.push_back(std::move(completion));
        priorities.push_back(clang_getCompletionPriority(string));
    }

    // Best first, each name and detail once.
    std::vector<std::size_t> order(found.size());
    std::iota(order.begin(), order.end(), std::size_t(0));
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (priorities[a] != priorities[b]) {
            return priorities[a] < priorities[b];
        }
        const int names = found[a].name.compare(found[b].name);
        return names != 0 ? names < 0 : a < b;
    });
    const auto hash = [&](std::size_t i) {
        return std::hash<std::string>()(found[i].name) * 31 + std::hash<std::string>()(found[i].detail);
    };
    const auto same = [&](std::size_t a, std::size_t b) {
        return found[a].name == found[b].name && found[a].detail == found[b].detail;
    };
    std::unordered_set<std::size_t, decltype(hash), decltype(same)> seen(found.size() * 2, hash, same);
    std::vector<std::size_t> kept;
    kept.reserve(order.size());
    for (std::size_t i : order) {
        if (seen.insert(i).second) {
            kept.push_back(i);
        }
    }
    out.reserve(kept.size());
    for (std::size_t i : kept) {
        out.push_back(std::move(found[i]));   // after the last look at it through `seen`
    }
    return out;
}

} // namespace cpptools::detail
