#pragma once

#include "FindEngine.h"
#include "HighlightController.h"

#include <cpptools/compileflags.h>
#include <cpptools/parser.h>

#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // What to show. Until real compile flags are wired in, the parse can't find a file's includes,
    // and a missing header cascades into semantic errors (unknown types, undeclared names) that
    // aren't the user's mistakes - so by default only syntax-level errors are shown.
    struct DiagnosticFilter
    {
        // Only "Parse Issue" (a syntax error) and "Lexical or Preprocessor Issue" (a bad token, junk
        // after an #include, ...), and never "file not found".
        bool syntaxOnly = true;
        // Warnings get a green squiggle beside the errors' red one.
        bool warnings = true;
        // When the parse used a real project's flags (a compile_commands.json / compile_flags.txt was
        // found, so includes resolve), semantic errors and missing includes are real too: show
        // everything, whatever syntaxOnly says.
        bool followProjectFlags = true;
    };

    // UTF-8 byte offsets -> UTF-16 offsets into the same text: byteOffsets[i] maps to result[i]
    // (past-the-end and out-of-range map to wide.size()). One pass over the text.
    std::vector<std::size_t> utf8ToWideOffsets(const std::string& utf8, const std::wstring& wide,
        const std::vector<std::size_t>& byteOffsets);

    // Squiggles for the errors among diagnostics (parsed from wide's UTF-8 form utf8): each covers
    // the diagnostic's range when it has one, else the token it points at - or, when it points at
    // the gap after a token (clang reports a missing ';' there), that token.
    std::vector<newui::text::TextStyleRange> diagnosticRanges(const std::wstring& wide, const std::string& utf8,
        const std::vector<cpptools::Diagnostic>& diagnostics, const DiagnosticFilter& filter = {});

    // A replacement a problem suggests: 1-based lines and UTF-16 columns, end exclusive.
    struct CppFix
    {
        std::size_t line = 0;
        std::size_t column = 0;
        std::size_t endLine = 0;
        std::size_t endColumn = 0;
        std::string replace;   // what is there
        std::string with;
        std::string context;   // the whole lines it is on, without the last one's break
    };
    // A problem the squiggles show, for the Problems list.
    struct CppProblem
    {
        bool isError = true;
        std::size_t line = 0;     // 1-based, column in UTF-16 units
        std::size_t column = 0;
        std::string message;
        std::string option;       // "-Wparentheses"
        std::vector<CppFix> fixes;
    };
    // The same problems as diagnosticRanges(), with their fixes; a fix of several places is one from the first to the last.
    std::vector<CppProblem> cppProblems(const std::wstring& wide, const std::string& utf8,
        const std::vector<cpptools::Diagnostic>& diagnostics, const DiagnosticFilter& filter = {});

    // A line tint (kInactiveStyleName) over every line the preprocessor skips in `text` (the file `path` with `args`); with `notes`, the
    // first line of each region also says what it depends on. Runs the preprocessor, so call it from a worker.
    std::vector<newui::text::TextStyleRange> inactiveRanges(const std::wstring& text, const std::string& path, const std::string& utf8,
        const std::vector<std::string>& args, bool notes = true);

    // The colors of what `tokens` (bytes into utf8, in order) say of the names, from..to (UTF-16, whole lines) at a time.
    std::vector<HighlightDocument::Colors> semanticColors(const std::wstring& wide, const std::vector<cpptools::SemanticToken>& tokens,
        std::size_t from, std::size_t to);

    // libclang's function extents (bytes into utf8) as UTF-16 ranges into wide, the same text.
    std::vector<FunctionRange> functionRanges(const std::wstring& wide, const std::string& utf8,
        const std::vector<cpptools::FunctionExtent>& extents);

    // The file the parse pretends the text belongs to (the real one, so its own directory is
    // searched for quoted includes), shared with the worker.
    class CppDocument
    {
    public:
        CppDocument() = default;
        ~CppDocument();
        CppDocument(const CppDocument&) = delete;
        CppDocument& operator=(const CppDocument&) = delete;

        void setPath(std::string path);
        // The file the parse treats the text as: the real one once set. Before that (an unsaved
        // buffer) an empty temporary .cpp - libclang reuses a precompiled preamble only for a main
        // file that exists on disk - removed when this is destroyed.
        std::string path() const;
        bool hasPath() const;

        // The flags to parse it with: from the project's compile_commands.json / compile_flags.txt
        // (cpptools::compileFlagsFor()) once it has a path, the defaults before. Looked up on first
        // use after each setPath() - on whichever thread asks, which is a worker in practice.
        cpptools::CompileFlags flags() const;

        // The libclang translation unit kept between parses of this file, so each pass after the
        // first is a reparse (the includes at the top aren't parsed again). Safe to use from the
        // worker: calls are serialized.
        cpptools::Session& session();

        // The macros named in the file when it was last looked at for them, so that the next look at its names knows
        // them before the preprocessor has run.
        std::set<std::string> macroNames() const;
        void setMacroNames(std::set<std::string> names);

        // Tests: while this file exists, session() waits, as behind a long parse. Set before any editor opens.
        static void setTestHold(std::filesystem::path file);

    private:
        static std::filesystem::path& testHold();

        cpptools::Session session_;
        mutable std::string untitledPath_;   // the stand-in file, once made
        mutable std::mutex mutex_;
        std::string path_;
        mutable bool flagsValid_ = false;
        mutable unsigned flagsSettingsVersion_ = 0;   // WorkspaceInfo::compileSettingsVersion() when flags_ was looked up
        mutable cpptools::CompileFlags flags_;
        std::set<std::string> macroNames_;
    };

    struct CppAnalysis
    {
        std::vector<FunctionRange> functions;   // the file's definitions
        std::vector<CppProblem> problems;
    };

    // What HighlightController's second pass runs: parses the text with libclang and returns
    // squiggles for its syntax errors and tints for skipped #if regions, with a CppAnalysis as the overlay's extra. Thread-safe.
    // Gives the names' colors to `ask` on the way (Settings::kSemanticHighlighting): the lines on screen right after the parse,
    // then all of them.
    HighlightOverlay analyzeCppDiagnostics(const std::wstring& text, const std::shared_ptr<CppDocument>& document,
        const DiagnosticFilter& filter = {}, const OverlayAsk& ask = {});
}
