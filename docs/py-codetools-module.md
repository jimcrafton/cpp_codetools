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
| `find_classes(filter="", limit=50)`, `class_info(name, inherited=False)`, `class_relations(name, depth=1)` | The class model (dicts, as the `class_*` MCP tools give them) |
| `on(event, handler=None)`, `off(event=None, handler=None)` | Handlers for what happens in the IDE (below) |
| `edit_classes(operations, wait=30)` | Class edits, all or nothing: the operations are `class_edit`'s (`ide/McpTools.cpp`) |
| `edit_diagram(path, operations)` | Changes a `.ctdiagram`; the operations are `diagram_edit`'s |
| `designer_*` | The design in a Designer tab (below) |
| `debug_*` | The debugger (below) |

`Document`: `path`, `dirty`, `active`, `text`, `lines(start, end)`, `replace(old, new, all=False)`,
`replace_range(line, column, end_line, end_column, new)`, `save()`, `close(discard=False)`.

- Lines and columns are 1-based; columns count UTF-16 units. Text has `\n` line ends whatever the file's are.
- A `Document` is a path, not a tab: reading or editing a closed one opens it again.
- What can't be done raises `codetools.Error`. Cancel raises `codetools.Cancelled`, which `except Exception` does not catch.
  Cancelling a script does not stop a build it started.
- Calls run on the main thread, whichever thread the script is on.
- To run the program without the debugger: `run_command("run.start")`. To debug it: `debug_start()`.
- Scripts have the user's own rights: no MCP policy and no questions.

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
  scripts there, make it `*`, `!.gitignore`, `!scripts/`, `!scripts/**`, one to a line.
- Claude and other MCP clients ask with `run_script`. The file opens in the editor and the request bar asks **every time, at the
  `full` policy too**. Exactly the text shown runs; a file that changed meanwhile doesn't. Files it imports aren't shown.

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
- They stay until `off()` or until the IDE closes, also when another folder opens. Running the script again replaces its handlers.
- What a handler saves itself isn't an event, nor is a build that ends while a `build_finished` handler runs. A handler that starts
  a build with `wait=False` on every `build_finished` does go round for ever: `codetools.off()` ends it.
- The debugger is looked at every 50 ms: a program that stops, goes on and stops at the same place within that is one stop.

## Undo

Edit > Undo Last Class Edit takes back a whole run (one line in the console): its text, CMake, class, diagram and design edits
in every file, and a controller header it created goes again. If someone else changed one of those files between two of the
script's edits, or made a class edit, the run becomes two steps, so an undo never takes back what somebody else typed. A file
changed since is left alone and the undo says which. Ctrl+Z in an editor still undoes that file's part. An undo changes the
editors, not the disk: a CMake file edited while closed opens with its old text, unsaved.

## Changing it

The module calls `include/scripting/idehosts.h`; `ide/hosts/` implements it, and the MCP handlers in `ide/Mcp*.cpp` call the
same interfaces. To add an operation: a method on a host, its implementation in `ide/hosts/`, then the MCP handler and the binding
(`src/scripting/scriptide.cpp`, `scriptproject.cpp`, `scriptevents.cpp`, `scriptdesigner.cpp`, `scriptdebugger.cpp`). An edit also calls `ScriptUndoHost`. Run `scripting_tests` with
`CODETOOLS_UPDATE_PYTHON_API=1` and read the snapshot's diff, and update this page.
