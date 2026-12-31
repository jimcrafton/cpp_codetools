// The loops in C++ text, from its tokens alone: no parse, so they are found in templates, in inactive code and in a text with errors.
// A loop that a macro makes isn't seen.
#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

namespace lex::cpp {

struct Loop {
    enum class Kind { For, RangeFor, While, Do };
    Kind kind = Kind::For;
    std::size_t line = 0;      // 1-based, of its keyword
    std::size_t endLine = 0;   // of its last character
    std::size_t depth = 1;     // 2: in one other loop
};

// In the order of the text: outer loops before those in them. One whose end can't be found (a brace is missing) is left out.
std::vector<Loop> loopsIn(std::wstring_view text);

}  // namespace lex::cpp
