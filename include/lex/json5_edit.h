// Setting one value in a JSON5 document as text: the change is made in place, so comments, layout and every other value
// stay as written (a settings file the user keeps by hand).
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lex {
namespace json5 {

// `source` with the value at keyPath ({L"claude", L"alwaysAllow"}) set to rawValue (JSON5 text, e.g. quote(L"x")).
// An existing value is replaced where it is; a missing one is added, with any missing objects, at the end of the
// deepest object that exists. An empty document becomes an object. nullopt: the document has errors, its root is not
// an object, a key on the way holds something other than an object, or keyPath is empty.
std::optional<std::wstring> setValue(std::wstring_view source, const std::vector<std::wstring>& keyPath, std::wstring_view rawValue);

// `source` without the member at keyPath, with its comma and, when it had the line to itself, its line. An object left
// with no members and no comments goes too (not the root). A missing key returns source unchanged. nullopt: as setValue.
std::optional<std::wstring> removeValue(std::wstring_view source, const std::vector<std::wstring>& keyPath);

// A JSON5 string literal for text: double quotes, with \", \\ and control characters escaped.
std::wstring quote(std::wstring_view text);

}  // namespace json5
}  // namespace lex
