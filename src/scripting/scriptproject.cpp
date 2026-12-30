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
                .def_readonly("host", &BuildState::host, "The remote host the builds run on; empty for this computer.")
                .def_readonly("build_dir", &BuildState::buildDir, "On that host.")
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
                if (result.applied)
                {
                    scriptEdited({result.file, result.before, result.after});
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
    id, done, files = _edit_classes(_json.dumps({"operations": operations}, ensure_ascii=False))
    end = _time.monotonic() + wait
    while True:
        running, problems = _class_checks(id)
        if not running or _time.monotonic() >= end:
            return {"operations": done, "files": files, "problems": problems, "checks_running": running}
        _time.sleep(0.05)

def _symbol(start, timeout):
    id = start()
    end = _time.monotonic() + timeout
    while not _symbol_ready(id):
        if _time.monotonic() >= end:
            raise Error("the search is still running")
        _time.sleep(0.02)
    return id

def references(path, line=0, column=0, name="", timeout=120):
    """references(path: str, line: int = 0, column: int = 0, name: str = '', timeout: float = 120) -> dict

    Every use of the C++ or bob symbol at a place (line and column from 1), or of the first symbol called name in the file
    (on line, if given): 'name', 'count', 'references' (file, line, column, kind, text) and 'notSearched'."""
    return _tree(_symbol_answer(_symbol(lambda: _start_references(str(path), line, column, name), timeout)))

def workspace_symbols(query, limit=50, timeout=120):
    """workspace_symbols(query: str, limit: int = 50, timeout: float = 120) -> dict

    The folder's C++ and bob declarations whose name fits query, its letters in order ('cmpUnit' finds CompletionUnit), the
    best first: 'count', 'symbols' (name, kind, file, line, column) and, while files are still being read, 'note'."""
    return _tree(_symbol_answer(_symbol(lambda: _start_symbols(query, limit), timeout)))

def find_in_files(text, files="", match_case=False, whole_word=False, regex=False, limit=200, timeout=120):
    """find_in_files(text: str, files: str = '', match_case: bool = False, whole_word: bool = False, regex: bool = False, limit: int = 200, timeout: float = 120) -> dict

    Text in the folder's files, open documents with their unsaved edits: 'count', 'files', 'searched', 'matches' (file, line,
    column, text; limit at most, 500 at the most) and 'skipped'. files: '*.h; *.cpp; !tests/**'. regex: ECMAScript, by line."""
    return _tree(_symbol_answer(_symbol(lambda: _start_file_search(text, files, match_case, whole_word, regex, limit), timeout)))

def rename(path, new_name, line=0, column=0, name="", wait=30, timeout=120):
    """rename(path: str, new_name: str, line: int = 0, column: int = 0, name: str = '', wait: float = 30, timeout: float = 120) -> dict

    Renames the symbol at every use, as one undo step; which one, as references() takes it. Waits up to wait seconds for the
    compile check, and returns what was done, the files changed, notes on places left as they are, and the problems found."""
    id, done, files, notes = _apply_rename(_symbol(lambda: _start_rename(str(path), new_name, line, column, name), timeout))
    end = _time.monotonic() + wait
    while True:
        running, problems = _class_checks(id)
        if not running or _time.monotonic() >= end:
            return {"operations": done, "files": files, "notes": notes, "problems": problems, "checks_running": running}
        _time.sleep(0.05)
)PY";

        // codetools.git
        constexpr const char* kGit = R"PY(
def _ask(kind, timeout=120, path="", staged=False, count=20, line=0, message="", all=False, max_chars=60000):
    id = _start(kind, "" if path is None else str(path), staged, count, line, message, all, max_chars)
    end = _time.monotonic() + timeout
    while not _ready(id):
        if _time.monotonic() >= end:
            raise _Error("git is still running")
        _time.sleep(0.02)
    tree = _json.loads(_answer(id))
    if not tree.pop("ok", False):
        raise _Error(tree.get("error", "git failed"))
    return tree

def status():
    """status() -> dict

    The branch, its 'upstream', 'ahead' and 'behind', and the 'files' that changed in the open folder: path (from the
    repository's top), state, staged, unstaged and, for a renamed one, was."""
    return _ask("status")

def diff(path=None, staged=False, max_chars=60000):
    """diff(path: str | None = None, staged: bool = False, max_chars: int = 60000) -> str

    The saved files against the staging area, or with staged the staging area against the last commit, as git diff has it."""
    return _ask("diff", path=path, staged=staged, max_chars=max_chars)["diff"]

def log(path=None, count=20):
    """log(path: str | None = None, count: int = 20) -> list[dict]

    The last commits that touch path, or the open folder: commit, author, date and subject; 200 at the most."""
    return _ask("log", path=path, count=count)["commits"]

def blame(path, line):
    """blame(path: str, line: int) -> dict

    Who last changed a line of the saved file: 'committed', and then commit, author, date and summary."""
    return _ask("blame", path=path, line=line)

def commit(message, all=False, timeout=600):
    """commit(message: str, all: bool = False, timeout: float = 600) -> dict

    Commits what is staged, or with all every change in the open folder (saved files only). The repository's hooks run.
    Returns the commit and its subject."""
    return _ask("commit", timeout=timeout, message=message, all=all)
)PY";

        void bindGit(py::module_& module)
        {
            py::module_ git = module.def_submodule("git", "git in the open folder. Fetch, pull, push and branches are the user's.");
            defineGuarded(git, "_start", [](const std::string& kind, const std::string& path, bool staged, std::size_t count, std::size_t line,
                                            const std::string& message, bool all, std::size_t maxChars) {
                GitQuery query;
                query.kind = kind == "status" ? GitQuery::Kind::Status
                             : kind == "diff" ? GitQuery::Kind::Diff
                             : kind == "log"  ? GitQuery::Kind::Log
                             : kind == "blame" ? GitQuery::Kind::Blame
                                               : GitQuery::Kind::Commit;
                query.path = path;
                query.staged = staged;
                query.count = count;
                query.line = line;
                query.message = message;
                query.all = all;
                query.maxChars = maxChars;
                return callHost([&]() { return needHost(ideHosts().git).startGit(query); });
            });
            defineGuarded(git, "_ready", [](unsigned long long id) { return callHost([&]() { return needHost(ideHosts().git).gitReady(id); }); });
            defineGuarded(git, "_answer", [](unsigned long long id) { return callHost([&]() { return needHost(ideHosts().git).gitAnswer(id); }); });
            git.attr("_time") = module.attr("_time");
            git.attr("_json") = module.attr("_json");
            git.attr("_Error") = module.attr("Error");
            py::exec(kGit, git.attr("__dict__"));
        }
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

        defineGuarded(module, "_start_references", [](const std::string& path, std::size_t line, std::size_t column, const std::string& name) {
            return callHost([&]() { return needHost(ideHosts().symbols).startReferences({path, line, column, name}); });
        });
        defineGuarded(module, "_start_rename", [](const std::string& path, const std::string& newName, std::size_t line, std::size_t column,
                                                  const std::string& name) {
            return callHost([&]() { return needHost(ideHosts().symbols).startRename({path, line, column, name}, newName); });
        });
        defineGuarded(module, "_start_symbols", [](const std::string& query, std::size_t limit) {
            return callHost([&]() { return needHost(ideHosts().symbols).startWorkspaceSymbols(query, limit); });
        });
        defineGuarded(module, "_start_file_search", [](const std::string& text, const std::string& files, bool matchCase, bool wholeWord,
                                                       bool regex, std::size_t limit) {
            return callHost([&]() { return needHost(ideHosts().symbols).startFileSearch({text, matchCase, wholeWord, regex, files, limit}); });
        });
        defineGuarded(module, "_symbol_ready", [](unsigned long long id) {
            return callHost([&]() { return needHost(ideHosts().symbols).symbolReady(id); });
        });
        defineGuarded(module, "_symbol_answer", [](unsigned long long id) {
            return callHost([&]() { return needHost(ideHosts().symbols).answer(id); });
        });
        defineGuarded(module, "_apply_rename", [](unsigned long long id) {
            const SymbolRenameResult result = callHost([&]() {
                SymbolRenameResult done = needHost(ideHosts().symbols).applyRename(id, "Python");
                if (ideHosts().undo != nullptr && done.edit.id != 0)
                {
                    done.edit.id = ideHosts().undo->scriptEditedClasses();
                }
                return done;
            });
            return py::make_tuple(result.edit.id, result.edit.operations, result.edit.files, result.notes);
        });

        module.attr("_time") = py::module_::import("time");
        module.attr("_json") = py::module_::import("json");
        py::exec(kWaiting, module.attr("__dict__"));
        bindGit(module);
    }
}
