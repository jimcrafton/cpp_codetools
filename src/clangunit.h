#pragma once

// Parsing a file into a kept translation unit and completing in it, shared by Session and CompletionSession. Internal,
// like clangutil.h.

#include "cpptools/parser.h"
#include "cpptools/projectindex.h"

#include <clang-c/Index.h>

#include <memory>
#include <string>
#include <vector>

namespace cpptools::detail {

using UniqueTranslationUnit = std::unique_ptr<CXTranslationUnitImpl, TranslationUnitDeleter>;

// What Session parses with (see the comment in clangunit.cpp).
unsigned sessionParseOptions();

CXUnsavedFile unsavedFileFor(const std::string& filePath, const std::string& content);

// The one place that calls libclang to parse, so that a file it crashed on is left alone (Quarantine): CXError_Crashed then,
// without a call; and so that it stays on this computer (LocalFiles). `call` names it in the log. `unsaved` as clang_parseTranslationUnit2(): a file not in it is read from disk.
CXErrorCode parseUnit(CXIndex index, const char* call, const std::string& path, const std::vector<std::string>& args,
                      const std::vector<CXUnsavedFile>& unsaved, unsigned options, CXTranslationUnit* unit);
// Parses the project index's files, one after another, without the bodies nobody reads: a file's own bodies are always
// parsed; a system header's (STL, Windows) never are, unless Clang needs them (constexpr, a deduced return type);
// another header's once in the session, if it has an include guard. One per thread, each with its own CXIndex: libclang fills in a CXIndex's
// resource path without a lock, and sharing one crashes.
class IndexSession {
public:
    IndexSession() = default;
    ~IndexSession();
    IndexSession(const IndexSession&) = delete;
    IndexSession& operator=(const IndexSession&) = delete;

    // As parseUnit(). In full: a file with unsaved text, and, a second time, one libclang stopped reporting on at a fatal error
    // (a missing #include), since a session can't keep going.
    CXErrorCode parse(const std::string& path, const std::vector<std::string>& args, const std::vector<CXUnsavedFile>& unsaved,
                      CXTranslationUnit* unit);

private:
    void disposeAction();

    ClangIndex index_;
    CXIndexAction action_ = nullptr;
};

// The same for a reparse. After anything but CXError_Success the unit can only be disposed.
CXErrorCode reparseUnit(CXTranslationUnit unit, const char* call, const std::string& path, const std::string& content,
                        const std::vector<std::string>& args);

// Parses from scratch; null (and *error set) when libclang gives nothing back.
UniqueTranslationUnit parseFresh(CXIndex index, const std::string& filePath, const std::string& content,
                                 const std::vector<std::string>& compileArgs, unsigned options, CXErrorCode* error,
                                 const char* call = "parse");

// Session::completeAt() and signaturesAt(), in a unit of `path` parsed with `args`; the unit is disposed when libclang
// crashes in it.
std::vector<Completion> completionsAt(UniqueTranslationUnit& unit, const std::string& path, const std::string& content,
                                      const std::vector<std::string>& args, std::size_t offset);
std::vector<Signature> signaturesAt(UniqueTranslationUnit& unit, const std::string& path, const std::string& content,
                                    const std::vector<std::string>& args, std::size_t offset);

// Session::usesOf(), found and classified as the project index does (projectindex.cpp).
std::vector<SymbolUse> usesIn(CXTranslationUnit unit, const std::string& path, const std::string& usr);
// A declaration's USR, a template's for one of its instances.
std::string usrOf(CXCursor declaration);

} // namespace cpptools::detail
