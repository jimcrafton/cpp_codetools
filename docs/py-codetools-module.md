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
| `edit_classes(operations, wait=30)` | Class edits, all or nothing: the operations are `class_edit`'s (`ide/McpTools.cpp`) |

`Document`: `path`, `dirty`, `active`, `text`, `lines(start, end)`, `replace(old, new, all=False)`,
`replace_range(line, column, end_line, end_column, new)`, `save()`, `close(discard=False)`.

- Lines and columns are 1-based; columns count UTF-16 units. Text has `\n` line ends whatever the file's are.
- A `Document` is a path, not a tab: reading or editing a closed one opens it again.
- What can't be done raises `codetools.Error`. Cancel raises `codetools.Cancelled`, which `except Exception` does not catch.
  Cancelling a script does not stop a build it started.
- Calls run on the main thread, whichever thread the script is on.
- To run the program: `run_command("run.start")`, or `"debug.continue"`.
- Scripts have the user's own rights: no MCP policy and no questions. Only the user can run one; MCP cannot.

## Undo

Edit > Undo Last Class Edit takes back a whole run (one line in the console): its text, CMake and class edits in every file. If
someone else changed one of those files between two of the script's edits, or made a class edit, the run becomes two steps, so an
undo never takes back what somebody else typed. A file changed since is left alone and the undo says which. Ctrl+Z in an editor
still undoes that file's part. An undo changes the editors, not the disk: a CMake file edited while closed opens with its old
text, unsaved.

## Changing it

The module calls `include/scripting/idehosts.h`; `ide/hosts/` implements it, and the MCP handlers in `ide/Mcp*.cpp` call the
same interfaces. To add an operation: a method on a host, its implementation in `ide/hosts/`, then the MCP handler and the binding
(`src/scripting/scriptide.cpp`, `scriptproject.cpp`). An edit also calls `ScriptUndoHost`. Run `scripting_tests` with
`CODETOOLS_UPDATE_PYTHON_API=1` and read the snapshot's diff, and update this page.
