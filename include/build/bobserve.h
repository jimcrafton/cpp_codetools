// The IDE's side of `bobc --serve` (bob's docs/serve.md; docs/ide-bob-plan.md, B-3): bobc's front end in a child
// process, spoken to in JSON lines. Answers arrive as plain data on the process's worker thread.
#pragma once

#include "build/diagnostics.h"
#include "build/process.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace build {

// 1-based lines; columns in code points, 1-based; end exclusive.
struct BobRange {
    std::size_t line = 0;
    std::size_t column = 0;
    std::size_t endLine = 0;
    std::size_t endColumn = 0;
};

struct BobFix {
    BobRange range;
    std::string text;
};

struct BobProblem {
    BobRange range;
    std::string severity;   // error, warning, note
    std::string code;       // sema.typeMismatch
    std::string message;
    std::vector<BobFix> fixes;
};

// What bobc found in one document's text: `version` is the one the IDE sent with that text.
struct BobDiagnostics {
    std::string path;
    std::int64_t version = 0;
    std::vector<BobProblem> problems;
};

struct BobLocation {
    std::string path;
    BobRange range;
};

// One of bobc's declarations (docs/serve.md "Outline items"). kind: unit, import, namespace, class, protocol, record,
// enum, member, type, extends, field, message, section.
struct BobOutlineItem {
    std::string kind;
    std::string name;
    std::string detail;
    BobRange range;
    BobRange nameRange;
    std::vector<BobOutlineItem> children;
};

// What `complete` offers at a position (docs/serve.md): `range` is the word typed so far, which a chosen name replaces.
struct BobCompletion {
    std::string name;
    std::string kind;     // message, local, parameter, field, class, protocol, record, enum, member, type, module
    std::string detail;
};

struct BobHover {
    BobRange range;
    std::string text;
};

// The UTF-8 text a range covers in `text` ("" when the text doesn't have it).
std::string textInRange(const std::string& text, const BobRange& range);
// A problem as the build and Problems list it (tool "bobc"); `text` is the file's text the problem was found in, for
// what each fix replaces.
Diagnostic toDiagnostic(const std::filesystem::path& file, const BobProblem& problem, const std::string& text);

// What --module-path / --profile / --entry say for a bobc that builds the documents.
struct BobServeOptions {
    std::vector<std::string> modulePaths;
    std::string profile = "hosted";
    std::string entry;
};

class BobServer {
public:
    using DiagnosticsHandler = std::function<void(const BobDiagnostics& diagnostics)>;   // worker thread
    using ExitHandler = std::function<void(int exitCode)>;                                // worker thread
    using DefinitionHandler = std::function<void(bool ok, const std::vector<BobLocation>& locations)>;
    using HoverHandler = std::function<void(bool ok, const std::optional<BobHover>& hover)>;
    // version: the document version the outline describes.
    using OutlineHandler = std::function<void(bool ok, std::int64_t version, const std::vector<BobOutlineItem>& items)>;
    // `receiver`: the receiver's type when the items are its selectors, empty for the names in scope.
    using CompleteHandler = std::function<void(bool ok, std::int64_t version, const BobRange& range, const std::string& receiver,
                                               const std::vector<BobCompletion>& items)>;

    BobServer() = default;
    ~BobServer();   // stops the server
    BobServer(const BobServer&) = delete;
    BobServer& operator=(const BobServer&) = delete;

    // Starts `bobc --serve`. False, with `error`, when it can't start (no handler is called then).
    bool start(const std::filesystem::path& bobc, const BobServeOptions& options, DiagnosticsHandler onDiagnostics,
               ExitHandler onExit, std::string& error);
    bool running() const;
    // Asks it to exit, then ends it; outstanding requests are answered with ok == false.
    void stop();

    // The document's whole text, UTF-8; diagnostics follow on the handler. False when the server is gone. `options`
    // replace start()'s for this document (a uefi target's main file).
    bool open(const std::string& path, const std::string& text, std::int64_t version, const BobServeOptions* options = nullptr);
    bool change(const std::string& path, const std::string& text, std::int64_t version);
    bool close(const std::string& path);

    // Requests: the handler runs once, on the worker thread (or at once, with ok == false, when the server is gone).
    void definition(const std::string& path, std::size_t line, std::size_t column, DefinitionHandler handler);
    void hover(const std::string& path, std::size_t line, std::size_t column, HoverHandler handler);
    void outline(const std::string& path, OutlineHandler handler);
    void complete(const std::string& path, std::size_t line, std::size_t column, CompleteHandler handler);

    // Parsing what the server writes, for tests.
    static bool parseDiagnostics(const std::string& line, BobDiagnostics& out);
    // One line of `bobc --diagnostics=json`: a problem and its file. False for anything else.
    static bool parseProblemLine(const std::string& line, std::string& path, BobProblem& out);

private:
    // ok == false (and an empty line) when the server ended or answered with an error.
    using Answer = std::function<void(bool ok, const std::string& line)>;

    bool send(const std::string& line);
    void request(const std::string& method, const std::string& params, Answer answer);
    void onLine(const std::string& line);
    void onExit(int exitCode);
    void failPending();

    mutable std::mutex mutex_;
    std::map<std::int64_t, Answer> pending_;
    std::int64_t nextId_ = 1;
    bool running_ = false;
    DiagnosticsHandler onDiagnostics_;
    ExitHandler onExit_;
    Process process_;   // last: its worker stops first
};

} // namespace build
