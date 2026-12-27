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

// Parses from scratch; null (and *error set) when libclang gives nothing back.
UniqueTranslationUnit parseFresh(CXIndex index, const std::string& filePath, const std::string& content,
                                 const std::vector<std::string>& compileArgs, unsigned options, CXErrorCode* error);

// Session::completeAt() and signaturesAt(), in any unit of `path`.
std::vector<Completion> completionsAt(CXTranslationUnit unit, const std::string& path, const std::string& content, std::size_t offset);
std::vector<Signature> signaturesAt(CXTranslationUnit unit, const std::string& path, const std::string& content, std::size_t offset);

// Session::usesOf(), found and classified as the project index does (projectindex.cpp).
std::vector<SymbolUse> usesIn(CXTranslationUnit unit, const std::string& path, const std::string& usr);
// A declaration's USR, a template's for one of its instances.
std::string usrOf(CXCursor declaration);

} // namespace cpptools::detail
