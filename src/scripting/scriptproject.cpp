// codetools.build(), the project's CMake files and its classes: the module's side of scripting/idehosts.h.

#include <scripting/idehosts.h>

#include "scriptmoduleinternal.h"

#include <pybind11/eval.h>
#include <pybind11/stl.h>

namespace py = pybind11;

namespace scripting::detail
{
    namespace
    {
        std::string actionWord(const BuildState& state)
        {
            std::string word = state.action;
            for (char& c : word)
            {
                c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
            }
            return word;
        }

        void bindBuildData(py::module_& module)
        {
            py::class_<BuildState>(module, "BuildState", "The build that runs, or the last one.")
                .def_readonly("running", &BuildState::running)
                .def_property_readonly("action", &actionWord, "configure, build, rebuild or clean: what build() takes.")
                .def_readonly("preset", &BuildState::preset)
                .def_readonly("target", &BuildState::target, "Empty for all.")
                .def_readonly("build_dir", &BuildState::buildDir)
                .def_readonly("finished", &BuildState::hasRun, "Whether one has finished since the folder was opened; the rest is about it.")
                .def_readonly("succeeded", &BuildState::succeeded)
                .def_readonly("cancelled", &BuildState::cancelled)
                .def_readonly("exit_code", &BuildState::exitCode)
                .def_readonly("seconds", &BuildState::seconds)
                .def_readonly("errors", &BuildState::errors)
                .def_readonly("warnings", &BuildState::warnings)
                .def_readonly("summary", &BuildState::summary)
                .def("__repr__", [](const BuildState& s) {
                    return "<codetools.BuildState " + s.preset + ": " + (s.running ? actionWord(s) + " running" : s.summary) + ">";
                });
            py::class_<BuildPreset>(module, "Preset", "A way to build the folder: a CMake preset, a bob profile.")
                .def_readonly("id", &BuildPreset::id)
                .def_readonly("name", &BuildPreset::name)
                .def_readonly("build_dir", &BuildPreset::buildDir)
                .def_readonly("generator", &BuildPreset::generator)
                .def("__repr__", [](const BuildPreset& p) { return "<codetools.Preset " + p.id + ">"; });
            py::class_<BuildTarget>(module, "Target", "Something the selected preset builds.")
                .def_readonly("name", &BuildTarget::name)
                .def_readonly("type", &BuildTarget::type)
                .def_readonly("kind", &BuildTarget::kind)
                .def_readonly("artifact", &BuildTarget::artifact, "The built file; empty for none.")
                .def("__repr__", [](const BuildTarget& t) { return "<codetools.Target " + t.name + ">"; });
            py::class_<CMakeEditResult>(module, "CMakeEdit", "What an edit of a CMake file did.")
                .def_readonly("status", &CMakeEditResult::status, "changed, or unchanged when there was nothing to do")
                .def_readonly("applied", &CMakeEditResult::applied, "False for a dry run.")
                .def_readonly("reason", &CMakeEditResult::reason)
                .def_readonly("file", &CMakeEditResult::file)
                .def_readonly("line", &CMakeEditResult::line)
                .def("__repr__", [](const CMakeEditResult& r) {
                    return "<codetools.CMakeEdit " + r.status + " " + r.file + ":" + std::to_string(r.line) + ">";
                });
        }

        CMakeEditResult editCMake(CMakeEdit::Kind kind, const std::string& target, const std::string& item, const std::string& scope, bool dryRun)
        {
            return callHost([&]() {
                const CMakeEditResult result = needHost(ideHosts().cmake).editCMake({kind, target, item, scope}, dryRun);
                if (result.status == "refused" || (result.status == "changed" && !dryRun && !result.applied))
                {
                    throw HostError(result.reason);
                }
                if (result.applied && ideHosts().undo != nullptr)
                {
                    ideHosts().undo->scriptEdited(result.file, result.before, result.after);
                }
                return result;
            });
        }

        // What waits is Python: Cancel stops it between two looks, and the main thread stays free meanwhile.
        constexpr const char* kWaiting = R"PY(
def wait_for_build(timeout=None):
    """wait_for_build(timeout: float | None = None) -> codetools.BuildState

    Waits until no build runs, at most timeout seconds, and returns its state."""
    end = None if timeout is None else _time.monotonic() + timeout
    while True:
        state = build_state()
        if not state.running or (end is not None and _time.monotonic() >= end):
            return state
        _time.sleep(0.05)

def build(target="", action="build", preset="", wait=True):
    """build(target: str = '', action: str = 'build', preset: str = '', wait: bool = True) -> codetools.BuildState

    Saves the documents and builds target (default: the selected one; 'all' for everything). action: build, rebuild,
    clean or configure. Cancelling the script leaves the build running: cancel_build() stops it."""
    _start_build(action, preset, target)
    return wait_for_build() if wait else build_state()

def configure(preset="", wait=True):
    """configure(preset: str = '', wait: bool = True) -> codetools.BuildState

    Configures the selected preset, or selects another first."""
    return build(action="configure", preset=preset, wait=wait)

def _tree(text):
    tree = _json.loads(text)
    tree.pop("ok", None)
    return tree

def cmake_target(name):
    """cmake_target(name: str) -> dict

    Where a CMake target is declared, its sources and what it links, from the last configure."""
    return _tree(_cmake_target(name))

def find_classes(filter="", limit=50):
    """find_classes(filter: str = '', limit: int = 50) -> dict

    The folder's classes whose qualified name contains filter, in any case."""
    return _tree(_find_classes(filter, limit))

def class_info(name, inherited=False):
    """class_info(name: str, inherited: bool = False) -> dict

    A class's bases, members and problems. name: qualified, or plain when only one class has it."""
    return _tree(_class_info(name, inherited))

def class_relations(name, depth=1):
    """class_relations(name: str, depth: int = 1) -> dict

    What a class inherits, holds and refers to, and what does so to it, up to depth steps out."""
    return _tree(_class_relations(name, depth))

def edit_classes(operations, wait=30):
    """edit_classes(operations: list[dict], wait: float = 30) -> dict

    Changes classes: operations as the class_edit MCP tool takes them, all or nothing. Waits up to wait seconds for the
    edit's checks, and returns the operations in words, the files changed and the problems found."""
    id, done, files = _edit_classes(_json.dumps({"operations": operations}))
    end = _time.monotonic() + wait
    while True:
        running, problems = _class_checks(id)
        if not running or _time.monotonic() >= end:
            return {"operations": done, "files": files, "problems": problems, "checks_running": running}
        _time.sleep(0.05)
)PY";
    }

    void bindProject(py::module_& module)
    {
        bindBuildData(module);
        defineGuarded(module, "build_state", []() { return callHost([]() { return needHost(ideHosts().build).buildState(); }); },
                      "The build that runs, or the last one.");
        defineGuarded(module, "presets", []() { return callHost([]() { return needHost(ideHosts().build).buildSetup().presets; }); },
                      "The ways the open folder can be built.");
        defineGuarded(module, "targets", []() { return callHost([]() { return needHost(ideHosts().build).buildSetup().targets; }); },
                      "What the selected preset builds; empty before it is configured.");
        defineGuarded(module, "select_build", [](const std::string& preset, const std::string& target) {
            callHost([&]() { needHost(ideHosts().build).selectBuild(preset, target); });
        }, py::arg("preset") = "", py::arg("target") = "", "Selects a preset, a target or both, as the Build panel does.");
        defineGuarded(module, "cancel_build", []() { callHost([]() { needHost(ideHosts().build).cancelBuild(); }); },
                      "Stops the build that runs. Does not wait for it.");
        defineGuarded(module, "build_output", [](std::size_t maxLines) {
            return callHost([&]() { return needHost(ideHosts().build).buildOutput(maxLines).text; });
        }, py::arg("max_lines") = 200, "The end of the running or last build's output.");
        defineGuarded(module, "_start_build", [](const std::string& action, const std::string& preset, const std::string& target) {
            callHost([&]() { needHost(ideHosts().build).startBuild(action, preset, target); });
        });

        using Kind = CMakeEdit::Kind;
        defineGuarded(module, "add_source", [](const std::string& target, const py::object& path, bool dryRun) {
            return editCMake(Kind::AddSource, target, pathArgument(path), {}, dryRun);
        }, py::arg("target"), py::arg("path"), py::arg("dry_run") = false,
            "Adds a source file to a target's CMake file. configure() makes the build see it.");
        defineGuarded(module, "remove_source", [](const std::string& target, const py::object& path, bool dryRun) {
            return editCMake(Kind::RemoveSource, target, pathArgument(path), {}, dryRun);
        }, py::arg("target"), py::arg("path"), py::arg("dry_run") = false, "Removes a source file from a target's CMake file.");
        defineGuarded(module, "add_link", [](const std::string& target, const std::string& item, const std::string& scope, bool dryRun) {
            return editCMake(Kind::AddLink, target, item, scope, dryRun);
        }, py::arg("target"), py::arg("item"), py::arg("scope") = "private", py::arg("dry_run") = false,
            "Links a library to a target. scope: private, public or interface.");
        defineGuarded(module, "remove_link", [](const std::string& target, const std::string& item, bool dryRun) {
            return editCMake(Kind::RemoveLink, target, item, {}, dryRun);
        }, py::arg("target"), py::arg("item"), py::arg("dry_run") = false, "Removes a library from a target's links.");
        defineGuarded(module, "_cmake_target", [](const std::string& name) {
            return callHost([&]() { return needHost(ideHosts().cmake).cmakeTarget(name); });
        });

        defineGuarded(module, "_find_classes", [](const std::string& filter, std::size_t limit) {
            return callHost([&]() { return needHost(ideHosts().classes).findClasses(filter, limit); });
        });
        defineGuarded(module, "_class_info", [](const std::string& name, bool inherited) {
            return callHost([&]() { return needHost(ideHosts().classes).classInfo(name, inherited); });
        });
        defineGuarded(module, "_class_relations", [](const std::string& name, std::size_t depth) {
            return callHost([&]() { return needHost(ideHosts().classes).classRelations(name, depth); });
        });
        defineGuarded(module, "_edit_classes", [](const std::string& request) {
            const ClassEditResult result = callHost([&]() {
                ClassEditResult done = needHost(ideHosts().classes).editClasses(request, "Python");
                if (ideHosts().undo != nullptr && done.id != 0)
                {
                    done.id = ideHosts().undo->scriptEditedClasses();
                }
                return done;
            });
            return py::make_tuple(result.id, result.operations, result.files);
        });
        defineGuarded(module, "_class_checks", [](unsigned long long id) {
            const ClassChecks checks = callHost([&]() { return needHost(ideHosts().classes).classChecks(id); });
            return py::make_tuple(checks.running, checks.problems);
        });

        module.attr("_time") = py::module_::import("time");
        module.attr("_json") = py::module_::import("json");
        py::exec(kWaiting, module.attr("__dict__"));
    }
}
