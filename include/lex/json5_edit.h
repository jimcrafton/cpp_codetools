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

// `source` with rawValue added at the end of the array at keyPath, laid out as its last element is (a line of its own, or
// after it on the same line). A missing key gets a new array. nullopt: as setValue, or keyPath holds something else.
std::optional<std::wstring> appendValue(std::wstring_view source, const std::vector<std::wstring>& keyPath, std::wstring_view rawValue);

// `source` without the member at keyPath, with its comma and, when it had the line to itself, its line. An object left
// with no members and no comments goes too (not the root). A missing key returns source unchanged. nullopt: as setValue.
std::optional<std::wstring> removeValue(std::wstring_view source, const std::vector<std::wstring>& keyPath);

// `source` changed to mean what `target` means, keeping source's text - comments, layout, quoting - wherever the two
// agree: a value that means the same in both (json5_hash) stays as written; an object or array in both is rebuilt member
// by member (object members by key, array elements by their "type" and "name", else by content), each kept member
// with the comments beside it; what target adds is target's text, indented like its neighbours. nullopt: either
// document has errors or is empty.
std::optional<std::wstring> rewriteAs(std::wstring_view source, std::wstring_view target);

// A JSON5 string literal for text: double quotes, with \", \\ and control characters escaped.
std::wstring quote(std::wstring_view text);

}  // namespace json5
}  // namespace lex
