// Problems in build output: MSVC and clang-cl ("file(line,col): error C1234: ..."), clang/gcc ("file:line:col: error: ..."),
// the MSVC linker ("x.obj : error LNK2019: ..."), CMake ("CMake Error at file:line (cmd):" plus its indented message) and
// ninja ("ninja: error: ..."). Fed one line at a time, as the output arrives.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace build {

enum class Severity { Error, Warning, Note };

// A replacement a tool suggests (bobc's "fix: replace 'count:' with 'count :='"): the text to replace, at the
// diagnostic's place, and what to put there. With a range (bobc --diagnostics=json, bobc --serve) it says where, and
// `replace` is what the range held when it was reported (checked before applying).
struct FixIt {
    std::string replace;
    std::string with;
    // The whole lines it is on when it was reported, without the last one's break (checked too); empty: not known.
    std::string context;
    // 1-based; columns in UTF-16 units; end exclusive. line 0: no range.
    std::uint32_t line = 0;
    std::uint32_t column = 0;
    std::uint32_t endLine = 0;
    std::uint32_t endColumn = 0;

    bool hasRange() const { return line != 0; }

    bool operator==(const FixIt& o) const { return replace == o.replace && with == o.with; }
};

const char* severityName(Severity severity);

struct Diagnostic {
    Severity severity = Severity::Error;
    std::filesystem::path file;   // absolute and normalized; empty when the tool named no file
    std::uint32_t line = 0;       // 1-based; 0 when unknown
    std::uint32_t column = 0;
    std::string code;             // "C2065", "LNK2019", "" when none
    std::string message;
    std::string tool;             // compiler | linker | cmake | ninja | bobc | clang | winstaller
    std::vector<FixIt> fixes;     // what the tool suggests (bobc, libclang)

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
    // The line as the output shows it (a tool may write for programs, not people); nullopt: not shown.
    virtual std::optional<std::string> shown(const std::string& line) const { return line; }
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

// The bob backend's: bobc's "path:line:col: severity: message [code]" (the code kept apart), its source and caret
// lines skipped, its "fix: replace '...' with '...'" lines attached to the diagnostic before them; "bobc: error: ..."
// (the driver's own) and "lld-link: error: ..." too. A diagnostic completes on the next one or finish(). The lines of
// `bobc --diagnostics=json` (one object each, with ranges and ranged fixes) are read too, each a whole diagnostic.
class BobOutputParser : public OutputParser {
public:
    // Relative paths are resolved against folder (bobc runs there).
    explicit BobOutputParser(std::filesystem::path folder);

    std::vector<Diagnostic> feed(const std::string& line) override;
    std::vector<Diagnostic> finish() override;

private:
    std::filesystem::path folder_;
    std::optional<Diagnostic> pending_;
    std::map<std::filesystem::path, std::string> texts_;   // files read for what JSON fixes replace
};

} // namespace build
