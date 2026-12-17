// dbg - native C++ debugger on Microsoft's debugger engine (dbgeng). Public headers are std-only.
// See debugger-plan.md.
#pragma once

#include <paths/paths.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace dbg {

enum class SessionState { Idle, Launching, Running, Paused, Exited };

enum class StopKind { None, InitialBreak, Breakpoint, Step, Break, Exception, ProcessExited };

struct SourceLocation {
    std::filesystem::path file;
    uint32_t line = 0;
    uint64_t address = 0;
};

struct StackFrame {
    uint32_t index = 0;
    uint64_t ip = 0;
    std::string function;
    std::string module;
    SourceLocation where;
};

struct Variable {
    std::string name;
    std::string type;
    std::string value;
    std::string expression; // pass to DebugSession::children()
    bool hasChildren = false;
};

struct EvalResult {
    bool ok = false;
    std::string type;
    std::string value;
    std::string error;
};

struct RegisterValue {
    std::string name;
    uint64_t value = 0;
};

struct ModuleInfo {
    std::string name;
    std::filesystem::path image;
    uint64_t base = 0;
    uint64_t size = 0;
    std::string symbols; // "pdb", "export", "deferred", "none"
};

struct ThreadInfo {
    uint32_t engineId = 0;
    uint32_t systemId = 0;
    bool current = false;
};

enum class BreakpointKind { Source, Data };

enum class DataAccess { Write, ReadWrite, Execute };

struct BreakpointSpec {
    std::filesystem::path file;
    uint32_t line = 0;
    std::string condition; // C++ expression evaluated in the frame at the hit; empty = always
    uint32_t hitCount = 0; // stop on the Nth hit; 0 = every hit
};

struct DataBreakpointSpec {
    uint64_t address = 0;
    uint32_t size = 4; // 1, 2, 4 or 8
    DataAccess access = DataAccess::Write;
};

struct BreakpointInfo {
    uint32_t id = 0;
    BreakpointKind kind = BreakpointKind::Source;
    SourceLocation requested;
    SourceLocation bound;
    std::string condition;
    uint32_t hitCount = 0;
    uint32_t size = 0; // data breakpoints
    bool pending = true; // not resolved to an address (yet)
};

// What stops the target. Breakpoints, steps, second-chance exceptions and the serious first-chance ones
// (access violation, divide by zero, illegal instruction, stack overflow) always stop.
struct ExceptionPolicy {
    bool breakOnCpp = false; // first-chance C++ throw (0xE06D7363)
    bool breakOnOtherFirstChance = false;
};

struct StopInfo {
    StopKind kind = StopKind::None;
    uint32_t breakpointId = 0;
    uint32_t exceptionCode = 0;
    bool firstChance = false;
};

struct Snapshot {
    uint64_t version = 0; // bumped on every change
    SessionState state = SessionState::Idle;
    StopInfo stop;
    std::optional<uint32_t> exitCode;
    SourceLocation current; // top frame
    std::vector<StackFrame> stack;
    std::vector<BreakpointInfo> breakpoints;
    std::string error; // last launch/command failure
};

struct Result {
    bool ok = true;
    std::string error;
    static Result fail(std::string message) { return Result{false, std::move(message)}; }
};

struct LaunchOptions {
    std::filesystem::path exe;
    std::string args;
    std::filesystem::path cwd;
    paths::SymbolPath symbolPath; // empty: the exe's folder
    std::vector<std::string> environment;   // "NAME=value", all of it; empty: this process's
};

} // namespace dbg
