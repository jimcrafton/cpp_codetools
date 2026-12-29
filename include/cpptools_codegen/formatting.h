#pragma once

// clang-format over a whole file or some of its lines, as plain edits. UTF-8, byte offsets. No Clang headers needed.

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace cpptools_codegen {

struct FormatEdit {
    std::size_t offset = 0;
    std::size_t length = 0;
    std::string text;
};

struct FormatResult {
    enum class Status {
        Formatted,     // edits: none when it was formatted already
        NoStyle,       // no .clang-format above the file, and no fallback style
        Disabled,      // its .clang-format turns formatting off
        BadStyle,      // message: which .clang-format, the line and what is wrong
        Unsupported,   // not a language clang-format handles
    };
    Status status = Status::Formatted;
    std::vector<FormatEdit> edits;   // in order, not overlapping
    std::string message;             // for people; also when Formatted, if part of the text was left as it was
};

// Whether clang-format handles the file, by its name (.h, .cpp, .json, .proto, .js, ...). Not CMake, bob, Python or plain text.
bool canFormat(const std::string& path);

// "none" and the names editor.formatFallbackStyle takes.
const std::vector<std::string>& fallbackStyles();

// The edits that format `text`, the file at `path`: all of it, or the byte ranges (offset, length), as clang-format's --lines. The
// style is the .clang-format or _clang-format above the file, else `fallbackStyle`. Any thread.
FormatResult formatText(const std::string& path, const std::string& text, const std::vector<std::pair<std::size_t, std::size_t>>& ranges,
                        const std::string& fallbackStyle);

}  // namespace cpptools_codegen
