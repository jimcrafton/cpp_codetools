// bob's front end inside the IDE (bob's docs/tooling.md; docs/ide-bob-plan.md, "bobTooling"): a bob::tooling::Workspace on
// a worker thread of its own. Answers arrive as plain data on that thread.
#pragma once

#include "build/diagnostics.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace build {

// 1-based lines; columns in code points, 1-based; end exclusive.
struct BobRange {
    std::size_t line = 0;
    std::size_t column = 0;
    std::size_t endLine = 0;
    std::size_t endColumn = 0;
    std::size_t offset = 0;      // the same place in UTF-8 bytes
    std::size_t endOffset = 0;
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

// What bob found in one document's text: `version` is the one the IDE gave with that text.
struct BobDiagnostics {
    std::string path;
    std::int64_t version = 0;
    bool syntaxError = false;   // it doesn't parse: its classes come from the syntax only, with nothing resolved
    std::vector<BobProblem> problems;
};

struct BobLocation {
    std::string path;
    BobRange range;
};

// One of a document's declarations (bob's docs/serve.md "Outline items"). kind: unit, import, namespace, class, protocol, record,
// enum, member, type, extends, field, message, section, generic, requires.
struct BobOutlineItem {
    std::string kind;
    std::string name;
    std::string detail;
    BobRange range;
    BobRange nameRange;
    std::vector<BobOutlineItem> children;
};

// What an identifier, or one keyword of a selector, stands for (bob's docs/tooling.md "Semantic tokens"). kind: class, protocol,
// record, enum, enumCase, alias, distinctType, message, classMessage, field, local, parameter, blockParameter, constant, module,
// namespace.
struct BobToken {
    std::size_t offset = 0;      // UTF-8 bytes
    std::size_t endOffset = 0;
    std::string kind;
    bool isDeclaration = false;
    bool isReadonly = false;
    bool isMutating = false;
    bool isAbstract = false;
};

// A type where it is used (bob's docs/serve.md "Classes"): a container with its parts, or a name.
struct BobTypeUse {
    std::string text;                  // as written
    bool resolved = false;
    bool optional = false;             // T?; the rest is T
    std::string container;             // array, fixedArray, dictionary, hashtable, set, pointer, slice, port, task
    std::vector<BobTypeUse> key;       // one or none: a hashtable's key, a fixed array's index
    std::vector<BobTypeUse> value;     // one or none: the elements or values
    std::string name;
    std::string kind;                  // class, protocol, record, enum, type, tuple, block, range, builtin; "" unresolved
    std::string module;                // "" when built in
    std::string space;                 // its namespace there
    std::vector<std::string> attributes;   // the declaration's: "weak", "unowned", "align: 16"
};

struct BobField {
    std::string name;
    std::string access;                // public, private
    BobRange range;
    BobRange nameRange;
    BobTypeUse type;
};

struct BobParameter {
    std::string keyword;               // "at:"; empty for a binary message or a setter
    std::string name;
    BobTypeUse type;
};

struct BobMessage {
    std::string selector;
    std::string access;
    bool classSide = false;
    bool isAbstract = false;
    bool overrides = false;
    bool implements = false;
    bool extension = false;            // written in an `extends` block, outside its type's range
    BobRange range;
    BobRange nameRange;
    std::vector<BobParameter> parameters;
    std::optional<BobTypeUse> returnType;
};

struct BobType {
    std::string kind;                  // class, protocol, record, enum
    std::string name;
    std::string module;
    std::string space;
    BobRange range;
    BobRange nameRange;
    std::optional<BobTypeUse> base;
    std::vector<BobTypeUse> protocols;
    std::vector<BobField> fields;
    std::vector<BobMessage> messages;
};

// What `complete` offers at a position (bob's docs/serve.md): `range` is the word typed so far, which a chosen name replaces.
struct BobCompletion {
    std::string name;
    std::string kind;     // message, local, parameter, field, class, protocol, record, enum, member, type, module
    std::string detail;
};

struct BobHover {
    BobRange range;
    std::string text;
};

// A use of a name (bob's docs/tooling.md "References"). kind: declaration, read, write, send, override, implements, typeUse,
// import.
struct BobReference {
    std::string path;
    BobRange range;
    std::string kind;
    std::vector<BobRange> parts;   // a keyword message's pieces; else the one range
    bool implied = false;          // the name isn't written there
};

struct BobReferences {
    std::vector<BobReference> references;
    std::vector<std::string> notSearched;   // modules known only by their .bobi
    std::vector<std::string> notAnalyzed;   // open documents bob couldn't analyze
};

// Why bob won't rename: `code` is rename.collision and the like; `location` says where, if anywhere.
struct BobRefusal {
    std::string code;
    std::string message;
    std::optional<BobLocation> location;
};

// Can be renamed (a placeholder in `range`), or a refusal.
struct BobPrepareRename {
    BobRange range;
    std::string placeholder;
    std::optional<BobRefusal> refusal;
};

struct BobFileEdits {
    std::string path;
    std::int64_t version = 0;   // of the document's text the edits are into
    std::vector<BobFix> edits;
};

struct BobRename {
    std::vector<BobFileEdits> files;
    std::optional<BobRefusal> refusal;
};

// The UTF-8 text a range covers in `text` ("" when the text doesn't have it).
std::string textInRange(const std::string& text, const BobRange& range);
// A problem as the build and Problems list it (tool "bobc"); `text` is the file's text the problem was found in, for
// what each fix replaces.
Diagnostic toDiagnostic(const std::filesystem::path& file, const BobProblem& problem, const std::string& text);

// One line of `bobc --diagnostics=json` (a build): a problem and its file. False for anything else.
bool parseBobProblem(const std::string& line, std::string& path, BobProblem& out);

// What --module-path / --profile / --entry say for a bobc that builds the documents.
struct BobOptions {
    std::vector<std::string> modulePaths;
    std::string profile = "hosted";
    std::string entry;
};

// The front end's id on `bobc --version`'s second line ("front end <id>"); empty when the line isn't it.
std::string frontEndIdIn(const std::string& versionLine);

// Something went wrong in bob's front end while it worked on a document.
struct BobFault {
    enum class Kind {
        InternalError,   // a bug in bob it noticed; the front end goes on
        OutOfMemory,     // likewise
        Crash,           // an access violation, a stack overflow, ...
        TimeLimit,       // a request took longer than BobContainment::timeLimit
        ProcessEnded,    // bobc --serve is gone
    };
    Kind kind = Kind::InternalError;
    std::string what;              // "access violation reading 0x0 at bobc+0x1234"
    std::string request;           // "diagnostics", "hover", ...
    std::string path;              // the document; empty when none is known
    std::int64_t version = 0;      // its version then
    std::filesystem::path dump;    // a crash's minidump; empty when none was written
    // The front end is finished: every request is answered with ok == false until stop() and start().
    bool ended() const { return kind != Kind::InternalError && kind != Kind::OutOfMemory; }
};

struct BobContainment {
    std::filesystem::path dumpFolder;   // for crash dumps, made when needed; empty: none are written
    std::chrono::milliseconds timeLimit{30000};
    std::function<void(const BobFault& fault)> onFault;   // on a thread of the front end's, and not to stop() it there
};

// bob's front end, wherever it runs: BobAnalysis in this process, BobServer in one of its own. One thread uses it.
class BobFrontEnd {
public:
    // All called on a thread of the front end's.
    using DiagnosticsHandler = std::function<void(const BobDiagnostics& diagnostics)>;
    using DefinitionHandler = std::function<void(bool ok, const std::vector<BobLocation>& locations)>;
    using HoverHandler = std::function<void(bool ok, const std::optional<BobHover>& hover)>;
    // version: the document version the answer describes.
    using OutlineHandler = std::function<void(bool ok, std::int64_t version, const std::vector<BobOutlineItem>& items)>;
    using TokensHandler = std::function<void(bool ok, std::int64_t version, const std::vector<BobToken>& tokens)>;
    using ClassesHandler = std::function<void(bool ok, std::int64_t version, const std::vector<BobType>& types)>;
    using DiagnosticsAnswer = std::function<void(bool ok, const BobDiagnostics& diagnostics)>;
    using ReferencesHandler = std::function<void(bool ok, const BobReferences& found)>;
    using PrepareRenameHandler = std::function<void(bool ok, const BobPrepareRename& prepared)>;
    using RenameHandler = std::function<void(bool ok, const BobRename& rename)>;
    // `receiver`: the receiver's type when the items are its selectors, empty for the names in scope.
    using CompleteHandler = std::function<void(bool ok, std::int64_t version, const BobRange& range, const std::string& receiver,
                                               const std::vector<BobCompletion>& items)>;

    BobFrontEnd() = default;
    virtual ~BobFrontEnd() = default;
    BobFrontEnd(const BobFrontEnd&) = delete;
    BobFrontEnd& operator=(const BobFrontEnd&) = delete;

    // With `onDiagnostics`, every document opened or changed, and those importing it, is checked while no request waits.
    // False, with `error`, when it can't start.
    virtual bool start(const BobOptions& options, DiagnosticsHandler onDiagnostics, BobContainment containment, std::string& error) = 0;
    // From start() to stop(), also after a fault that ended it.
    virtual bool running() const = 0;
    // Drops what waits (requests are answered with ok == false) and ends it.
    virtual void stop() = 0;

    // The document's whole text, UTF-8. `options` replace start()'s for this document (a uefi target's main file).
    virtual void open(const std::string& path, const std::string& text, std::int64_t version, const BobOptions* options = nullptr) = 0;
    virtual void change(const std::string& path, const std::string& text, std::int64_t version) = 0;
    virtual void close(const std::string& path) = 0;
    // Checks this document before the others that wait for it.
    virtual void checkFirst(const std::string& path) = 0;

    // Requests, answered in the order they and the changes above were made. The handler runs once (at once, with
    // ok == false, when the front end isn't running); ok == false for a document that isn't open.
    virtual void definition(const std::string& path, std::size_t line, std::size_t column, DefinitionHandler handler) = 0;
    virtual void hover(const std::string& path, std::size_t line, std::size_t column, HoverHandler handler) = 0;
    virtual void outline(const std::string& path, OutlineHandler handler) = 0;
    virtual void diagnostics(const std::string& path, DiagnosticsAnswer handler) = 0;
    // What the names in the document are, in order. After a syntax error: those of the lines unchanged since the last text without.
    virtual void semanticTokens(const std::string& path, TokensHandler handler) = 0;
    // Every type the document declares, for the class view.
    virtual void classes(const std::string& path, ClassesHandler handler) = 0;
    virtual void complete(const std::string& path, std::size_t line, std::size_t column, CompleteHandler handler) = 0;
    // Every use of the name at a place, its declaration included, in every open document.
    virtual void references(const std::string& path, std::size_t line, std::size_t column, ReferencesHandler handler) = 0;
    virtual void prepareRename(const std::string& path, std::size_t line, std::size_t column, PrepareRenameHandler handler) = 0;
    virtual void rename(const std::string& path, std::size_t line, std::size_t column, const std::string& newName, RenameHandler handler) = 0;
};

// In this process: a bob::tooling::Workspace on a worker thread. A crash or an endless loop in bob costs that thread and its
// workspace, both left behind, and not the process (docs/ide-bob-plan.md, "Crash containment as built").
class BobAnalysis : public BobFrontEnd {
public:
    static constexpr unsigned kStackBytes = 8u * 1024 * 1024;   // what bob asks for: deep nesting overflows less
    static constexpr unsigned long kFilterStackBytes = 64u * 1024;   // kept back for the fault filter after an overflow
    static constexpr unsigned long kStopWaitMs = 2000;
    static constexpr unsigned long kDumpWaitMs = 20000;   // the crashed thread's, for its dump

    // False when this build has no bob in it (CPPCODETOOLS_BOB_ROOT wasn't a bob checkout).
    static bool available();
    // The front end built in; empty when there is none.
    static std::string frontEndId();

#ifdef CPPCODETOOLS_BOB_FAULT_HOOKS
    // Test builds only. While on, analyzing a document whose text has the line "# bob-test-fault: <kind>" faults: internal
    // (InternalError), null (an access violation), stack (an overflow) or loop (endless).
    static void setTestFaults(bool on);
#endif

    ~BobAnalysis() override;   // stop()

    bool start(const BobOptions& options, DiagnosticsHandler onDiagnostics, BobContainment containment, std::string& error) override;
    bool start(const BobOptions& options, DiagnosticsHandler onDiagnostics);
    bool running() const override;
    // A worker still in an analysis after kStopWaitMs is left to end by itself: no handler is called any more.
    void stop() override;

    void open(const std::string& path, const std::string& text, std::int64_t version, const BobOptions* options = nullptr) override;
    void change(const std::string& path, const std::string& text, std::int64_t version) override;
    void close(const std::string& path) override;
    void checkFirst(const std::string& path) override;
    void definition(const std::string& path, std::size_t line, std::size_t column, DefinitionHandler handler) override;
    void hover(const std::string& path, std::size_t line, std::size_t column, HoverHandler handler) override;
    void outline(const std::string& path, OutlineHandler handler) override;
    void semanticTokens(const std::string& path, TokensHandler handler) override;
    void diagnostics(const std::string& path, DiagnosticsAnswer handler) override;
    void classes(const std::string& path, ClassesHandler handler) override;
    void complete(const std::string& path, std::size_t line, std::size_t column, CompleteHandler handler) override;
    void references(const std::string& path, std::size_t line, std::size_t column, ReferencesHandler handler) override;
    void prepareRename(const std::string& path, std::size_t line, std::size_t column, PrepareRenameHandler handler) override;
    void rename(const std::string& path, std::size_t line, std::size_t column, const std::string& newName, RenameHandler handler) override;

private:
    struct Worker;   // shared with the thread, which may outlive this object (stop())
    std::shared_ptr<Worker> worker_;
    void* thread_ = nullptr;
    std::thread watcher_;   // writes the dump, and ends a request that takes too long
};

} // namespace build
