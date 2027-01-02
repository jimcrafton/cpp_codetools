# The `codetools` Python module

What a script in the Python Console (View > Python Console) can do with the IDE. `docs/feature-roadmap.md` feature 37 has the
plan; the exact signatures are in `unittests/data/codetoolsPythonApi.txt`, checked by `scripting_tests`.

```python
import codetools

doc = codetools.open(r"D:\code\app\main.cpp", line=12)
doc.replace("oldName", "newName", all=True)     # in the editor, not saved yet

codetools.add_source("app", r"D:\code\app\extra.cpp")
codetools.configure()
state = codetools.build("app")                  # waits; the window stays alive
for p in codetools.problems():
    print(p.file, p.line, p.message)
```

| Call | What it does |
|---|---|
| `open(path, line=0, column=1)` | Opens a file in a tab, or selects its tab; returns a `Document`. The path is absolute |
| `documents()`, `active_document()` | The open documents; the selected one or `None` |
| `commands()`, `run_command(id)` | Everything the menus and keys run. A command that opens a dialog returns when it closes |
| `problems(notes=False)` | The last build's errors and warnings |
| `output(max_chars=20000)` | The end of the Output panel |
| `progress(fraction, message="")` | What the console shows while the script runs |
| `build(target="", action="build", preset="", wait=True)`, `configure(preset="", wait=True)` | Save the documents and run it; return a `BuildState` |
| `build_state()`, `wait_for_build(timeout=None)`, `cancel_build()`, `build_output(max_lines=200)` | The build that runs, or the last one |
| `presets()`, `targets()`, `select_build(preset="", target="")` | What can be built, and what is selected |
| `cmake_target(name)` | Where a target is declared, its sources and links (a dict) |
| `add_source`, `remove_source(target, path, dry_run=False)`, `add_link(target, item, scope="private", dry_run=False)`, `remove_link` | Edit the CMake file; return a `CMakeEdit`. They don't configure |
| `new_file`, `add_target`, `templates`, `new_project` | Create files, targets and projects (below) |
| `find_classes(filter="", limit=50)`, `class_info(name, inherited=False)`, `class_relations(name, depth=1)` | The class model (dicts, as the `class_*` MCP tools give them) |
| `on(event, handler=None)`, `off(event=None, handler=None)`, `handlers()` | Handlers for what happens in the IDE (below) |
| `references(path, line=0, column=0, name="", timeout=120)` | Every use of a C++ or bob symbol, at a place or by its name in a file (a dict, as `find_references` gives it) |
| `workspace_symbols(query, limit=50, timeout=120)` | The folder's C++ and bob declarations whose name fits, the best first (a dict, as `workspace_symbols` gives it) |
| `find_in_files(text, files="", match_case=False, whole_word=False, regex=False, limit=200, timeout=120)` | Text in the folder's files, unsaved edits included (a dict, as `search_files` gives it) |
| `rename(path, new_name, line=0, column=0, name="", wait=30, timeout=120)` | Renames it everywhere under the open folder, one undo step; waits for the compile check |
| `git.status()`, `git.diff(path=None, staged=False)`, `git.log(path=None, count=20)`, `git.blame(path, line)`, `git.commit(message, all=False)` | git in the open folder, on saved files. `diff` returns text, `log` a list, the rest a dict as the `git_*` MCP tools give it. `commit` asks nothing |
| `profile_list()`, `profile_report(profile="", function="", start=None, end=None, system=False, rows=20)` | The CPU profiles kept for the folder, newest first, and where the time went in one (a dict, as `profile_report` gives it): the newest one's functions, files and loops, or one function's callers, calls, lines and loops. `start` and `end` in seconds |
| `profile_start(target="", anyway=False, wait=True, timeout=None)`, `profile_stop()`, `profile_state()` | Builds a program of the folder and records its CPU use until it ends, or until `profile_stop()`. The first two return the new profile's name. A build that isn't optimized or has no symbols raises `codetools.Error` unless `anyway` |
| `edit_classes(operations, wait=30)` | Class edits, all or nothing: the operations are `class_edit`'s (`ide/McpTools.cpp`) |
| `edit_diagram(path, operations)` | Changes a `.ctdiagram`; the operations are `diagram_edit`'s |
| `designer_*` | The design in a Designer tab (below) |
| `debug_*` | The debugger (below) |
| `usage_report(points=60)` | CPU and memory of the program started last: now, the peaks and the run in steps (a dict, as the `usage_report` MCP tool gives it) |

`Document`: `path`, `dirty`, `active`, `text`, `lines(start, end)`, `replace(old, new, all=False)`,
`replace_range(line, column, end_line, end_column, new)`, `save()`, `close(discard=False)`.

- Lines and columns are 1-based; columns count UTF-16 units. Text has `\n` line ends whatever the file's are.
- A `Document` is a path, not a tab: reading or editing a closed one opens it again.
- What can't be done raises `codetools.Error`. Cancel raises `codetools.Cancelled`, which `except Exception` does not catch.
  Cancelling a script does not stop a build it started.
- Calls run on the main thread, whichever thread the script is on.
- To run the program without the debugger: `run_command("run.start")`. To debug it: `debug_start()`.
- Scripts have the user's own rights: no MCP policy and no questions.

## Creating files, targets and projects

```python
made = codetools.new_file("src/shape.cpp", "pair", add_to_target="auto")    # shape.h and shape.cpp
print(made.created, made.target)
codetools.wait_for_build()                                                  # the target changed, so CMake runs
codetools.add_target("static", "geometry", "libs", links=["core"])          # libs/geometry
codetools.new_project("console", "hello", r"D:\code", options={"tests": True})
```

- They do what File > New File, the Products view's "+" and File > New Project do, with the same checks, and never write over a
  file. Relative paths are below the open folder. `new_file` and `add_target` return a `CreateResult`: `applied`, `created` and
  `changed` (paths), `target`, `folder`, `question`, `configuring`, `note`. With `dry_run=True` nothing is written.
- `new_file(path, kind="", add_to_target="", dry_run=False)`: kinds are `pair`, `header`, `source`, `newui`, `json5`, `markdown` and
  `plain`; without one the extension decides. `add_to_target` names a CMake target, or `"auto"` for the one the dialog would pick
  (it has files in that folder); by default the file goes in none.
- `add_target(kind, name, folder="", sources=[], links=[], dry_run=False, answer=None)`: `executable`, `static`, `shared` or
  `googletest`; in a bob folder `exe`, `windows`, `uefi`, `lib`, `dll` or `bobdll`. A CMake target's own folder is made in `folder`.
  `sources` (CMake only) replace the starter files: a path below the target's folder is a new file, an absolute one in the project
  may exist. bob's `links` are modules to import.
- When a target has a question (GoogleTest's download), nothing is added: it raises `codetools.Error` with the question.
  `answer=True` says yes; `answer=False` returns with `applied` false.
- `new_project(template, name, folder, options={}, fields={}, open=True, configure=True)`: the project's folder is made in `folder`.
  `templates()` lists the templates, with their options and fields (a field's value is its default folder).
- `new_project` opens the new folder in this window, so a script that `run_script` runs can't call it: run it yourself. It works on
  the script's own thread only, and undo doesn't take a project back.

## The Designer

```python
codetools.open(r"D:\code\app\login.newui")
codetools.designer_edit([{"op": "add", "class": "Button", "name": "okButton", "properties": {"text": "OK"}}], "add OK")
codetools.designer_create_controller("LoginController")
codetools.designer_wire("okButton", "onClick")          # adds onOkButtonClick to LoginController.h
```

- `designer_state(component="", all_properties=False)` and `designer_classes(name="")` read; the names and operations are the MCP
  tools' (`designerTools()` in `ide/McpTools.cpp`). Every one takes `path`: without it, the active Designer tab or else the only one.
- The `.newui` must be open. Edits go through the Designer and aren't saved. A new controller's header is written to disk.
- `designer_state` leaves out `controllerApi`, which the MCP tool adds: finding it can take seconds.

## The debugger

```python
codetools.debug_set_breakpoint(r"D:\code\app\main.cpp", 40, condition="i == 3")
state = codetools.debug_start()                          # as F5: builds the selected target first
while state["state"] == "paused":
    print(state["current"]["line"], codetools.debug_evaluate("total"))
    state = codetools.debug_continue()
print("exit code", state["exitCode"])
```

- It is the session the Debug panel shows. `debug_start(exe, args, cwd)` debugs any program.
- What moves the program (`debug_start`, `debug_attach`, `debug_open_dump`, `debug_continue`, `debug_step_over`, `_into`, `_out`,
  `debug_run_to`, `debug_break`) waits for the next stop or the end, and returns `debug_state()`: a dict whose `state` is `idle`,
  `launching`, `running`, `paused` or `exited`. With `timeout` in seconds it may return while the program still runs; 0 doesn't
  wait, and `debug_wait(timeout=None)` waits later.
- While paused: `debug_stack`, `debug_select_frame`, `debug_threads`, `debug_select_thread`, `debug_locals`, `debug_children`,
  `debug_evaluate`, `debug_registers`, `debug_read_memory`, `debug_disassemble`, `debug_modules`. Values are text, as the panel shows them.
- Breakpoints: `debug_set_breakpoint`, `debug_set_data_breakpoint`, `debug_breakpoints`, `debug_remove_breakpoint`.
- `debug_stop(detach=False)` ends the program. Cancelling a script doesn't.
- `debug_output()` is the program's debug output, `debug_execute(command)` a raw cdb command.

## Script files

- **Tools > Scripts** lists the `.py` files of the open folder's `.codetools\scripts` (not those starting with `_`, which are for
  the others to import), and **Run Active File** runs the selected tab's file, saved first.
- A file runs as Python runs a script: in a scope of its own, `__name__` is `"__main__"`, `sys.argv` and `args` hold its arguments,
  and it can import the modules beside it, which are read again on each run. Python's own modules win over ones of the same name.
- Nothing runs by itself, not when a folder opens either: a cloned repository's scripts wait to be picked.
- The `.gitignore` the IDE writes in a new `.codetools` lets git see `scripts/`. One that is already there is left alone; to share
  scripts there, make it `*`, `!.gitignore`, `!project.json5`, `!scripts/`, `!scripts/**`, one to a line.
- Claude and other MCP clients ask with `run_script`. The file opens in the editor and the request bar asks **every time, at the
  `full` policy too**. Exactly the text shown runs; a file that changed meanwhile doesn't.
- For `run_script`, the other `.py` files in the script's folder and its subfolders are recorded when the question goes up. The
  bar names the ones an MCP client edited or saved since the IDE started, or that have unsaved edits; click a name to open the
  file. The run is refused if any recorded file changes before the answer, and says which. While it runs it imports the
  recorded (saved) texts, and importing anything else from that folder raises `ImportError`: a file made since, a `.pyd`, a
  lone `.pyc`, one behind a link, or one past the limits (500 files, 1 MB each). Runs you start yourself have no such limits.

## Events

```python
@codetools.on("file_saved")
def saved(path):
    print("saved", path)
```

| Event | When | The handler's argument |
|---|---|---|
| `file_saved` | The IDE wrote a document to disk | its path |
| `build_finished` | A configure, build, rebuild or clean ended | a `BuildState` |
| `debugger_stopped` | A breakpoint, step, pause or exception; not the program's exit | a `DebugStop`: `reason`, `file`, `line`, `function` |
| `folder_opened` | Another folder was opened | its path |

- Handlers run in the background once no other script does, each event as a run (and an undo step) of its own. The console shows
  what they print. An exception in one doesn't stop the others. At most the last 100 events wait.
- How long they stay depends on who added them:

  | Added by | Until |
  |---|---|
  | The console | `off()`, Remove, or the IDE closes; also when another folder opens |
  | A script file you ran | the same, or another folder opens. `folder_opened` handlers stay then, unless the file is in the old folder's `.codetools\scripts`: one project's scripts never run in another. Running the file again replaces its handlers |
  | `run_script` | **for this run only**: they go when the run ends. As handlers wait until no script runs, they are never called. For a lasting hook, run the script yourself |

- The console's **Handlers** button lists them, with the event, the function and where it came from (`console`, the file's path or
  `run_script`), each with **Remove**, and **Remove All**. `codetools.handlers()` returns the same: `Handler` objects with `event`,
  `function` and `source`.
- `on()` works on the script's own thread only, while the script runs.
- What a handler saves itself isn't an event, nor is a build that ends while a `build_finished` handler runs. A handler that starts
  a build with `wait=False` on every `build_finished` does go round for ever: `codetools.off()` ends it.
- The debugger is looked at every 50 ms: a program that stops, goes on and stops at the same place within that is one stop.

## Undo

Edit > Undo Last Class Edit takes back a whole run (one line in the console): its text, CMake, class, diagram and design edits
in every file, and the files it created go again, with the folders made for them. If someone else changed one of those files between two of the
script's edits, or made a class edit, the run becomes two steps, so an undo never takes back what somebody else typed. A file
changed since is left alone and the undo says which. Ctrl+Z in an editor still undoes that file's part. An undo changes the
editors, not the disk: a CMake file edited while closed opens with its old text, unsaved.

## Changing it

The module calls `include/scripting/idehosts.h`; `ide/hosts/` implements it, and the MCP handlers in `ide/Mcp*.cpp` call the
same interfaces. To add an operation: a method on a host, its implementation in `ide/hosts/`, then the MCP handler and the binding
(`src/scripting/scriptide.cpp`, `scriptproject.cpp`, `scriptcreate.cpp`, `scriptevents.cpp`, `scriptdesigner.cpp`, `scriptdebugger.cpp`, `scriptprofile.cpp`). An edit also calls `ScriptUndoHost`. Run `scripting_tests` with
`CODETOOLS_UPDATE_PYTHON_API=1` and read the snapshot's diff, and update this page.
