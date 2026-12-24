// codetools.on() and off(), and what running a script file sets up: the module's side of ScriptEvent.

#include <scripting/idehosts.h>

#include "scriptmoduleinternal.h"

#include <pybind11/eval.h>
#include <pybind11/stl.h>

#include <mutex>
#include <set>

namespace py = pybind11;

namespace scripting
{
    namespace
    {
        struct Listening
        {
            std::mutex mutex;
            std::set<std::string> events;
        };

        Listening& listening()
        {
            static Listening& instance = *new Listening();   // never destroyed, like the script thread that may use it
            return instance;
        }

        // Private names are the engine's (scriptconsole.cpp).
        constexpr const char* kEvents = R"PY(
_EVENTS = ("file_saved", "build_finished", "debugger_stopped", "folder_opened")
_handlers = []     # (event, handler, the script file that added it or None)
_file = None       # the script file that runs, or whose handler does
_restore = None

def _listening():
    _listen({event for event, _, _ in _handlers})

def on(event, handler=None):
    """on(event: str, handler: Callable | None = None) -> Callable

    Calls handler(value) after each event, in the background, once no other script runs. Without a handler it is a
    decorator. Events and their values: file_saved (the path), build_finished (a BuildState), debugger_stopped (a DebugStop),
    folder_opened (the path). Running a script file again first removes the handlers it added before."""
    if event not in _EVENTS:
        raise ValueError(f"no event {event!r}: there are {', '.join(_EVENTS)}")
    if handler is None:
        return lambda function: on(event, function)
    if not callable(handler):
        raise TypeError("the handler is not callable")
    _handlers.append((event, handler, _file))
    _listening()
    return handler

def off(event=None, handler=None):
    """off(event: str | None = None, handler: Callable | None = None) -> int

    Removes the handlers of an event, a handler, or with neither all of them. Returns how many."""
    kept = [h for h in _handlers if (event is not None and h[0] != event) or (handler is not None and h[1] != handler)]
    removed = len(_handlers) - len(kept)
    _handlers[:] = kept
    _listening()
    return removed

def _enter(file):
    global _file, _restore
    folder = _os.path.dirname(file)
    _restore = (_file, folder)
    _file = file
    _sys.path.append(folder)     # last: a script's json.py does not replace Python's

def _leave():
    global _file, _restore
    if _restore is not None:
        _file, folder = _restore
        _restore = None
        if folder in _sys.path:
            _sys.path.remove(folder)

def _begin_file(file, args):
    _handlers[:] = [h for h in _handlers if h[2] != file]
    _listening()
    # The modules beside the script are read again: they may have been edited since.
    beside = _os.path.normcase(_os.path.join(_os.path.dirname(file), ""))
    python = _os.path.normcase(_os.path.join(_sys.prefix, ""))
    for name, module in list(_sys.modules.items()):
        source = _os.path.normcase(getattr(module, "__file__", None) or "")
        if source.endswith(".py") and source.startswith(beside) and not source.startswith(python):
            del _sys.modules[name]
    _sys.argv = [file, *args]
    _enter(file)

def _end_file():
    _leave()
    _sys.argv = [""]

def _fire(event, value):
    for entry in list(_handlers):
        if entry[0] != event or entry not in _handlers:
            continue
        if entry[2] is not None:
            _enter(entry[2])
        try:
            entry[1](value)
        except Exception as error:     # the other handlers still get theirs
            _traceback.print_exception(type(error), error, error.__traceback__.tb_next)
        finally:
            _leave()
)PY";
    }

    bool scriptListensTo(const std::string& event)
    {
        std::lock_guard<std::mutex> lock(listening().mutex);
        return listening().events.count(event) != 0;
    }

    namespace detail
    {
        py::object eventValue(const ScriptEvent& event)
        {
            if (event.build)
            {
                return py::cast(*event.build);
            }
            if (event.stop)
            {
                return py::cast(*event.stop);
            }
            return py::cast(event.path);
        }

        void bindEvents(py::module_& module)
        {
            py::class_<DebugStop>(module, "DebugStop", "Where and why the debugger stopped.")
                .def_readonly("reason", &DebugStop::reason, "In words: \"breakpoint 1\", \"step\".")
                .def_readonly("file", &DebugStop::file, "Empty when the place has no source.")
                .def_readonly("line", &DebugStop::line, "0 when unknown.")
                .def_readonly("function", &DebugStop::function)
                .def("__repr__", [](const DebugStop& s) {
                    return "<codetools.DebugStop " + s.reason + (s.file.empty() ? "" : " " + s.file + ":" + std::to_string(s.line)) + ">";
                });
            module.attr("_listen") = py::cpp_function([](const std::set<std::string>& events) {
                std::lock_guard<std::mutex> lock(listening().mutex);
                listening().events = events;
            }, py::name("_listen"));
            for (const char* name : {"os", "sys", "traceback"})
            {
                module.attr(("_" + std::string(name)).c_str()) = py::module_::import(name);
            }
            py::exec(kEvents, module.attr("__dict__"));
        }
    }
}
