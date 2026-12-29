#include "cpptools_codegen/formatting.h"

#include <clang/Format/Format.h>
#include <llvm/Support/SourceMgr.h>

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace cpptools_codegen {

namespace {

using clang::format::FormatStyle;
using clang::tooling::Replacement;
using clang::tooling::Replacements;

// The extension, in lower case, with its dot.
std::string extensionOf(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    const std::size_t dot = path.rfind('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
        return std::string();
    }
    std::string extension = path.substr(dot);
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

bool hasStyleFile(const std::string& path) {
    std::error_code ec;
    std::filesystem::path folder = std::filesystem::absolute(std::filesystem::u8path(path), ec).parent_path();
    while (!folder.empty()) {
        for (const char* name : {".clang-format", "_clang-format"}) {
            if (std::filesystem::is_regular_file(folder / name, ec)) {
                return true;
            }
        }
        if (folder == folder.parent_path()) {
            break;
        }
        folder = folder.parent_path();
    }
    return false;
}

// What the .clang-format parser says first. getStyle() passes its handler no context, hence the thread's own.
thread_local std::string styleProblem;

void keepStyleProblem(const llvm::SMDiagnostic& diagnostic, void*) {
    if (styleProblem.empty()) {
        styleProblem = diagnostic.getFilename().str() + ":" + std::to_string(diagnostic.getLineNo()) + ": " + diagnostic.getMessage().str();
    }
}

// The language takes its JSON as JavaScript: "x = " goes in front, and reformat() takes it out again.
constexpr std::size_t kJsonPrefix = 4;

bool touches(const FormatEdit& edit, const std::vector<std::pair<std::size_t, std::size_t>>& ranges) {
    return std::any_of(ranges.begin(), ranges.end(), [&edit](const auto& range) {
        // One that starts at the last line's break is the next line's indent.
        return edit.offset < range.first + range.second && edit.offset + edit.length >= range.first;
    });
}

}  // namespace

bool canFormat(const std::string& path) {
    static const std::vector<std::string> cpp = {".c", ".cc", ".cpp", ".cxx", ".c++", ".h", ".hh", ".hpp", ".hxx", ".h++",
                                                 ".inl", ".ipp", ".tpp", ".ixx", ".cppm"};
    if (std::find(cpp.begin(), cpp.end(), extensionOf(path)) != cpp.end()) {
        return true;
    }
    return clang::format::guessLanguage(path, "") != FormatStyle::LK_Cpp;   // LK_Cpp: a name it doesn't know
}

const std::vector<std::string>& fallbackStyles() {
    static const std::vector<std::string> names = {"none", "LLVM", "Google", "Chromium", "Mozilla", "WebKit", "Microsoft", "GNU"};
    return names;
}

FormatResult formatText(const std::string& path, const std::string& text, const std::vector<std::pair<std::size_t, std::size_t>>& ranges,
                        const std::string& fallbackStyle) {
    FormatResult result;
    if (!canFormat(path)) {
        result.status = FormatResult::Status::Unsupported;
        result.message = "clang-format doesn't format this kind of file";
        return result;
    }
    styleProblem.clear();
    llvm::Expected<FormatStyle> style =
        clang::format::getStyle("file", path, fallbackStyle, text, nullptr, /*AllowUnknownOptions=*/false, &keepStyleProblem);
    if (!style) {
        const std::string error = llvm::toString(style.takeError());
        result.status = FormatResult::Status::BadStyle;
        result.message = styleProblem.empty() ? error : styleProblem;
        return result;
    }
    if (style->DisableFormat) {
        const bool found = hasStyleFile(path);
        result.status = found ? FormatResult::Status::Disabled : FormatResult::Status::NoStyle;
        result.message = found ? "The .clang-format turns formatting off for this file" : "No .clang-format for this file";
        return result;
    }

    const std::size_t prefix = style->isJson() ? kJsonPrefix : 0;
    const std::string code = prefix != 0 ? "x = " + text : text;
    std::vector<clang::tooling::Range> wanted;
    for (const auto& range : ranges) {
        wanted.emplace_back(static_cast<unsigned>(range.first + prefix), static_cast<unsigned>(range.second));
    }
    if (wanted.empty()) {
        wanted.emplace_back(0, static_cast<unsigned>(code.size()));
    }

    // As the clang-format tool: the includes are sorted, then the result is formatted.
    Replacements all = prefix != 0 ? Replacements() : clang::format::sortIncludes(*style, code, wanted, path);
    llvm::Expected<std::string> sorted = clang::tooling::applyAllReplacements(code, all);
    if (!sorted) {
        llvm::consumeError(sorted.takeError());
        all = Replacements();
    }
    const std::string& from = sorted ? *sorted : code;
    clang::format::FormattingAttemptStatus status;
    all = all.merge(clang::format::reformat(*style, from, clang::tooling::calculateRangesAfterReplacements(all, wanted), path, &status));

    for (const Replacement& replacement : all) {
        FormatEdit edit;
        const std::size_t end = replacement.getOffset() + replacement.getLength();
        edit.offset = replacement.getOffset() > prefix ? replacement.getOffset() - prefix : 0;
        edit.length = end > prefix + edit.offset ? end - prefix - edit.offset : 0;
        edit.text = replacement.getReplacementText().str();
        const bool same = text.compare(edit.offset, edit.length, edit.text) == 0;
        if (!same && (prefix == 0 || ranges.empty() || touches(edit, ranges))) {   // JSON is always formatted whole
            result.edits.push_back(std::move(edit));
        }
    }
    if (!status.FormatComplete) {
        result.message = "part of it is left as it was: a syntax error near line " + std::to_string(status.Line);
    }
    return result;
}

}  // namespace cpptools_codegen
