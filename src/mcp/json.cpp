#include "mcp/json.h"

#include <sstream>

namespace mcp {

std::string sanitizeUtf8(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        size_t n = 0;
        if (c < 0x80) {
            if (c >= 0x20 || c == '\n' || c == '\r' || c == '\t') {
                out += static_cast<char>(c);
            } else {
                out += "\xEF\xBF\xBD";
            }
            ++i;
            continue;
        }
        if (c >= 0xC2 && c <= 0xDF) {
            n = 2;
        } else if (c >= 0xE0 && c <= 0xEF) {
            n = 3;
        } else if (c >= 0xF0 && c <= 0xF4) {
            n = 4;
        }
        bool valid = n != 0 && i + n <= s.size();
        for (size_t k = 1; valid && k < n; ++k) {
            valid = (static_cast<unsigned char>(s[i + k]) & 0xC0) == 0x80;
        }
        if (valid) {
            out.append(s.substr(i, n));
            i += n;
        } else {
            out += "\xEF\xBF\xBD";
            ++i;
        }
    }
    return out;
}

json5::value jget(const json5::value& obj, std::string_view key) {
    if (!obj.is_object()) {
        return json5::value(nullptr);
    }
    json5::object_view ov(obj);
    auto it = ov.find(key);
    return it == ov.end() ? json5::value(nullptr) : (*it).second;
}

bool tooDeep(std::string_view json, std::size_t maxDepth) {
    std::size_t depth = 0;
    bool quoted = false;
    for (std::size_t i = 0; i < json.size(); ++i) {
        const char c = json[i];
        if (quoted) {
            if (c == '\\') {
                ++i;
            } else if (c == '"') {
                quoted = false;
            }
        } else if (c == '"') {
            quoted = true;
        } else if (c == '{' || c == '[') {
            if (++depth > maxDepth) {
                return true;
            }
        } else if ((c == '}' || c == ']') && depth > 0) {
            --depth;
        } else if (c == '\'' || c == '/') {
            return true;   // JSON5's strings and comments: we don't write them, and they would fool this count
        }
    }
    return false;
}

std::string toJsonText(const json5::document& doc) {
    json5::writer_params wp;
    wp.compact = true;
    wp.json_compatible = true;
    return json5::to_string(doc, wp);
}

std::string valueText(const json5::value& value) {
    json5::writer_params wp;
    wp.compact = true;
    wp.json_compatible = true;
    std::ostringstream os;
    json5::to_stream(os, value, wp, 0);
    return os.str();
}

ResultBuilder::ResultBuilder(bool ok) : builder_(reply_.doc()) {
    builder_.push_object();
    inArray_.push_back(false);
    boolean("ok", ok);
}

void ResultBuilder::put(std::string_view key, json5::value value) {
    if (inArray_.back()) {
        builder_ += value;
    } else {
        builder_[key] = value;
    }
}

ResultBuilder& ResultBuilder::str(std::string_view key, std::string_view value) {
    put(key, builder_.new_string(sanitizeUtf8(value)));
    return *this;
}

ResultBuilder& ResultBuilder::num(std::string_view key, double value) {
    put(key, json5::value(value));
    return *this;
}

ResultBuilder& ResultBuilder::boolean(std::string_view key, bool value) {
    put(key, json5::value(value));
    return *this;
}

ResultBuilder& ResultBuilder::value(std::string_view key, const json5::value& value) {
    if (value.is_object()) {
        beginObject(key);
        for (auto [k, v] : json5::object_view(value)) {
            this->value(k, v);
        }
        return end();
    }
    if (value.is_array()) {
        beginArray(key);
        for (const json5::value& v : json5::array_view(value)) {
            this->value({}, v);
        }
        return end();
    }
    if (value.is_string()) {
        return str(key, value.get_c_str());
    }
    if (value.is_number()) {
        return num(key, value.get<double>());
    }
    if (value.is_boolean()) {
        return boolean(key, value.get_bool());
    }
    put(key, json5::value());
    return *this;
}

// The key of an open container is kept until end(), when the finished value is put under it.
ResultBuilder& ResultBuilder::beginArray(std::string_view key) {
    keys_.emplace_back(key);
    builder_.push_array();
    inArray_.push_back(true);
    return *this;
}

ResultBuilder& ResultBuilder::beginObject(std::string_view key) {
    keys_.emplace_back(key);
    builder_.push_object();
    inArray_.push_back(false);
    return *this;
}

ResultBuilder& ResultBuilder::end() {
    if (inArray_.size() <= 1) {
        return *this;
    }
    json5::value done = builder_.pop();
    inArray_.pop_back();
    const std::string key = keys_.back();
    keys_.pop_back();
    put(key, done);
    return *this;
}

JsonReply ResultBuilder::finish() {
    while (inArray_.size() > 1) {
        end();
    }
    builder_.pop();
    inArray_.clear();
    return std::move(reply_);
}

JsonReply errorResult(std::string_view message) {
    ResultBuilder b(false);
    b.str("error", message);
    return b.finish();
}

std::string jsonQuote(std::string_view s) {
    const std::string clean = sanitizeUtf8(s);
    std::string out = "\"";
    for (char c : clean) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            out += c;
        }
    }
    out += '"';
    return out;
}

} // namespace mcp
