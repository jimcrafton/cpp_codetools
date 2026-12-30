#pragma once

#include "dbg/isession.h"

#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace dbg {

// Microsoft's debugger engine (dbgeng), for programs on this computer. All its calls happen on a private engine thread.
class DebugSession : public IDebugSession {
public:
    DebugSession();
    ~DebugSession() override;

    Result launch(const LaunchOptions& options) override;
    // Every session also adds the folder of each module's recorded PDB path when that is on a local drive; any other
    // recorded path is never followed and gets one console line instead (docs/ide-mcp-security.md §2).
    Result attach(uint32_t pid, const paths::SymbolPath& symbolPath = {}) override;
    Result openDump(const paths::CheckedPath& dump, const paths::SymbolPath& symbolPath = {}) override;
    void terminate() override;
    Result detach() override;

    // The break arrives in an injected thread: see selectThread().
    Result breakNow() override;
    void setExceptionPolicy(const ExceptionPolicy& policy) override;

    Result resume() override;
    // Steps from a source line never end in code without source or in bob's runtime: into goes on to the next function
    // with source (or the next line), over and out to the nearest caller with source, or on when there is none.
    Result stepOver() override;
    Result stepInto() override;
    Result stepOut() override;

    // Breakpoints set before a launch are applied at the initial break. One covers every address of its line in every
    // module whose source has that full path (by file name alone when no module has it: see BreakpointInfo::note); a line without code moves to the next one with code in the same function.
    // Modules are looked at again as they load and unload. Condition and hit count are the breakpoint's, not an address's.
    using IDebugSession::addBreakpoint;
    Result addBreakpoint(const BreakpointSpec& spec, uint32_t* id = nullptr) override;
    Result addDataBreakpoint(const DataBreakpointSpec& spec, uint32_t* id = nullptr) override;
    Result removeBreakpoint(uint32_t id) override;
    Result setBreakpointEnabled(uint32_t id, bool enabled) override;

    Snapshot snapshot() const override;
    Snapshot waitForStop(std::chrono::milliseconds timeout = kStopTimeout) override;
    std::string console() const override;

    Result selectThread(uint32_t engineId) override;
    Result selectFrame(uint32_t index) override;
    Result locals(std::vector<Variable>& out) override;
    // NatVis-rendered through dx.
    Result children(const std::string& expression, std::vector<Variable>& out, size_t maxChildren = kMaxChildren) override;
    EvalResult evaluate(const std::string& expression) override;
    Result readMemory(uint64_t address, size_t length, std::vector<uint8_t>& out) override;
    Result registers(std::vector<RegisterValue>& out) override;
    Result modules(std::vector<ModuleInfo>& out) override;
    Result threads(std::vector<ThreadInfo>& out) override;
    Result disassemble(uint64_t address, uint32_t count, std::vector<std::string>& out) override;
    std::string execute(const std::string& command) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dbg
