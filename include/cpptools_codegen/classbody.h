#pragma once

// A class body read token by token (docs/class-view-plan.md §5.1, CL-3b): its access labels, members and what is
// attached to each (comments above it, a trailing comment, a macro line directly above), with byte offsets into the
// text. No parsing with clang: a header read on its own doesn't know its includes' types, and clang drops a
// declaration whose type it can't resolve. The class edits find members here and change the text around them.

#include "cpptools_codegen/classinsertion.h"

#include <cstddef>
#include <string>
#include <vector>

namespace cpptools_codegen {

// One token of C++ text (whitespace left out). Offsets are bytes.
struct SourceToken {
    enum class Kind { Identifier, Number, String, Char, Punct, Comment, Directive };
    Kind kind = Kind::Punct;
    std::size_t begin = 0;
    std::size_t end = 0;
    std::size_t line = 1;   // of `begin`, 1-based
};

// The tokens of text[begin, end). A directive is one token to the end of its line (continuations included); a comment
// is one token.
std::vector<SourceToken> tokenizeCpp(const std::string& text, std::size_t begin = 0, std::size_t end = std::string::npos);

struct ClassItem {
    enum class Kind {
        Access,      // public: / protected: / private:
        Field,
        Method,      // a member function, constructor, destructor or operator
        Other,       // a nested type, using, typedef, friend, static_assert, a macro line
        Directive,   // a preprocessor line
    };
    Kind kind = Kind::Other;
    MemberAccess access = MemberAccess::Private;   // in effect for this item; a label's own for Access
    std::string name;                // a member's name ("draw", "operator==", "~Shape"); a friend's class
    std::vector<std::string> names;  // every name a field declaration declares (`int a, b;`)
    std::size_t line = 0;            // of the name (or the first token), 1-based
    std::size_t start = 0;           // the declaration: its first token (attributes and template<> included)
    std::size_t end = 0;             // just past its `;` or closing `}`
    std::size_t commentStart = 0;    // the comment lines directly above it (== start: none)
    std::size_t lead = 0;            // what moves with it: those comments, or a macro line directly above
    std::size_t lineStart = 0;       // the start of the line `lead` is on (when only blanks come before it)
    std::size_t lineEnd = 0;         // past the newline of its last line (a trailing comment included)
    bool hasBody = false;            // a function defined in the class
    bool isFriend = false;
    bool isMacro = false;            // Other: a macro use on its own line (no `;`)
    std::size_t parenOpen = 0;       // Method: its parameter list's `(` and `)`
    std::size_t parenClose = 0;
    std::size_t bodyOpen = 0;        // Method with a body: its `{`
    std::size_t nameBegin = 0;       // the name's bytes
    std::size_t nameEnd = 0;
};

struct ClassBody {
    bool found = false;
    bool isStruct = false;           // struct or union: public until a label says otherwise
    std::size_t keyword = 0;         // `class` / `struct`
    std::size_t open = 0;            // `{`
    std::size_t close = 0;           // `}`
    std::size_t closeLineStart = 0;  // the start of the `}` line when only blanks come before it, else `close`
    std::string newline = "\n";      // the file's
    std::string classIndent;         // the class line's leading blanks
    std::string labelIndent;         // an access label's, as the class writes them
    std::string memberIndent;        // a member's, as the class writes them
    std::vector<ClassItem> items;
    // A class template: `template <typename T, int N>` as written before the keyword (one line, blanks collapsed), where
    // it starts, and its parameters as a qualifier names them ("<T, N>"). Not a template: "" (and templateStart ==
    // keyword).
    std::string templateHead;
    std::size_t templateStart = 0;
    std::string templateArguments;

    MemberAccess implicitAccess() const { return isStruct ? MemberAccess::Public : MemberAccess::Private; }
    // The member called `name` nearest to `line` (0: the first); `methods` picks functions or data. -1 for none.
    int find(const std::string& name, std::size_t line, bool methods) const;
};

// The definition of the class or struct called `className` (unqualified) whose keyword is nearest `lineHint` (0: the
// first). Not found: `found` false.
ClassBody scanClass(const std::string& text, const std::string& className, std::size_t lineHint = 0);

// A function written outside its class (`void Shape::draw() const { ... }`), as found by its name near a line.
struct FunctionDefinition {
    bool found = false;
    std::size_t start = 0;           // its first token (template<> and the return type included)
    std::size_t end = 0;             // past its body's `}`
    std::size_t lineStart = 0;       // as ClassItem's, comments directly above included
    std::size_t lineEnd = 0;
    std::size_t nameBegin = 0;       // the unqualified name
    std::size_t qualifierBegin = 0;  // where `Ns::Shape::` starts (== nameBegin: none)
    std::size_t parenOpen = 0;
    std::size_t parenClose = 0;
    std::size_t bodyOpen = 0;
};
FunctionDefinition findDefinition(const std::string& text, const std::string& name, std::size_t line);

// The last of the class's members defined outside it after the class (`template <typename T> T Box<T>::get() const
// { ... }`, a member template's `Shape::visit`), searched from the class's `}` on. `found` false when there is none.
FunctionDefinition lastDefinitionAfter(const std::string& text, const ClassBody& body, const std::string& className);

// Every member of the class defined outside it in text[from, end), in order (each once).
std::vector<FunctionDefinition> definitionsOf(const std::string& text, const std::string& className, std::size_t from = 0);

// A `template <...>` head's parameter names, as a qualifier writes them: "template <typename T, int N = 4>" gives
// "<T, N>", a pack "<Ts...>". "" for an empty or unreadable head.
std::string templateArgumentsOf(const std::string& head);

// The file's line break: "\r\n" when its first one is, else "\n".
std::string newlineOf(const std::string& text);
// 1-based line and column (bytes) -> offset; npos when past the end.
std::size_t offsetOf(const std::string& text, std::size_t line, std::size_t column);
std::size_t lineOf(const std::string& text, std::size_t offset);
const char* accessKeyword(MemberAccess access);

} // namespace cpptools_codegen
