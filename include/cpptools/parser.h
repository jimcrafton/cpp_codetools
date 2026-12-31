#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "cpptools/diagnostic.h"
#include "cpptools/semantictokens.h"
#include "cpptools/symbol.h"

// Opaque libclang handle - avoids pulling <clang-c/Index.h> into every consumer of this header.
// Must match clang-c/Index.h's own typedef exactly (a bare `void*` alias, not a pointer to a
// named struct) or the two definitions conflict once a .cpp includes both headers.
typedef void* CXIndex;
// ...and the translation unit's (clang-c/Index.h: `typedef struct CXTranslationUnitImpl *CXTranslationUnit;`).
struct CXTranslationUnitImpl;

namespace cpptools {

// Disposes a libclang translation unit (defined in parser.cpp, where clang-c is included).
struct TranslationUnitDeleter {
    void operator()(CXTranslationUnitImpl* tu) const;
};

// A buffer standing in for a file (its unsaved text).
struct UnsavedFile {
    std::string path;
    std::string text;
};

struct ParseResult {
    std::vector<Symbol> symbols;
    std::vector<Diagnostic> diagnostics;
    bool stopped = false;   // libclang crashed on this text, now or before (Quarantine): there is nothing else here
};

// A byte range [offset, offset + length) in the file a Session is holding, for a rename.
struct Occurrence {
    std::size_t offset = 0;
    std::size_t length = 0;
};

// Where a declaration is written: 1-based line and column (bytes), and the byte offset, in `path`.
struct SymbolLocation {
    std::string path;
    std::size_t line = 0;
    std::size_t column = 0;
    std::size_t offset = 0;
};

struct SymbolUse;   // projectindex.h

// A declaration written in a file (Session::outline): "area" in "Shape", with the kind in Completion::kind's words.
struct OutlineSymbol {
    std::string name;
    std::string container;     // qualified: "geometry::Shape"; "" at the top
    std::string kind;
    std::size_t line = 0;      // 1-based, of its name; the column in bytes
    std::size_t column = 0;
};

// What the name at a place stands for (Session::symbolAt): what Find References and Rename are about.
struct SymbolAt {
    std::string usr;           // the class's for a constructor or destructor, the template's for a use of an instance
    std::string name;          // the word a rename replaces
    std::string description;   // as describeAt()
    bool isClass = false;
    bool local = false;        // written inside a function, a parameter or a template parameter: only this file has uses
    bool canRename = true;     // false: an operator, or something without a name of its own
    std::size_t nameOffset = 0;                  // of the word at the place asked about (a destructor's: after its ~)
    std::vector<SymbolLocation> declarations;    // the first one, and the definition when it is another
    struct Overridden {
        std::string usr;
        std::string name;      // qualified
        SymbolLocation location;
    };
    std::vector<Overridden> overrides;           // every method it overrides, at any distance
};

// What code completion offers at a position (Session::completeAt).
struct Completion {
    std::string name;     // the text to type: the declaration's name, or a keyword
    std::string kind;     // method, function, constructor, field, variable, class, enum, member, namespace, type, macro, keyword, name
    std::string detail;   // its type and signature: "int cost() const"
};

// One overload of the call an argument is being typed in (Session::signaturesAt).
struct Signature {
    std::string text;                  // "int area(int width, int height)"
    std::size_t parameterStart = 0;    // where in text the parameter being typed is
    std::size_t parameterLength = 0;   // 0: none (the overload takes no more)
};

// A function definition's whole extent, byte range [start, end) in the file a Session is holding.
struct FunctionExtent {
    std::string name;   // "Widget::paint" for a member
    std::size_t start = 0;
    std::size_t end = 0;
};

// A for, while, do or range-for of a file, from its keyword to the end of its body. Lines are 1-based.
struct LoopExtent {
    std::string kind;            // "for", "while", "do", "range-for"
    std::size_t line = 0;
    std::size_t endLine = 0;     // of its last character
    std::size_t depth = 1;       // 2: in one other loop
};

// Move-only RAII wrapper around a libclang CXIndex. CXIndex is itself a `void*` alias (see
// clang-c/Index.h), so it doesn't fit std::unique_ptr's pointer-to-object model cleanly - a
// small hand-rolled wrapper is simpler here, same reasoning newui's own ClipboardScope uses for
// a non-pointer-shaped resource.
class ClangIndex {
public:
    ClangIndex();
    ~ClangIndex();

    ClangIndex(const ClangIndex&) = delete;
    ClangIndex& operator=(const ClangIndex&) = delete;
    ClangIndex(ClangIndex&& other) noexcept;
    ClangIndex& operator=(ClangIndex&& other) noexcept;

    CXIndex get() const { return index_; }

private:
    CXIndex index_ = nullptr;
};

// Default compile args - a fixed placeholder good enough for a single standalone file. Loading
// real per-file flags from a compile_commands.json is out of scope for now; compileArgs is
// already a parameter on both entry points so that can be layered on later without an API change.
std::vector<std::string> defaultCompileArgs();

class Parser {
public:
    Parser();

    // Parses filePath from disk.
    ParseResult parseFile(const std::string& filePath,
                           const std::vector<std::string>& compileArgs = defaultCompileArgs());

    // Parses content as if it were filePath's contents - lets a caller (or a test) supply an
    // in-memory buffer without touching disk, e.g. a live editor buffer that hasn't been saved.
    ParseResult parseBuffer(const std::string& filePath, const std::string& content,
                             const std::vector<std::string>& compileArgs = defaultCompileArgs());

    // Only the diagnostics of filePath, with `buffers` standing in for their files (filePath's own among them, or it is
    // read from disk), function bodies included: what a compile would say about the code as the editors have it.
    std::vector<Diagnostic> diagnose(const std::string& filePath, const std::vector<UnsavedFile>& buffers,
                                     const std::vector<std::string>& compileArgs = defaultCompileArgs());

private:
    ClangIndex index_;
};

// Parses one file again and again as it is edited, cheaply: the libclang translation unit is kept,
// and every parse after the first is a clang_reparseTranslationUnit() - libclang reuses the file's
// precompiled preamble (its #includes and everything before the first declaration) while that is
// unchanged, which is where nearly all the time of a parse of a file with heavy includes goes. A
// different file or different flags, or a reparse that fails, starts over from scratch.
//
// update() may be called from any thread, one at a time (calls are serialized). Meant to be held by
// something long-lived (a document) and shared with the worker that calls it.
class Session {
public:
    Session();

    // As Parser::parseBuffer(): content is what filePath contains now.
    ParseResult update(const std::string& filePath, const std::string& content,
                       const std::vector<std::string>& compileArgs = defaultCompileArgs());

    // How many updates parsed from scratch, and how many reparsed the kept translation unit
    // (diagnostics and tests).
    std::size_t parseCount() const;
    std::size_t reparseCount() const;

    // Every occurrence of the symbol at byte offset `offset`, in the file update() was last called
    // with: its declaration and every reference to it that is itself written in that file (not one
    // pulled in via #include), sorted by offset - what a rename replaces. Empty when offset isn't
    // on a renamable symbol (whitespace, punctuation, a keyword, a macro, ...) or update() has not
    // been called yet. May be called from any thread; serialized with update() like it.
    std::vector<Occurrence> findOccurrences(std::size_t offset) const;

    // Why renaming the symbol at byte `offset` to `newName` would go wrong: not a valid identifier, a keyword,
    // the class's own name, or the scope already has something by that name (functions may overload, but not
    // with the same parameters). For a local or parameter: a name in the same block, a nested declaration
    // that would hide it, or an outer name used in its scope that it would hide. Empty when the rename is fine
    // or the offset isn't on a renamable symbol.
    std::string renameConflict(std::size_t offset, const std::string& newName) const;

    // Every function, method, constructor and destructor defined (with a body) in the file itself, in
    // file order; nested lambdas and local classes are part of their function. Empty before update().
    std::vector<FunctionExtent> functionDefinitions() const;

    // The loops written in the file itself, in file order: outer ones before those in them. One a macro makes is where the macro is
    // used. Empty before update().
    std::vector<LoopExtent> loops() const;

    // Whether the symbol at byte `offset` is a local variable or parameter of a function.
    bool isLocalAt(std::size_t offset) const;
    // What the file itself declares, in its order: types, functions, members, enumerators, namespace-level variables.
    std::vector<OutlineSymbol> outline() const;

    // What the name at byte `offset` is, for a tooltip: its kind and declaration ("local int total",
    // "method int Item::cost() const", "class Item"), then a line of what the compiler knows (a type's size and alignment, a field's offset
    // and size, a constant's value; an enumerator's is in its declaration), then its brief doc comment, each if there is one.
    // Empty when the offset isn't on a name (or nothing is parsed). Macros aren't seen (no preprocessing record).
    std::string describeAt(std::size_t offset) const;
    // Whether the last update() parsed exactly `content` (else offsets into it may point elsewhere).
    bool holds(const std::string& content) const;

    // libclang's code completion at byte `offset` of `content` (the file's whole text now, which may differ from the
    // last update()): every name that fits there, best first (libclang's priority, then name). Empty before update().
    // Inaccessible ones are left out.
    std::vector<Completion> completeAt(const std::string& content, std::size_t offset) const;

    // The overloads that fit the call whose argument starts at byte `offset` of `content` (just after its "(" or a ","),
    // in libclang's order. Empty when that isn't in a call.
    std::vector<Signature> signaturesAt(const std::string& content, std::size_t offset) const;

    // Where the name at byte `offset` is defined: its definition when the translation unit has it, else its
    // declaration; on a definition itself, its first declaration if that is elsewhere. False when not on a name.
    bool definitionAt(std::size_t offset, SymbolLocation& out) const;

    // What the name at byte `offset` stands for. False when it isn't on a name (or nothing is parsed).
    bool symbolAt(std::size_t offset, SymbolAt& out) const;
    // Every place in the file itself that names the symbol with this USR, declarations included, by offset.
    std::vector<SymbolUse> usesOf(const std::string& usr) const;
    // What the names in the bytes [from, to) of the file stand for, by offset; those that can't be told are left out (the
    // ones of a template that depend on its parameters, say).
    std::vector<SemanticToken> semanticTokens(std::size_t from, std::size_t to, const MacroPlaces& macros = {}) const;
    // The identifier at byte `offset` when the file, or one it includes, #defines a macro of that name; else "".
    std::string macroAt(std::size_t offset) const;

private:
    static bool isReservedWord(const std::string& name);

    mutable std::mutex mutex_;
    ClangIndex index_;
    mutable std::unique_ptr<CXTranslationUnitImpl, TranslationUnitDeleter> unit_;   // a crash in a completion drops it
    std::string path_;
    std::vector<std::string> args_;
    std::size_t parses_ = 0;
    std::size_t reparses_ = 0;
};

} // namespace cpptools
