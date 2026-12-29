#pragma once

#include <lex/highlight.h>

#include <cstddef>
#include <string>
#include <vector>

namespace codetools
{
    // Something a text declares, by its tokens alone, so for any version of a file: "method", "Analyzer::check(const Send* send)".
    struct Declaration
    {
        std::string kind;            // function, method, class, struct, enum; bob: msg, class, record, ...; Python: def, class
        std::wstring name;           // on one line
        std::size_t firstLine = 0;   // 0-based
        std::size_t lastLine = 0;
    };

    // The declarations with a body in a C++, bob or Python text; none for another language.
    std::vector<Declaration> declarationsIn(const std::wstring& text, const lex::Language* language);
    // The innermost one a line is in, or null.
    const Declaration* declarationAt(const std::vector<Declaration>& declarations, std::size_t line);
}
