#pragma once
// A bob file's declarations from its tokens alone (no semantics: that is bobc's, B-3): the unit and its imports,
// namespaces, sections, classes (an @[protocol] class is a Protocol), records, enums, type aliases, extends blocks,
// fields, messages by selector and unit-level globals, each with its lines.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lex::bob {

enum class OutlineKind {
    Unit,        // program / lib / module: name, detail "program 0.1.0"
    Import,      // import geometry, 1.4;   detail: the version
    Use,         // use io.net;
    Namespace,
    Section,     // public { } / readable { } / private { } / interface { } / implementation { }: name is the word
    Class,       // detail: what follows the name ("inherits Shape implements Drawable")
    Protocol,    // @[protocol] class
    Record,
    Enum,
    TypeAlias,
    Extends,     // name: the extended type ("array of: T"); detail: "implements P"
    Field,       // name without the colon, detail: its type
    Message,     // name: the selector (x, at:put:, count:=, +); detail: "-> T" when it has a result
    Global,      // name := value; at unit or namespace level
    Generic,     // generic [T: type] { }: name is the blanks, "[T: type]"
    Requires,    // requires T { } in a generic block: name is the blank
    Member,      // an enum member: only bobc's outline (bobc --serve) has them
};

const char* outlineKindName(OutlineKind kind);

struct OutlineItem {
    OutlineKind kind = OutlineKind::Unit;
    std::wstring name;
    std::wstring detail;
    std::uint32_t line = 0;      // 0-based, of the declaring word
    std::uint32_t endLine = 0;   // 0-based, of its closing } or ;
    std::vector<OutlineItem> children;
};

std::vector<OutlineItem> outline(std::wstring_view text);

}  // namespace lex::bob
