// What a debugger is to the IDE, MCP and Python: DebugSession (session.h) is Windows' engine; docs/remote-host-plan.md, RH-4, adds one over DAP.
#pragma once

#include "dbg/types.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace dbg {

// One debuggee at a time. Every method may be called from any thread. Run-control calls return at once; use waitForStop().
// What a debugger can't do fails with a Result that says so.
class IDebugSession {
public:
    static constexpr std::chrono::milliseconds kStopTimeout = std::chrono::seconds(30);
    static constexpr std::size_t kMaxChildren = 200;

    virtual ~IDebugSession() = default;   // terminates a live target
    IDebugSession(const IDebugSession&) = delete;
    IDebugSession& operator=(const IDebugSession&) = delete;

    // Idle/Exited -> Launching -> Paused at the initial break (StopKind::InitialBreak), or Exited with snapshot().error set.
    virtual Result launch(const LaunchOptions& options) = 0;
    // Attach to a running process (stops at the attach break); or open a crash dump (inspect only).
    virtual Result attach(std::uint32_t pid, const paths::SymbolPath& symbolPath = {}) = 0;
    virtual Result openDump(const paths::CheckedPath& dump, const paths::SymbolPath& symbolPath = {}) = 0;
    virtual void terminate() = 0;   // kills a launched/attached target
    virtual Result detach() = 0;    // lets an attached/launched target live on

    // Stops a Running target.
    virtual Result breakNow() = 0;
    virtual void setExceptionPolicy(const ExceptionPolicy& policy) = 0;

    // Legal only while Paused. Steps from a source line don't end in code without source.
    virtual Result resume() = 0;
    virtual Result stepOver() = 0;
    virtual Result stepInto() = 0;
    virtual Result stepOut() = 0;

    // Source-line breakpoints; fine before launch. Returns the id in `id`. One breakpoint covers every address of its line; a line without code
    // moves to the next one with code.
    virtual Result addBreakpoint(const BreakpointSpec& spec, std::uint32_t* id = nullptr) = 0;
    Result addBreakpoint(const std::filesystem::path& file, std::uint32_t line, std::uint32_t* id = nullptr) {
        BreakpointSpec spec;
        spec.file = file;
        spec.line = line;
        return addBreakpoint(spec, id);
    }
    virtual Result addDataBreakpoint(const DataBreakpointSpec& spec, std::uint32_t* id = nullptr) = 0;   // Paused only
    virtual Result removeBreakpoint(std::uint32_t id) = 0;
    virtual Result setBreakpointEnabled(std::uint32_t id, bool enabled) = 0;

    virtual Snapshot snapshot() const = 0;
    // Blocks until the state is Paused/Exited/Idle or the timeout passes; returns the latest snapshot.
    virtual Snapshot waitForStop(std::chrono::milliseconds timeout = kStopTimeout) = 0;
    virtual std::string console() const = 0;   // debuggee/debugger output so far

    // ---- inspection: legal only while Paused ----
    virtual Result selectThread(std::uint32_t engineId) = 0;   // snapshot stack follows; frame 0
    virtual Result selectFrame(std::uint32_t index) = 0;       // scope for locals/evaluate
    virtual Result locals(std::vector<Variable>& out) = 0;
    // Members/elements of a Variable::expression, at most maxChildren.
    virtual Result children(const std::string& expression, std::vector<Variable>& out, std::size_t maxChildren = kMaxChildren) = 0;
    virtual EvalResult evaluate(const std::string& expression) = 0;   // C++ syntax, current frame
    // An expression (evaluate, children, a breakpoint's condition) can call the program's functions, system() too: only for who may run anything there.
    virtual bool expressionsRunCode() const { return false; }
    virtual Result readMemory(std::uint64_t address, std::size_t length, std::vector<std::uint8_t>& out) = 0;
    virtual Result registers(std::vector<RegisterValue>& out) = 0;
    virtual Result modules(std::vector<ModuleInfo>& out) = 0;
    virtual Result threads(std::vector<ThreadInfo>& out) = 0;
    virtual Result disassemble(std::uint64_t address, std::uint32_t count, std::vector<std::string>& out) = 0;
    virtual std::string execute(const std::string& command) = 0;   // the debugger's own command, captured text

protected:
    IDebugSession() = default;
};

} // namespace dbg
