#include "claudepanel/problem_prompt.h"

#include <algorithm>

namespace claudepanel {

namespace {

constexpr const char* kHowToFix =
    "Line numbers are from the last build. Fix the cause with the smallest change that is right, then say in a sentence "
    "or two what was wrong.";

// The text's lines without their ends ("\n" or "\r\n").
std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(std::move(line));
        start = end + 1;
    }
    return lines;
}

// At most `max` bytes, never ending inside a UTF-8 character.
std::string cut(std::string line, std::size_t max) {
    if (line.size() <= max) {
        return line;
    }
    while (max > 0 && (static_cast<unsigned char>(line[max]) & 0xC0) == 0x80) {
        --max;
    }
    return line.substr(0, max) + "...";
}

// Longer than any run of backticks in the text, so the text cannot end the block.
std::string fenceFor(const std::string& text) {
    std::size_t longest = 0;
    std::size_t run = 0;
    for (char c : text) {
        run = c == '`' ? run + 1 : 0;
        longest = std::max(longest, run);
    }
    return std::string(std::max<std::size_t>(3, longest + 1), '`');
}

} // namespace

std::vector<ProblemPrompt::Item> ProblemPrompt::items(const std::vector<build::Diagnostic>& all) {
    std::vector<Item> result;
    for (const build::Diagnostic& d : all) {
        if (d.severity != build::Severity::Note) {
            result.push_back(Item{d, {}});
        } else if (!result.empty()) {
            result.back().notes.push_back(d);
        }
    }
    return result;
}

std::string ProblemPrompt::heading(const build::Diagnostic& d) {
    return std::string(build::severityName(d.severity)) + (d.code.empty() ? "" : " " + d.code) + ": " + d.message;
}

std::string ProblemPrompt::location(const build::Diagnostic& d) {
    if (d.file.empty()) {
        return {};
    }
    std::string text = d.file.u8string();
    if (d.line > 0) {
        text += ":" + std::to_string(d.line);
        if (d.column > 0) {
            text += ":" + std::to_string(d.column);
        }
    }
    return text;
}

std::string ProblemPrompt::excerpt(const build::Diagnostic& problem, const Source& source, std::size_t context) {
    if (problem.file.empty() || problem.line == 0 || !source) {
        return {};
    }
    const std::optional<std::string> text = source(problem.file);
    if (!text) {
        return {};
    }
    const std::vector<std::string> lines = splitLines(*text);
    if (problem.line > lines.size()) {
        return {};   // edited since the build
    }
    const std::size_t first = problem.line > context ? problem.line - context : 1;
    const std::size_t last = std::min<std::size_t>(lines.size(), problem.line + context);
    const std::size_t width = std::to_string(last).size();
    std::string body;
    for (std::size_t n = first; n <= last; ++n) {
        const std::string number = std::to_string(n);
        body += (n == problem.line ? "> " : "  ") + std::string(width - number.size(), ' ') + number + " | " +
                cut(lines[n - 1], kMaxLineChars) + "\n";
    }
    const std::string fence = fenceFor(body);
    return fence + "\n" + body + fence + "\n";
}

std::string ProblemPrompt::describe(const Item& item, const Source& source, std::size_t context) {
    std::string text = heading(item.problem) + "\n";
    const std::string where = location(item.problem);
    if (!where.empty()) {
        text += "at " + where + "\n";
    }
    for (std::size_t i = 0; i < item.notes.size() && i < kMaxNotes; ++i) {
        const std::string at = location(item.notes[i]);
        text += "  " + heading(item.notes[i]) + (at.empty() ? "" : " (" + at + ")") + "\n";
    }
    if (item.notes.size() > kMaxNotes) {
        text += "  (" + std::to_string(item.notes.size() - kMaxNotes) + " more notes)\n";
    }
    return text + excerpt(item.problem, source, context);
}

std::string ProblemPrompt::fixOne(const Item& item, const Source& source) {
    return std::string("Fix this build ") + build::severityName(item.problem.severity) + ".\n\n" +
           describe(item, source, kContextLines) + "\n" + kHowToFix;
}

std::string ProblemPrompt::fixErrors(const std::vector<Item>& items, const Source& source) {
    std::vector<const Item*> errors;
    for (const Item& item : items) {
        if (item.problem.severity == build::Severity::Error) {
            errors.push_back(&item);
        }
    }
    if (errors.empty()) {
        return {};
    }
    if (errors.size() == 1) {
        return fixOne(*errors.front(), source);
    }
    const std::size_t shown = std::min(errors.size(), kMaxProblems);
    std::string text = shown < errors.size()
        ? "Fix these build errors: the first " + std::to_string(shown) + " of " + std::to_string(errors.size()) + ".\n\n"
        : "Fix these " + std::to_string(shown) + " build errors.\n\n";
    for (std::size_t i = 0; i < shown; ++i) {
        text += std::to_string(i + 1) + ". " + describe(*errors[i], source, kContextLinesMany) + "\n";
    }
    return text + "One mistake can cause several of them. " + kHowToFix;
}

} // namespace claudepanel
