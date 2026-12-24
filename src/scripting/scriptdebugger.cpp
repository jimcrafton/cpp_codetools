// codetools.debug_*(): the debugger, through the debug_* commands MCP has too (src/dbg/service.cpp).

#include <scripting/idehosts.h>

#include "scriptmoduleinternal.h"

#include <pybind11/eval.h>
#include <pybind11/stl.h>

namespace py = pybind11;

namespace scripting::detail
{
    namespace
    {
        // The host never waits; these do, so Cancel stops them and the main thread stays free.
        constexpr const char* kFunctions = R"PY(
def _debug(name, **args):
    given = {key: value for key, value in args.items() if value is not None}
    return _tree(_debug_command(name, _json.dumps(given, ensure_ascii=False)))

def _moved(timeout):
    state = debug_wait(timeout)
    if "error" in state:
        raise Error(state["error"])
    return state

def _address(address):
    return hex(address) if isinstance(address, int) else address

def debug_state():
    """debug_state() -> dict

    What the debugger does: 'state' is idle, launching, running, paused or exited; also 'stop', 'current', 'stack' and
    'breakpoints'."""
    return _debug("debug_status")

def debug_wait(timeout=None):
    """debug_wait(timeout: float | None = None) -> dict

    Waits until the program stops or ends, at most timeout seconds, and returns debug_state()."""
    end = None if timeout is None else _time.monotonic() + timeout
    while True:
        state = debug_state()
        if state["state"] not in ("launching", "running") or (end is not None and _time.monotonic() >= end):
            return state
        _time.sleep(0.05)

def debug_start(exe="", args="", cwd="", timeout=None):
    """debug_start(exe: str = '', args: str = '', cwd: str = '', timeout: float | None = None) -> dict

    Debugs a program; without exe as F5 does: the selected target, built first. Like every function here that moves the
    program, it waits for the next stop (a breakpoint, an exception) or the end, at most timeout seconds, and returns
    debug_state(). Cancelling the script leaves the program as it is: debug_stop() ends it."""
    _start_debugging(exe, args, cwd)
    state = _moved(timeout)
    failed = _debug_start_error()
    if failed:
        raise Error(failed)
    return state

def debug_attach(pid, timeout=None):
    """debug_attach(pid: int, timeout: float | None = None) -> dict

    Attaches to a running program, which stops."""
    _debug("debug_attach", pid=pid)
    return _moved(timeout)

def debug_open_dump(path, timeout=None):
    """debug_open_dump(path: str, timeout: float | None = None) -> dict

    Opens a crash dump, to look at only."""
    _debug("debug_open_dump", path=_os.fspath(path))
    return _moved(timeout)

def debug_stop(detach=False):
    """debug_stop(detach: bool = False) -> dict

    Ends the program, or lets go of it."""
    return _debug("debug_stop", detach=detach)

def debug_continue(timeout=None):
    """debug_continue(timeout: float | None = None) -> dict"""
    _debug("debug_continue")
    return _moved(timeout)

def debug_step_over(timeout=None):
    """debug_step_over(timeout: float | None = None) -> dict"""
    _debug("debug_step_over")
    return _moved(timeout)

def debug_step_into(timeout=None):
    """debug_step_into(timeout: float | None = None) -> dict"""
    _debug("debug_step_into")
    return _moved(timeout)

def debug_step_out(timeout=None):
    """debug_step_out(timeout: float | None = None) -> dict"""
    _debug("debug_step_out")
    return _moved(timeout)

def debug_run_to(path, line, timeout=None):
    """debug_run_to(path: str, line: int, timeout: float | None = None) -> dict

    Continues to a line, unless something stops the program first. Its breakpoint is gone when this returns."""
    temporary = _debug("debug_run_to", file=_os.fspath(path), line=line).get("temporaryBreakpointId")
    try:
        _moved(timeout)
    finally:
        if temporary is not None:
            debug_remove_breakpoint(temporary)
    return debug_state()

def debug_break(timeout=None):
    """debug_break(timeout: float | None = None) -> dict

    Stops the running program, in a thread of the debugger's own: see debug_threads()."""
    _debug("debug_break")
    return _moved(timeout)

def debug_breakpoints():
    """debug_breakpoints() -> list[dict]"""
    return _debug("debug_list_breakpoints")["breakpoints"]

def debug_set_breakpoint(path, line, condition="", hit_count=0):
    """debug_set_breakpoint(path: str, line: int, condition: str = '', hit_count: int = 0) -> int

    Sets a breakpoint, before the program starts too, and returns its id. hit_count: stops at that hit."""
    return _debug("debug_set_breakpoint", file=_os.fspath(path), line=line, condition=condition, hitCount=hit_count)["id"]

def debug_set_data_breakpoint(address, size=4, access="write"):
    """debug_set_data_breakpoint(address: int | str, size: int = 4, access: str = 'write') -> int

    Stops when memory is written, or at access readwrite or execute. The program must be paused. Returns its id."""
    return _debug("debug_set_data_breakpoint", address=_address(address), size=size, access=access)["id"]

def debug_remove_breakpoint(id):
    """debug_remove_breakpoint(id: int) -> None"""
    _debug("debug_remove_breakpoint", id=id)

def debug_stack(max_frames=50):
    """debug_stack(max_frames: int = 50) -> list[dict]"""
    return _debug("debug_stack", maxFrames=max_frames)["stack"]

def debug_select_frame(index):
    """debug_select_frame(index: int) -> None

    The frame debug_locals() and debug_evaluate() look in."""
    _debug("debug_select_frame", index=index)

def debug_threads():
    """debug_threads() -> list[dict]"""
    return _debug("debug_threads")["threads"]

def debug_select_thread(id):
    """debug_select_thread(id: int) -> dict"""
    return _debug("debug_select_thread", id=id)

def debug_locals(depth=1, max_children=50):
    """debug_locals(depth: int = 1, max_children: int = 50) -> list[dict]

    The frame's variables with their values as text. depth: how far into their members, at most 4."""
    return _debug("debug_locals", depth=depth, maxChildren=max_children)["locals"]

def debug_children(expression, max_children=50):
    """debug_children(expression: str, max_children: int = 50) -> list[dict]

    The members or elements of a variable: its 'expression'."""
    return _debug("debug_children", expression=expression, maxChildren=max_children)["children"]

def debug_evaluate(expression):
    """debug_evaluate(expression: str) -> str

    A C++ expression's value in the selected frame, as text."""
    return _debug("debug_evaluate", expression=expression)["value"]

def debug_read_memory(address, length=64):
    """debug_read_memory(address: int | str, length: int = 64) -> bytes

    At most 4096 bytes."""
    dump = _debug("debug_read_memory", address=_address(address), length=length)["dump"]
    return b"".join(bytes.fromhex(line[17:65]) for line in dump.splitlines())

def debug_registers():
    """debug_registers() -> dict[str, int]"""
    return {r["name"]: int(r["value"], 16) for r in _debug("debug_registers")["registers"]}

def debug_disassemble(address=None, count=16):
    """debug_disassemble(address: int | str | None = None, count: int = 16) -> list[str]

    Instructions, from the current one unless told otherwise."""
    return _debug("debug_disassemble", address=_address(address), count=count)["instructions"]

def debug_modules():
    """debug_modules() -> list[dict]"""
    return _debug("debug_modules")["modules"]

def debug_output(lines=50):
    """debug_output(lines: int = 50) -> str

    The end of the program's debug output, at most 500 lines."""
    return _debug("debug_output", tail=lines)["text"]

def debug_execute(command):
    """debug_execute(command: str) -> str

    Runs a command of the debugger engine (cdb) and returns what it printed."""
    return _debug("debug_execute", command=command)["text"]
)PY";
    }

    void bindDebugger(py::module_& module)
    {
        defineGuarded(module, "_start_debugging", [](const py::object& exe, const std::string& args, const py::object& cwd) {
            const DebugStart start{pathArgument(exe), args, pathArgument(cwd)};
            callHost([&]() { needHost(ideHosts().debugger).startDebugging(start); });
        });
        defineGuarded(module, "_debug_start_error", []() { return callHost([]() { return needHost(ideHosts().debugger).debugStartError(); }); });
        defineGuarded(module, "_debug_command", [](const std::string& name, const std::string& arguments) {
            return callHost([&]() { return needHost(ideHosts().debugger).debugCommand(name, arguments); });
        });
        module.attr("_os") = py::module_::import("os");
        py::exec(kFunctions, module.attr("__dict__"));
    }
}
