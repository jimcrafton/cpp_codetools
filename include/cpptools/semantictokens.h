#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>

namespace cpptools {

// What a name in a C++ file stands for (docs/feature-roadmap.md row 26).
enum class SemanticKind : std::uint8_t {
    Namespace,
    Class,               // struct and union too
    Enum,
    Enumerator,
    TypeAlias,           // typedef, using
    TemplateParameter,
    Concept,
    Function,
    Method,              // constructors, destructors too
    Field,               // a static data member too
    Local,
    Parameter,
    Global,              // a variable of a namespace
    Macro,
    Label,
    Count
};

// SemanticToken::modifiers.
enum SemanticModifier : std::uint8_t {
    SemanticDeclaration = 1u << 0,   // it is declared (or defined) here
    SemanticReadonly = 1u << 1,      // const, or a reference to something const; a const method
    SemanticDeprecated = 1u << 2,
    SemanticStatic = 1u << 3,        // a static member
    SemanticVirtual = 1u << 4,
};
constexpr std::size_t kSemanticKindCount = static_cast<std::size_t>(SemanticKind::Count);
constexpr std::size_t kSemanticModifierCount = 5;

struct SemanticToken {
    std::size_t offset = 0;   // bytes into the text parsed
    std::size_t length = 0;
    SemanticKind kind = SemanticKind::Local;
    std::uint8_t modifiers = 0;
};

// The macros a Session's own parse doesn't see (it keeps no preprocessing record). Either may be empty.
struct MacroPlaces {
    std::map<std::size_t, bool> at;     // by the name's offset; true: it is defined there
    std::set<std::string> names;        // for a text whose places aren't known yet: a name here that stands for nothing else
};

} // namespace cpptools
