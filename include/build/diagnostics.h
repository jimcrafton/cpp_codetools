// Problems in build output: MSVC and clang-cl ("file(line,col): error C1234: ..."), clang/gcc ("file:line:col: error: ..."),
// the MSVC linker ("x.obj : error LNK2019: ..."), CMake ("CMake Error at file:line (cmd):" plus its indented message) and
// ninja ("ninja: error: ..."). Fed one line at a time, as the output arrives.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace build {

enum class Severity { Error, Warning, Note };

const char* severityName(Severity severity);

struct Diagnostic {
    Severity severity = Severity::Error;
    std::filesystem::path file;   // absolute and normalized; empty when the tool named no file
    std::uint32_t line = 0;       // 1-based; 0 when unknown
    std::uint32_t column = 0;
    std::string code;             // "C2065", "LNK2019", "" when none
    std::string message;
    std::string tool;             // compiler | linker | cmake | ninja

    bool operator==(const Diagnostic& o) const {
        return std::tie(severity, file, line, column, code, message) == std::tie(o.severity, o.file, o.line, o.column, o.code, o.message);
    }
};

// Reads problems from a tool's output a line at a time; each backend names the one its tools need.
class OutputParser {
public:
    virtual ~OutputParser() = default;
    // One line of output (no line end). Returns what it completed.
    virtual std::vector<Diagnostic> feed(const std::string& line) = 0;
    // What was still collecting when the output ended.
    virtual std::vector<Diagnostic> finish() = 0;
};

// The CMake backend's: MSVC, clang, the linker, CMake and ninja.
class DiagnosticParser : public OutputParser {
public:
    // Relative paths in compiler output are resolved against buildDir (ninja runs there), CMake's against sourceDir.
    DiagnosticParser(std::filesystem::path sourceDir, std::filesystem::path buildDir);

    // A CMake message completes on a later line or finish().
    std::vector<Diagnostic> feed(const std::string& line) override;
    std::vector<Diagnostic> finish() override;

private:
    std::optional<Diagnostic> parseCompiler(const std::string& line) const;
    std::filesystem::path resolve(const std::string& path, const std::filesystem::path& base) const;
    // Drops repeats (MSBuild prints each error again in its summary).
    void emit(Diagnostic d, std::vector<Diagnostic>& out);

    std::filesystem::path sourceDir_;
    std::filesystem::path buildDir_;
    std::optional<Diagnostic> cmake_;   // a CMake message still collecting its lines
    bool cmakeHasText_ = false;
    std::set<std::string> seen_;
};

} // namespace build
