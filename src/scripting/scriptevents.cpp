// codetools.on() and off(), and what running a script file sets up: the module's side of ScriptEvent.

#include <scripting/idehosts.h>

#include "scriptmoduleinternal.h"

#include <pybind11/eval.h>
#include <pybind11/stl.h>

#include <algorithm>
#include <mutex>
#include <vector>

namespace py = pybind11;

namespace scripting
{
    namespace
    {
        // The handlers without their functions, which are Python's (_functions): listing and removing them needs no GIL, so the
        // window never waits for a script that holds it.
        struct Registry
        {
            std::mutex mutex;
            std::vector<ScriptHandler> handlers;
            unsigned long long lastId = 0;
            unsigned long long version = 0;
        };

        Registry& registry()
        {
            static Registry& instance = *new Registry();   // never destroyed, like the script thread that may use it
            return instance;
        }

        // Private names are the engine's (scriptconsole.cpp).
        constexpr const char* kEvents = R"PY(
_EVENTS = ("file_saved", "build_finished", "debugger_stopped", "folder_opened")
_functions = {}    # a handler's id -> what it calls; may still hold removed ones
_file = ""         # the script file that runs, or whose handler does
_restore = None
_run = 0           # the number of the run
_mcp = False       # it is run_script's
_thread_id = None  # the thread it is on
_finder = None     # of an MCP run
_aside = {}        # the user's scripts' modules, while an MCP run has its own

def _prune():
    for id in _functions.keys() - {h._id for h in handlers()}:
        del _functions[id]

def on(event, handler=None):
    """on(event: str, handler: Callable | None = None) -> Callable

    Calls handler(value) after each event, in the background, once no other script runs. Without a handler it is a
    decorator. Events and their values: file_saved (the path), build_finished (a BuildState), debugger_stopped (a DebugStop),
    folder_opened (the path). Running a script file again first removes the handlers it added before. A handler of a script file
    goes when another folder opens (one for folder_opened stays, unless the file is in the old folder's .codetools/scripts), and
    one added by run_script goes when that run ends. Only from the script's own thread, while it runs."""
    if event not in _EVENTS:
        raise ValueError(f"no event {event!r}: there are {', '.join(_EVENTS)}")
    if handler is None:
        return lambda function: on(event, function)
    if not callable(handler):
        raise TypeError("the handler is not callable")
    if _threading.get_ident() != _thread_id:
        raise RuntimeError("codetools.on() works on the script's own thread only, while the script runs")
    _prune()
    name = getattr(handler, "__qualname__", None) or type(handler).__qualname__
    _functions[_add(event, " ".join(str(name).split())[:80], _file, _mcp, _run)] = handler
    return handler

def off(event=None, handler=None):
    """off(event: str | None = None, handler: Callable | None = None) -> int

    Removes the handlers of an event, a handler, or with neither all of them. Returns how many."""
    gone = [h._id for h in handlers() if (event is None or h.event == event) and (handler is None or _functions.get(h._id) == handler)]
    removed = sum(_remove(id) for id in gone)
    _prune()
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

def _take_modules(folder):
    # Forgets the modules scripts imported from the folder (all of them for ""), and returns them. Python's own stay.
    python = _os.path.normcase(_os.path.join(_sys.prefix, ""))
    taken = {}
    for name, module in list(_sys.modules.items()):
        source = getattr(module, "__file__", None)
        if source is None:     # a folder without an __init__.py
            source = next((_os.path.join(place, "") for place in getattr(getattr(module, "__path__", None), "_path", ())), "")
        elif not source.endswith(".py"):
            continue
        source = _os.path.normcase(source)
        if source and source.startswith(folder) and not source.startswith(python):
            taken[name] = module
    for name in taken:
        del _sys.modules[name]
    return taken

class _Recorded(_machinery.SourceFileLoader):
    # Runs the text the user was asked about: not what is on disk now, nor bytecode beside it.
    def __init__(self, name, path, source):
        super().__init__(name, path)
        self._source = source
    def get_code(self, name):
        return self.source_to_code(self._source, self.path)

class _Finder:
    # From the script's folder, imports only what was recorded when the user was asked.
    def __init__(self, folder, modules):
        self._folder = folder
        self._modules = {_os.path.normcase(_os.path.abspath(path)): text for path, text in modules.items()}
    def find_spec(self, name, path=None, target=None):
        spec = _machinery.PathFinder.find_spec(name, path, target)
        if spec is None or not spec.has_location:
            return spec
        place = _os.path.normcase(_os.path.abspath(spec.origin))
        if not place.startswith(self._folder):
            return spec
        if place not in self._modules:
            raise ImportError(f"{spec.origin} was not there to import when the user was asked about this run, so it is refused",
                              name=name, path=spec.origin)
        spec.loader = _Recorded(spec.name, spec.origin, self._modules[place])
        return spec

def _begin_run(file, args, modules):
    # file: "" for the console and handlers. modules: {path: text} for an MCP run, else None.
    global _run, _mcp, _finder, _aside
    _run += 1
    _prune()
    if not file:
        return
    folder = _os.path.normcase(_os.path.join(_os.path.dirname(file), ""))
    _mcp = modules is not None
    if _mcp:
        _aside = _take_modules("")
        _finder = _Finder(folder, modules)
        # Before the finder of files, after those of Python's built-in modules.
        _sys.meta_path.insert(_sys.meta_path.index(_machinery.PathFinder) if _machinery.PathFinder in _sys.meta_path else 0, _finder)
    else:
        for h in handlers():
            if h._file == file and not h._mcp:
                _remove(h._id)
        _take_modules(folder)     # read again: they may have been edited since
    _machinery.PathFinder.invalidate_caches()
    _sys.argv = [file, *args]
    _enter(file)

def _end_run():
    global _mcp, _thread_id, _finder, _aside
    _thread_id = None
    if _mcp:
        if _finder in _sys.meta_path:
            _sys.meta_path.remove(_finder)
        _finder = None
        _take_modules("")
        _sys.modules.update(_aside)
        _aside = {}
        for h in handlers():
            if h._mcp and h._run == _run:
                _remove(h._id)
        _mcp = False
    if _file:
        _sys.argv = [""]
    _leave()
    _prune()

def _fire(event, value):
    for h in handlers():
        function = _functions.get(h._id)
        if h.event != event or function is None or not any(other._id == h._id for other in handlers()):
            continue
        if h._file:
            _enter(h._file)
        try:
            function(value)
        except Exception as error:     # the other handlers still get theirs
            _traceback.print_exception(type(error), error, error.__traceback__.tb_next)
        finally:
            _leave()
)PY";
    }

    bool scriptListensTo(const std::string& event)
    {
        std::lock_guard<std::mutex> lock(registry().mutex);
        const std::vector<ScriptHandler>& all = registry().handlers;
        return std::any_of(all.begin(), all.end(), [&event](const ScriptHandler& handler) { return handler.event == event; });
    }

    std::vector<ScriptHandler> scriptHandlers()
    {
        std::lock_guard<std::mutex> lock(registry().mutex);
        return registry().handlers;
    }

    std::size_t removeScriptHandlers(const std::function<bool(const ScriptHandler&)>& which)
    {
        std::lock_guard<std::mutex> lock(registry().mutex);
        std::vector<ScriptHandler>& all = registry().handlers;
        const auto from = std::remove_if(all.begin(), all.end(), which);
        const std::size_t removed = static_cast<std::size_t>(all.end() - from);
        all.erase(from, all.end());
        registry().version += removed == 0 ? 0 : 1;
        return removed;
    }

    unsigned long long scriptHandlersVersion()
    {
        std::lock_guard<std::mutex> lock(registry().mutex);
        return registry().version;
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
            py::class_<ScriptHandler>(module, "Handler", "A handler given to on(), as handlers() lists it.")
                .def_readonly("event", &ScriptHandler::event)
                .def_readonly("function", &ScriptHandler::function, "Its name.")
                .def_property_readonly("source", &ScriptHandler::source, "Who added it: \"console\", the script file's path, or \"run_script\".")
                .def_readonly("_id", &ScriptHandler::id)
                .def_readonly("_file", &ScriptHandler::file)
                .def_readonly("_mcp", &ScriptHandler::fromMcp)
                .def_readonly("_run", &ScriptHandler::run)
                .def("__repr__", [](const ScriptHandler& h) {
                    return "<codetools.Handler " + h.event + " " + h.function + " (" + h.source() + ")>";
                });
            module.def("handlers", &scriptHandlers, "The handlers on() added, oldest first.");
            module.def("_add", [](const std::string& event, const std::string& function, const std::string& file, bool fromMcp,
                                  unsigned long long run) {
                std::lock_guard<std::mutex> lock(registry().mutex);
                registry().handlers.push_back({++registry().lastId, event, function, file, fromMcp, run});
                ++registry().version;
                return registry().lastId;
            });
            module.def("_remove", [](unsigned long long id) {
                return removeScriptHandlers([id](const ScriptHandler& handler) { return handler.id == id; });
            });
            for (const char* name : {"os", "sys", "threading", "traceback"})
            {
                module.attr(("_" + std::string(name)).c_str()) = py::module_::import(name);
            }
            module.attr("_machinery") = py::module_::import("importlib.machinery");
            py::exec(kEvents, module.attr("__dict__"));
        }
    }
}
