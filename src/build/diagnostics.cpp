#include "build/diagnostics.h"
#include "build/bobserve.h"

#include "text.h"

#include <cctype>
#include <fstream>
#include <iterator>
#include <regex>

namespace build {

namespace {

Severity severityOf(const std::string& word) {
    if (word.find("error") != std::string::npos || word == "Error") {
        return Severity::Error;
    }
    if (word == "note") {
        return Severity::Note;
    }
    return Severity::Warning;
}

// "  3>D:\x\a.cpp(1): error ... [D:\x\p.vcxproj]" -> "D:\x\a.cpp(1): error ..."
std::string stripDecorations(std::string line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.pop_back();
    }
    line = text::trim(line);
    size_t digits = 0;
    while (digits < line.size() && std::isdigit(static_cast<unsigned char>(line[digits]))) {
        ++digits;
    }
    if (digits > 0 && digits < line.size() && line[digits] == '>') {
        line.erase(0, digits + 1);
    }
    if (!line.empty() && line.back() == ']') {
        const size_t open = line.rfind(" [");
        if (open != std::string::npos && line.find("proj]", open) != std::string::npos) {
            line.erase(open);
        }
    }
    return line;
}

bool hasDiagnosticWord(const std::string& line) {
    return line.find("error") != std::string::npos || line.find("warning") != std::string::npos || line.find("note") != std::string::npos;
}

} // namespace

const char* severityName(Severity severity) {
    switch (severity) {
    case Severity::Error:
        return "error";
    case Severity::Warning:
        return "warning";
    case Severity::Note:
        return "note";
    }
    return "";
}

DiagnosticParser::DiagnosticParser(std::filesystem::path sourceDir, std::filesystem::path buildDir)
    : sourceDir_(std::move(sourceDir)), buildDir_(std::move(buildDir)) {
}

std::filesystem::path DiagnosticParser::resolve(const std::string& path, const std::filesystem::path& base) const {
    std::filesystem::path p = std::filesystem::u8path(text::trim(path));
    if (p.is_relative() && !base.empty()) {
        p = base / p;
    }
    return p.lexically_normal().make_preferred();
}

std::optional<Diagnostic> DiagnosticParser::parseCompiler(const std::string& line) const {
    // file(line[,col[,endLine,endCol]]): error C1234: message   (MSVC, clang-cl)
    static const std::regex msvc(R"(^(.+?)\((\d+)(?:,(\d+))?(?:,\d+,\d+)?\)\s*:\s*(fatal error|error|warning|note)(?:\s+([A-Za-z]+\d+))?\s*:\s*(.*)$)");
    // file:line[:col]: error: message   (clang, gcc)
    static const std::regex gnu(R"(^(.+?):(\d+):(?:(\d+):)?\s*(fatal error|error|warning|note):\s*(.*)$)");
    // what : error LNK2019: message   (link, lib, cl's command line)
    static const std::regex tool(R"(^(.+?)\s+:\s+(fatal error|error|warning)\s+([A-Za-z]+\d+)\s*:\s*(.*)$)");
    std::smatch m;
    if (std::regex_match(line, m, msvc)) {
        Diagnostic d;
        d.file = resolve(m[1].str(), buildDir_);
        d.line = static_cast<std::uint32_t>(std::stoul(m[2].str()));
        d.column = m[3].matched ? static_cast<std::uint32_t>(std::stoul(m[3].str())) : 0;
        d.severity = severityOf(m[4].str());
        d.code = m[5].str();
        d.message = m[6].str();
        d.tool = "compiler";
        return d;
    }
    if (std::regex_match(line, m, gnu)) {
        Diagnostic d;
        d.file = resolve(m[1].str(), buildDir_);
        d.line = static_cast<std::uint32_t>(std::stoul(m[2].str()));
        d.column = m[3].matched ? static_cast<std::uint32_t>(std::stoul(m[3].str())) : 0;
        d.severity = severityOf(m[4].str());
        d.message = m[5].str();
        d.tool = "compiler";
        return d;
    }
    if (std::regex_match(line, m, tool)) {
        Diagnostic d;
        d.severity = severityOf(m[2].str());
        d.code = m[3].str();
        d.message = m[4].str();
        d.tool = d.code.rfind("LNK", 0) == 0 ? "linker" : "compiler";
        // The object or library the linker names is not a source to open; say it in the message instead.
        const std::string what = text::trim(m[1].str());
        if (what != "LINK" && what != "LIB" && what != "cl" && what != "Command line") {
            d.message = what + ": " + d.message;
        }
        return d;
    }
    return std::nullopt;
}

void DiagnosticParser::emit(Diagnostic d, std::vector<Diagnostic>& out) {
    const std::string key = std::string(severityName(d.severity)) + "|" + text::lower(d.file.u8string()) + "|" + std::to_string(d.line) + "|" +
                            std::to_string(d.column) + "|" + d.code + "|" + d.message;
    if (seen_.insert(key).second) {
        out.push_back(std::move(d));
    }
}

std::vector<Diagnostic> DiagnosticParser::feed(const std::string& rawLine) {
    static const std::regex cmakeAt(R"(^CMake (Error|Warning|Deprecation Warning|Deprecation Error)( \(dev\))? at (.+):(\d+) \((.*)\):\s*(.*)$)");
    static const std::regex cmakePlain(R"(^CMake (Error|Warning|Deprecation Warning|Deprecation Error)( \(dev\))?:\s*(.*)$)");

    std::vector<Diagnostic> out;
    const bool indented = !rawLine.empty() && (rawLine[0] == ' ' || rawLine[0] == '\t');
    const std::string line = stripDecorations(rawLine);

    if (cmake_) {
        if (line.empty()) {
            return out;   // paragraph breaks inside the message
        }
        if (indented && !parseCompiler(line)) {
            cmake_->message += (cmakeHasText_ ? " " : "") + line;
            cmakeHasText_ = true;
            return out;
        }
        for (Diagnostic& d : finish()) {
            out.push_back(std::move(d));
        }
    }
    if (line.empty()) {
        return out;
    }

    std::smatch m;
    if (line.rfind("CMake ", 0) == 0) {
        if (std::regex_match(line, m, cmakeAt)) {
            Diagnostic d;
            d.severity = m[1].str().find("Error") != std::string::npos ? Severity::Error : Severity::Warning;
            d.file = resolve(m[3].str(), sourceDir_);
            d.line = static_cast<std::uint32_t>(std::stoul(m[4].str()));
            d.message = m[6].str();
            d.tool = "cmake";
            cmakeHasText_ = !d.message.empty();
            cmake_ = std::move(d);
            return out;
        }
        if (std::regex_match(line, m, cmakePlain)) {
            Diagnostic d;
            d.severity = m[1].str().find("Error") != std::string::npos ? Severity::Error : Severity::Warning;
            d.message = m[3].str();
            d.tool = "cmake";
            cmakeHasText_ = !d.message.empty();
            cmake_ = std::move(d);
            return out;
        }
    }
    if (line.rfind("ninja: error:", 0) == 0) {
        Diagnostic d;
        d.message = text::trim(line.substr(13));
        d.tool = "ninja";
        emit(std::move(d), out);
        return out;
    }
    if (!hasDiagnosticWord(line)) {
        return out;
    }
    if (std::optional<Diagnostic> d = parseCompiler(line)) {
        emit(std::move(*d), out);
    }
    return out;
}

std::vector<Diagnostic> DiagnosticParser::finish() {
    std::vector<Diagnostic> out;
    if (cmake_) {
        Diagnostic d = std::move(*cmake_);
        cmake_.reset();
        cmakeHasText_ = false;
        emit(std::move(d), out);
    }
    return out;
}

BobOutputParser::BobOutputParser(std::filesystem::path folder) : folder_(std::move(folder)) {}

std::vector<Diagnostic> BobOutputParser::feed(const std::string& rawLine) {
    // path:line:col: severity: message [code]
    static const std::regex header(R"(^(.+?):(\d+):(\d+): (error|warning|note): (.*?)(?: \[([A-Za-z][\w.]*)\])?$)");
    // "    fix: replace 'old' with 'new'" (the texts may hold quotes: the last "' with '" splits them)
    static const std::regex fix(R"(^    fix: replace '(.*)' with '(.*)'$)");
    static const std::regex tool(R"(^(bobc|lld-link): (error|warning): (.*)$)");
    std::string line = rawLine;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.pop_back();
    }
    std::vector<Diagnostic> out;
    std::string jsonPath;
    BobProblem problem;
    if (BobServer::parseProblemLine(line, jsonPath, problem)) {
        out = finish();
        std::filesystem::path file = std::filesystem::u8path(jsonPath);
        if (file.is_relative()) {
            file = folder_ / file;
        }
        file = file.lexically_normal().make_preferred();
        static const std::string none;
        const std::string* text = &none;
        if (!problem.fixes.empty()) {
            auto found = texts_.find(file);
            if (found == texts_.end()) {
                std::ifstream in(file, std::ios::binary);
                found = texts_.emplace(file, std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>())).first;
            }
            text = &found->second;
        }
        out.push_back(toDiagnostic(file, problem, *text));
        return out;
    }
    std::smatch m;
    if (std::regex_match(line, m, fix)) {
        if (pending_) {
            pending_->fixes.push_back({m[1].str(), m[2].str()});
        }
        return out;
    }
    if (!line.empty() && line[0] == ' ') {
        return out;   // the source line and the caret under it
    }
    if (std::regex_match(line, m, header)) {
        out = finish();
        Diagnostic d;
        std::filesystem::path file = std::filesystem::u8path(m[1].str());
        if (file.is_relative()) {
            file = folder_ / file;
        }
        d.file = file.lexically_normal().make_preferred();
        d.line = static_cast<std::uint32_t>(std::stoul(m[2].str()));
        d.column = static_cast<std::uint32_t>(std::stoul(m[3].str()));
        d.severity = severityOf(m[4].str());
        d.message = m[5].str();
        d.code = m[6].matched ? m[6].str() : std::string();
        d.tool = "bobc";
        pending_ = std::move(d);
        return out;
    }
    if (std::regex_match(line, m, tool)) {
        out = finish();
        Diagnostic d;
        d.severity = severityOf(m[2].str());
        d.message = m[3].str();
        d.tool = m[1].str() == "bobc" ? "bobc" : "linker";
        out.push_back(std::move(d));
        return out;
    }
    return out;   // "2 errors", "bobc: wrote ...", program output
}

std::vector<Diagnostic> BobOutputParser::finish() {
    std::vector<Diagnostic> out;
    if (pending_) {
        out.push_back(std::move(*pending_));
        pending_.reset();
    }
    return out;
}

} // namespace build
