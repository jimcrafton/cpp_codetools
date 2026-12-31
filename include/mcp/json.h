// JSON helpers shared by the MCP servers (newui's vendored json5, header-only).
#pragma once

#include <json5/json5.hpp>
#include <json5/json5_builder.hpp>
#include <json5/json5_input.hpp>
#include <json5/json5_output.hpp>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace mcp {

// A json5::document on the heap, so it can be returned and stored by value. json5::document's own
// move constructor relinks its internal pointers against the already-moved-from buffers and corrupts a
// non-empty document, so documents must never be moved: this box moves the pointer instead.
class JsonReply {
public:
    JsonReply() : doc_(std::make_unique<json5::document>()) {}
    json5::document& doc() { return *doc_; }
    const json5::document& doc() const { return *doc_; }
    json5::value operator[](std::string_view key) const { return (*doc_)[key]; }
    json5::value operator[](size_t index) const { return (*doc_)[index]; }

private:
    std::unique_ptr<json5::document> doc_;
};

// obj[key], but null when `obj` is not an object or has no such key. json5's own operator[] returns a
// zero-initialised value for a missing key, which reads as the number 0 and fails is_null().
json5::value jget(const json5::value& obj, std::string_view key);

// Text from outside, before it is read: the JSON reader calls itself for each level. JSON5's own strings and comments count as too deep.
bool tooDeep(std::string_view json, std::size_t maxDepth);

// Compact, quoted-key JSON (what goes on the wire).
std::string toJsonText(const json5::document& doc);
inline std::string toJsonText(const JsonReply& reply) {
    return toJsonText(reply.doc());
}

// One value as compact JSON text (to hand arguments to another thread, which parses its own copy).
std::string valueText(const json5::value& value);

// s as a JSON string literal (UTF-8 sanitized).
std::string jsonQuote(std::string_view s);

// The json5 writer neither escapes control characters nor checks UTF-8: replaces invalid UTF-8, NULs and
// control characters (except \n \r \t) with U+FFFD.
std::string sanitizeUtf8(std::string_view s);

// Builds a tool result object field by field: {"ok":true, ...}. Values are sanitized. An array or object
// field is built between beginArray()/beginObject() and end() (json5 needs children finished first).
class ResultBuilder {
public:
    explicit ResultBuilder(bool ok = true);
    ResultBuilder& str(std::string_view key, std::string_view value);
    ResultBuilder& num(std::string_view key, double value);
    ResultBuilder& boolean(std::string_view key, bool value);
    // A copy of `value`, whatever JSON it is (an object or array is copied whole).
    ResultBuilder& value(std::string_view key, const json5::value& value);
    // Inside an array: the next element. Keys are ignored there.
    ResultBuilder& beginArray(std::string_view key);
    ResultBuilder& beginObject(std::string_view key = {});
    ResultBuilder& end();
    JsonReply finish();

private:
    void put(std::string_view key, json5::value value);

    JsonReply reply_;
    json5::builder builder_;
    std::vector<bool> inArray_;       // per open container, whether it is an array
    std::vector<std::string> keys_;   // per open container below the root, the key it goes under
};

// {"ok":false,"error":message}
JsonReply errorResult(std::string_view message);

} // namespace mcp
