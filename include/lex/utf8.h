#pragma once

// UTF-8 <-> UTF-16 for the standard-library-only libraries (lex works on std::wstring). newui code uses newui's
// utf8ToWide / wideToUtf8; these are the same for code that can't link newui.

#include <string>
#include <string_view>

namespace lex {

// Invalid UTF-8 bytes become U+FFFD.
std::wstring utf8ToWide(std::string_view utf8);
// Unpaired surrogates become U+FFFD.
std::string wideToUtf8(std::wstring_view wide);

}  // namespace lex
