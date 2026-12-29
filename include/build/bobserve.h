// bob's front end in a process of its own: `bobc --serve` (bob's docs/serve.md), spoken to in JSON lines. The IDE uses it
// once bob has crashed twice in this process, or when the option says so (docs/ide-bob-plan.md, "Crash containment as built").
#pragma once

#include "build/bobanalysis.h"
#include "build/process.h"

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>

namespace build {

// Whether bobc couldn't parse the text: its `classes` answer is then from the syntax only, with nothing resolved.
bool hasSyntaxError(const BobDiagnostics& diagnostics);

class BobServer : public BobFrontEnd {
public:
    explicit BobServer(std::filesystem::path bobc) : bobc_(std::move(bobc)) {}
    ~BobServer() override;   // stop()

    // BobContainment::dumpFolder isn't used: a crash is the process's own.
    bool start(const BobOptions& options, DiagnosticsHandler onDiagnostics, BobContainment containment, std::string& error) override;
    bool running() const override { return started_; }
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

    // Parsing what the server writes, for tests.
    static bool parseDiagnostics(const std::string& line, BobDiagnostics& out);
    // A `classes` answer; false when the line isn't one.
    static bool parseClasses(const std::string& line, std::int64_t& version, std::vector<BobType>& out);

private:
    // ok == false (and an empty line) when the server ended or answered with an error.
    using Answer = std::function<void(bool ok, const std::string& line)>;

    // A message sent and not known to be done. The server takes them in order, so the first is what it works on.
    struct Sent {
        std::int64_t id = 0;
        std::string request;
        std::string path;
        std::int64_t version = 0;
        Answer answer;   // none for the ping after a change
    };

    void request(const std::string& method, const std::string& path, const std::string& params, Answer answer);
    // A message without an answer, then a request that does nothing: its answer says the message is done.
    void notify(const std::string& method, const std::string& path, const std::string& params, std::int64_t version);
    void send(const std::string& lines);
    void writeLoop();
    void onLine(const std::string& line);
    void onExit(int exitCode);
    void watch();

    const std::filesystem::path bobc_;
    bool started_ = false;   // the owner's thread's
    std::mutex mutex_;       // the rest
    std::condition_variable wake_;
    std::deque<Sent> sent_;
    std::chrono::steady_clock::time_point since_;   // when the first of sent_ was begun
    std::map<std::string, std::int64_t> versions_;  // by path
    std::int64_t nextId_ = 1;
    bool alive_ = false;
    bool stopping_ = false;
    bool tooLong_ = false;   // killed for that
    DiagnosticsHandler onDiagnostics_;
    BobContainment containment_;
    std::deque<std::string> outgoing_;
    std::thread watcher_;
    std::thread writer_;   // a busy server stops reading: the owner's thread must not wait in Process::write
    Process process_;   // last: its worker stops first
};

// The front end in this process, or in one of `bobc`'s.
std::unique_ptr<BobFrontEnd> makeBobFrontEnd(bool separateProcess, const std::filesystem::path& bobc);

} // namespace build
