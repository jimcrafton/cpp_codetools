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

// Trap: a bob program's runtime trap or failed contract, about to end it.
enum class StopKind { None, InitialBreak, Breakpoint, Step, Break, Exception, ProcessExited, Trap };

struct SourceLocation {
    std::filesystem::path file;
    uint32_t line = 0;
    uint64_t address = 0;
};

struct StackFrame {
    uint32_t index = 0;
    uint64_t ip = 0;
    std::string function; // bob's names as the PDB has them: "Shape>>areaOf:scale:", "[] in main"
    std::string module;
    SourceLocation where;
    std::string language; // from the source file: "bob", "cpp", or "" without one
    bool external = false; // not the user's code: no source lines, the C runtime's startup, or bob's runtime
};

struct Variable {
    std::string name;
    std::string type;
    std::string value;
    std::string expression; // pass to IDebugSession::children()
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
    std::string symbols; // "pdb", "export", "deferred", "none"; "dwarf"; "" when the debugger doesn't say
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
    SourceLocation bound; // the first address; a line further down when the requested one has no code
    std::vector<uint64_t> addresses; // everywhere the line has code (a defer body, an inline function, a template)
    bool enabled = true;
    std::string note; // how it was placed when that is not plain: matched by file name alone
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
    bool breakOnBobTraps = true; // a bob program's runtime traps (an index out of range, an overflow, ...)
    bool breakOnBobContracts = true; // a failed `pre`, `post` or `check that:`
};

struct StopInfo {
    StopKind kind = StopKind::None;
    uint32_t breakpointId = 0;
    uint32_t exceptionCode = 0;
    bool firstChance = false;
    std::string text; // Trap: what the runtime will say ("index out of range"); Exception without a code: the signal's or the throw's name
};

struct Snapshot {
    uint64_t version = 0; // bumped on every change
    SessionState state = SessionState::Idle;
    StopInfo stop;
    std::optional<uint32_t> exitCode;
    // The program's process, from the first stop until it exits or is detached (its pid may be reused then); empty for a dump.
    // For a program on another computer it is the pid there: never look it up on this one.
    std::optional<uint32_t> processId;
    SourceLocation current; // the selected frame's: the top one, but the bob line that failed at a Trap
    uint32_t selectedFrame = 0; // where locals and evaluate look; a stop sets it
    uint64_t stops = 0; // counts stops, so two at one address can be told apart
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
    std::vector<std::string> environment;   // "NAME=value", all of it; empty: this process's (on a host: the debugger's)
    std::string host;   // the user's name for the computer that has exe and cwd, which are paths there; empty: this one
    bool terminalShown = false;   // the program's own terminal is in front of the user already
    std::string core;   // a core dump on the host, a full path: opened to look at, instead of starting exe. Without exe, the program is found from it
};

} // namespace dbg
