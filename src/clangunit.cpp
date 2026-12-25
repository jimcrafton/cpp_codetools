#include "clangunit.h"
#include "clangutil.h"

#include <algorithm>
#include <functional>
#include <numeric>
#include <set>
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

UniqueTranslationUnit parseFresh(CXIndex index, const std::string& filePath, const std::string& content,
                                 const std::vector<std::string>& compileArgs, unsigned options, CXErrorCode* error) {
    CXUnsavedFile unsavedFile = unsavedFileFor(filePath, content);
    std::vector<const char*> args;
    args.reserve(compileArgs.size());
    for (const std::string& arg : compileArgs) {
        args.push_back(arg.c_str());
    }
    CXTranslationUnit rawTu = nullptr;
    *error = clang_parseTranslationUnit2(index, filePath.c_str(), args.data(), static_cast<int>(args.size()),
                                         &unsavedFile, 1, options, &rawTu);
    if (*error != CXError_Success || !rawTu) {
        return nullptr;
    }
    return UniqueTranslationUnit(rawTu);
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
UniqueResults codeCompleteAt(CXTranslationUnit unit, const std::string& path, const std::string& content, std::size_t offset) {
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
    return UniqueResults(clang_codeCompleteAt(unit, path.c_str(), line, column, &unsaved, 1, clang_defaultCodeCompleteOptions()));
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

std::vector<Signature> signaturesAt(CXTranslationUnit unit, const std::string& path, const std::string& content, std::size_t offset) {
    std::vector<Signature> out;
    const UniqueResults results = codeCompleteAt(unit, path, content, offset);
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

std::vector<Completion> completionsAt(CXTranslationUnit unit, const std::string& path, const std::string& content, std::size_t offset) {
    std::vector<Completion> out;
    const UniqueResults results = codeCompleteAt(unit, path, content, offset);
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
