#pragma once

// Find References and Rename in terms every language shares (docs/feature-roadmap.md row 21): what is asked, and the
// plain-data answers a language's controller gives. Offsets are UTF-8 bytes into the file's text, lines and columns
// 1-based, columns in code points.

#include "ClassEdits.h"

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace CodeToolsVsix
{
    // What an answer says when there is no name at the place.
    inline constexpr const char* kNoSymbol = "no symbol at the caret";

    // Where the question is asked: a place in a file's text as it is now (the buffer's, unsaved edits included).
    struct SymbolPlace
    {
        std::string path;
        std::string text;
        std::size_t offset = 0;
    };

    enum class UseKind
    {
        Declaration,
        Definition,
        Override,     // the declaration of a method that overrides another
        Implements,   // of one that meets a protocol's requirement
        Read,
        Write,
        Call,
        Send,
        TypeUse,
        Import,
        Match,        // of a text search
        Other         // an address taken, a namespace named...
    };
    const char* useKindName(UseKind kind);   // "declaration", "type use"
    // The kind with that name in bob's answers ("typeUse"); Other for one this doesn't know.
    UseKind useKindOf(const std::string& bobKind);

    struct SymbolUsePlace
    {
        std::string file;
        std::size_t line = 0;
        std::size_t column = 0;
        std::size_t offset = 0;
        std::size_t length = 0;
        UseKind kind = UseKind::Other;
        std::string note;       // "in a macro", "not written here"
        std::string lineText;   // without its indentation
        std::vector<std::pair<std::size_t, std::size_t>> marks;   // the name in lineText: byte offset and length
    };

    struct SymbolReferences
    {
        std::string name;                       // "Shape::area"
        std::string error;                      // why there is no answer; then the rest is empty
        std::vector<SymbolUsePlace> uses;       // by file, then offset
        std::vector<std::string> notSearched;   // what may have more uses, in words

        std::size_t fileCount() const;
    };

    // A declaration to go to (Go to Symbol).
    struct SymbolEntry
    {
        std::string name;
        std::string prefix;      // what it is in, and what joins them: "geometry::Shape::", bob's "Shape>>"
        std::string kind;        // in CompletionList::iconFor()'s words
        std::string file;
        std::size_t line = 0;    // 1-based, as the column
        std::size_t column = 0;

        std::string text() const { return prefix + name; }
    };

    struct SymbolList
    {
        std::vector<SymbolEntry> symbols;
        std::string error;       // why there are none
        std::string note;        // why there may be more: "the project is still being read"
        bool done = true;        // false: more come with another answer
    };

    // Why something can't be renamed, and where, when it is about a place.
    struct RenameRefusal
    {
        std::string message;
        std::string code;        // bob's ("rename.collision"); "" for C++
        std::string file;        // "" none
        std::size_t line = 0;
        std::size_t column = 0;

        std::string text() const;   // "message [code] (shapes.bob:4)"
    };

    struct RenameStart
    {
        std::size_t offset = 0;      // the name's
        std::size_t length = 0;
        std::string placeholder;     // what the box starts with
        std::optional<RenameRefusal> refusal;
    };

    // A rename worked out and not applied: ClassEdits applies `edit` as one undo step.
    struct SymbolRename
    {
        std::string oldName;
        std::string newName;
        std::optional<RenameRefusal> refusal;
        ClassEdit edit;
        std::map<std::string, std::string> texts;   // each changed file's text the edits are into
        std::vector<SymbolUsePlace> changes;        // each place that changes
        std::vector<std::string> notes;             // what stays as it is, in words
        bool ofText = false;                        // Replace in Files: the names are any text

        // The changes as a list of uses, for a preview.
        SymbolReferences preview() const;
    };

    // Fills a use's line, column, lineText and marks from its offset in `text`; `parts`: the name's pieces (offset, length),
    // its own place when empty. Pieces on other lines aren't marked.
    void describeUse(SymbolUsePlace& use, const std::string& text, const std::vector<std::pair<std::size_t, std::size_t>>& parts = {});
    // Sorted by file and offset, each place once (the first kind given wins).
    void sortUses(std::vector<SymbolUsePlace>& uses);
    // A file's text as the planners read it: the disk's, without a byte order mark. False when it can't be read.
    bool readFileText(const std::string& path, std::string& text);
    // The byte offset of a 1-based line and code-point column; npos when the text is shorter.
    std::size_t byteOffsetOf(const std::string& text, std::size_t line, std::size_t column);
    // `name` as a whole word in `text`, on `line` when that isn't 0: its offset; npos when it isn't there.
    std::size_t findName(const std::string& text, const std::string& name, std::size_t line);
    // Every one, `limit` at most.
    std::vector<std::size_t> findNames(const std::string& text, const std::string& name, std::size_t line, std::size_t limit);
}
