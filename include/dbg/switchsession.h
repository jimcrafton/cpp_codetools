// The debugger of the IDE: Windows' own, or for a while the one a program on a host is debugged with (docs/remote-host-plan.md, RH-4).
#pragma once

#include "dbg/isession.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace dbg {

// Stays in place while the debugger behind it changes, so the panels, MCP and Python keep one session. Only launchOn() leaves the home
// session; launch(), attach() and openDump() go back to it. The source breakpoints and the exception policy go along; breakpoint ids may be
// others then. snapshot().version and stops only grow.
class SwitchSession : public IDebugSession {
public:
    explicit SwitchSession(std::unique_ptr<IDebugSession> home);
    ~SwitchSession() override;

    // Launches with `other`, which stays the current one after the program has ended. Fails while something is debugged. A breakpoint whose
    // condition may run commands there (expressionsRunCode()) waits at home; heldBack() counts those.
    Result launchOn(std::unique_ptr<IDebugSession> other, const LaunchOptions& options);
    std::size_t heldBack() const;
    // What is debugged is debugged by the home session.
    bool isHome() const;

    Result launch(const LaunchOptions& options) override;
    Result attach(std::uint32_t pid, const paths::SymbolPath& symbolPath = {}) override;
    Result openDump(const paths::CheckedPath& dump, const paths::SymbolPath& symbolPath = {}) override;
    void terminate() override;
    Result detach() override;

    Result breakNow() override;
    void setExceptionPolicy(const ExceptionPolicy& policy) override;

    Result resume() override;
    Result stepOver() override;
    Result stepInto() override;
    Result stepOut() override;

    using IDebugSession::addBreakpoint;
    Result addBreakpoint(const BreakpointSpec& spec, std::uint32_t* id = nullptr) override;
    Result addDataBreakpoint(const DataBreakpointSpec& spec, std::uint32_t* id = nullptr) override;
    Result removeBreakpoint(std::uint32_t id) override;
    Result setBreakpointEnabled(std::uint32_t id, bool enabled) override;

    Snapshot snapshot() const override;
    Snapshot waitForStop(std::chrono::milliseconds timeout = kStopTimeout) override;
    std::string console() const override;

    Result selectThread(std::uint32_t engineId) override;
    Result selectFrame(std::uint32_t index) override;
    Result locals(std::vector<Variable>& out) override;
    Result children(const std::string& expression, std::vector<Variable>& out, std::size_t maxChildren = kMaxChildren) override;
    EvalResult evaluate(const std::string& expression) override;
    bool expressionsRunCode() const override;
    Result readMemory(std::uint64_t address, std::size_t length, std::vector<std::uint8_t>& out) override;
    Result registers(std::vector<RegisterValue>& out) override;
    Result modules(std::vector<ModuleInfo>& out) override;
    Result threads(std::vector<ThreadInfo>& out) override;
    Result disassemble(std::uint64_t address, std::uint32_t count, std::vector<std::string>& out) override;
    std::string execute(const std::string& command) override;

private:
    struct Current {
        std::shared_ptr<IDebugSession> session;   // whoever calls it keeps it alive
        std::uint64_t version = 0;                // added to its own
        std::uint64_t stops = 0;
    };

    Current current() const;
    static Snapshot shown(const Current& from, Snapshot snapshot);
    // changing_ is held. False: something is debugged.
    bool change(std::shared_ptr<IDebugSession> to);
    template <typename Call>
    Result atHome(Call call);

    const std::shared_ptr<IDebugSession> home_;
    std::mutex changing_;   // one change of the session or its breakpoints at a time
    ExceptionPolicy policy_;
    std::vector<BreakpointInfo> held_;
    mutable std::mutex mutex_;   // current_ and heldBack_, for a moment only
    Current current_;
    std::size_t heldBack_ = 0;
};

} // namespace dbg
