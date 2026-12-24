// What the terminal's grid needs to know about characters. Std only.
#pragma once

#include <cstddef>
#include <string>

namespace codetools
{
    // Columns a character takes: 2 for East Asian wide ones and emoji, 0 for one that joins the character before it.
    std::size_t characterWidth(char32_t character);

    void appendUtf8(std::string& text, char32_t character);
}
