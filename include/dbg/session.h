#pragma once

#include "dbg/types.h"

#include <chrono>
#include <memory>

namespace dbg {

// One debuggee at a time. All dbgeng calls happen on a private engine thread; every method here is
// safe to call from any other thread. Run-control calls return at once; use waitForStop().
class DebugSession {
public:
    DebugSession();
    ~DebugSession(); // terminates a live target

    DebugSession(const DebugSession&) = delete;
    DebugSession& operator=(const DebugSession&) = delete;

    // Idle/Exited -> Launching -> Paused at the initial break (or Exited with snapshot().error set).
    Result launch(const LaunchOptions& options);
    // Attach to a running process (stops at the attach break); or open a crash dump (inspect only).
    // Every session also adds the folder of each module's recorded PDB path when that is on a local drive; any other
    // recorded path is never followed and gets one console line instead (docs/ide-mcp-security.md §2).
    Result attach(uint32_t pid, const paths::SymbolPath& symbolPath = {});
    Result openDump(const paths::CheckedPath& dump, const paths::SymbolPath& symbolPath = {});
    void terminate(); // kills a launched/attached target
    Result detach(); // lets an attached/launched target live on

    // Stops a Running target; any thread. The break arrives in an injected thread: see selectThread().
    Result breakNow();
    void setExceptionPolicy(const ExceptionPolicy& policy);

    // Legal only while Paused.
    Result resume();
    // Steps from a source line never end in code without source or in bob's runtime: into goes on to the next function
    // with source (or the next line), over and out to the nearest caller with source, or on when there is none.
    Result stepOver();
    Result stepInto();
    Result stepOut();

    // Source-line breakpoints; fine before launch (applied at the initial break). Returns the id in `id`. One breakpoint
    // covers every address of its line in every module whose source has that full path (by file name alone when no module
    // has it: see BreakpointInfo::note); a line without code moves to the next one with code in the same function.
    // Modules are looked at again as they load and unload. Condition and hit count are the breakpoint's, not an address's.
    Result addBreakpoint(const std::filesystem::path& file, uint32_t line, uint32_t* id = nullptr);
    Result addBreakpoint(const BreakpointSpec& spec, uint32_t* id = nullptr);
    Result addDataBreakpoint(const DataBreakpointSpec& spec, uint32_t* id = nullptr); // Paused only
    Result removeBreakpoint(uint32_t id);
    Result setBreakpointEnabled(uint32_t id, bool enabled);

    Snapshot snapshot() const;
    // Blocks until the state is Paused/Exited/Idle or the timeout passes; returns the latest snapshot.
    Snapshot waitForStop(std::chrono::milliseconds timeout = std::chrono::seconds(30));
    std::string console() const; // debuggee/engine output so far

    // ---- inspection: legal only while Paused ----
    Result selectThread(uint32_t engineId); // snapshot stack follows; frame 0
    Result selectFrame(uint32_t index); // scope for locals/evaluate
    Result locals(std::vector<Variable>& out);
    // Members/elements of an expression (NatVis-rendered through dx), at most maxChildren.
    Result children(const std::string& expression, std::vector<Variable>& out, size_t maxChildren = 200);
    EvalResult evaluate(const std::string& expression); // C++ syntax, current frame
    Result readMemory(uint64_t address, size_t length, std::vector<uint8_t>& out);
    Result registers(std::vector<RegisterValue>& out);
    Result modules(std::vector<ModuleInfo>& out);
    Result threads(std::vector<ThreadInfo>& out);
    Result disassemble(uint64_t address, uint32_t count, std::vector<std::string>& out);
    std::string execute(const std::string& command); // raw engine command, captured text

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dbg
