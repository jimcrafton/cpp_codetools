#pragma once

#include <string>
#include <vector>

#include "cpptools/symbol.h"

namespace cpptools {

enum class Severity {
    Note,
    Warning,
    Error,
    Fatal
};

// A replacement libclang suggests, in the main file: bytes [offset, endOffset) become `text`.
struct FixItHint {
    std::size_t offset = 0;
    std::size_t endOffset = 0;
    std::string text;
};

struct Diagnostic {
    Severity severity = Severity::Note;
    std::string message;
    SourceLocation location;
    // libclang's category text: "Parse Issue" (a syntax error), "Semantic Issue" (types, names,
    // overloads - what a missing header cascades into), "Lexical or Preprocessor Issue" (a bad
    // token, a missing #include), ... Empty for diagnostics cpptools makes up itself.
    std::string category;
    bool fromMainFile = true;            // false: located in an #include'd file
    std::string option;                  // the warning's flag ("-Wparentheses"); empty for an error
    // What would fix it: each its own or one of its notes' hints, which are made together.
    std::vector<std::vector<FixItHint>> fixes;
    std::size_t rangeEndOffset = 0;      // end (byte offset) of its first source range; 0 when it has none
};

} // namespace cpptools
