// A debugger that speaks DAP, the Debug Adapter Protocol: lldb-dap or gdb, on this computer or on a host (docs/remote-host-plan.md, RH-4).
#pragma once

#include "dbg/dappipe.h"
#include "dbg/isession.h"
#include "dbg/programterminal.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace dbg {

// Differences from DebugSession: a core dump of its own system (LaunchOptions::core) instead of Windows' crash dumps, no execute data breakpoints; a program it launched can't be detached (it ends with the
// debugger); what the program prints is in console(), and it gets no input, unless it
// has a terminal (Options::terminal). The debugger may be on another computer, so nothing it says is
// trusted: no source file on a share, limited sizes.
class DapSession : public IDebugSession {
public:
    enum class Adapter { Lldb, Gdb };   // lldb-dap 20 or later; gdb 14 or later

    struct Options {
        Adapter adapter = Adapter::Lldb;
        // A new debugger, not started, for each launch and attach.
        std::function<std::unique_ptr<DapPipe>()> connect;
        // Between a file here and the debugger's name for it. Unset, or an empty result: the same name on both sides.
        std::function<std::string(const std::filesystem::path& file)> toHost;
        std::function<std::filesystem::path(const std::string& file)> toLocal;
        // lldb only: commands before it loads the program, also for a core dump.
        std::vector<std::string> initCommands;
        // A bob program built on Windows. gdb gets lost in its file names, so they are asked for as they were recorded; and it has no main,
        // so gdb's first stop is in bobMain.
        bool bob = false;
        // Where the program runs, for the first launch; its end is always said. Unset: without a terminal.
        std::shared_ptr<ProgramTerminal> terminal;
    };

    explicit DapSession(Options options);
    ~DapSession() override;

    // options.args is split as a shell does it (quotes, backslashes). symbolPath is Windows' only.
    Result launch(const LaunchOptions& options) override;
    Result attach(std::uint32_t pid, const paths::SymbolPath& symbolPath = {}) override;
    Result openDump(const paths::CheckedPath& dump, const paths::SymbolPath& symbolPath = {}) override;
    void terminate() override;
    Result detach() override;

    Result breakNow() override;
    // Only breakOnCpp: the others are Windows' and bob's.
    void setExceptionPolicy(const ExceptionPolicy& policy) override;

    Result resume() override;
    Result stepOver() override;
    Result stepInto() override;
    Result stepOut() override;

    using IDebugSession::addBreakpoint;
    Result addBreakpoint(const BreakpointSpec& spec, std::uint32_t* id = nullptr) override;
    Result addDataBreakpoint(const DataBreakpointSpec& spec, std::uint32_t* id = nullptr) override;   // gone when the program is
    Result removeBreakpoint(std::uint32_t id) override;
    Result setBreakpointEnabled(std::uint32_t id, bool enabled) override;

    Snapshot snapshot() const override;
    Snapshot waitForStop(std::chrono::milliseconds timeout = kStopTimeout) override;
    std::string console() const override;

    Result selectThread(std::uint32_t engineId) override;
    Result selectFrame(std::uint32_t index) override;
    Result locals(std::vector<Variable>& out) override;
    Result children(const std::string& expression, std::vector<Variable>& out, std::size_t maxChildren = kMaxChildren) override;
    // gdb doesn't call the program's functions for it; lldb does.
    EvalResult evaluate(const std::string& expression) override;
    bool expressionsRunCode() const override;
    Result readMemory(std::uint64_t address, std::size_t length, std::vector<std::uint8_t>& out) override;
    Result registers(std::vector<RegisterValue>& out) override;
    Result modules(std::vector<ModuleInfo>& out) override;
    Result threads(std::vector<ThreadInfo>& out) override;
    Result disassemble(std::uint64_t address, std::uint32_t count, std::vector<std::string>& out) override;
    // Can run any program there (gdb's `shell`, lldb's `platform shell`): for the user, or what may do as much.
    std::string execute(const std::string& command) override;

    // A command line's words. False: a quote isn't closed.
    static bool splitArguments(const std::string& line, std::vector<std::string>& out);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dbg
