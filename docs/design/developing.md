# Developing codetools

## What you need

| Dependency | Notes |
|---|---|
| Windows, Visual Studio 2026 with C++ | MSVC, CMake and Ninja; the compiler standard is C++17 |
| LLVM and Clang 23.1.2, **built from source** | libclang, and the C++ libraries llvm.org's binaries leave out. `CPPCODETOOLS_LLVM_ROOT` |
| A Debug install of the same | For Debug builds only. `CPPCODETOOLS_LLVM_ROOT_DEBUG` |
| Python 3 | newui's reflection generator; its venv is made on the first configure |
| Windows SDK Debugging Tools | `dbgeng.dll` and friends. `CPPDEBUG_DBGENG_DIR` |
| Network, once | newui, and the bundled Python with its packages |
| A bob checkout (optional) | `CPPCODETOOLS_BOB_ROOT`. Without it bob analysis is off |
| `winstaller` (optional) | Installer tests. `CPPCODETOOLS_WINSTALLER_ROOT` |

LLVM needs `-DLLVM_ENABLE_PROJECTS="clang;clang-tools-extra"` and the default `/MD` runtime, then `cmake --install`.

The defaults are folders under `D:\code`. For other places, put the cache variables in a `CMakeUserPresets.json`:

```json
{
  "version": 3,
  "configurePresets": [
    {
      "name": "my-ninja-debug",
      "inherits": "ninja-debug",
      "cacheVariables": {
        "CPPCODETOOLS_LLVM_ROOT": "C:/code/LLVM-23.1.2",
        "CPPCODETOOLS_LLVM_ROOT_DEBUG": "C:/code/LLVM-23.1.2_debug"
      }
    }
  ]
}
```

## Building

The IDE is built with the Ninja presets, from a Developer PowerShell (Ninja needs the compiler's environment):

```powershell
cmake --preset ninja-debug
cmake --build --preset ninja-debug --target codetools
```

The output is in `out\ninja\<preset>\`. `ninja-release` is the optimized build, and `ninja-profile` adds debug information for a profiler.
The Visual Studio presets (`x64-Debug`, `x64-Release`) build into `build\`.

| CMake option | Default | Effect when off |
|---|---|---|
| `CPPTOOLS_CLAUDE_PANEL` | On | The Claude panel's sidecar isn't bundled |
| `CPPTOOLS_SCRIPTING` | On | No embedded Python |
| `CPPTOOLS_GUI_AUTOMATION` | On | No automation server; the GUI tests aren't built. Turn it off for a release |

**newui.** An existing `3rdparty/newui` is used exactly as it is, whatever branch it is on, so configuring can't destroy work there. It also
means pulling this repository doesn't update newui. If the IDE fails to compile on something missing from newui, update that checkout
to its `main`.

### Building the installer

```powershell
cmake --preset ninja-release -DCPPTOOLS_GUI_AUTOMATION=OFF
cmake --build --preset ninja-release --target codetools codetools_mcp codetools_profile codetools_collector claude_runtime
python tools/installer/package.py --winstaller <winstaller.exe>
```

The MSI is written to `out\installer\`. What ships is listed by name in `cmake/install.cmake`; a new file the IDE needs beside its exe must
be added there.

## Testing

Run test programs directly, not through `ctest`. Narrow with `--gtest_filter=`.

| Program | Covers |
|---|---|
| `lex_tests`, `paths_tests`, `classmodel_tests`, `cmakemodel_tests`, `cppbuild_tests`, `profile_tests`, `profile_read_tests` (records programs of its own, and one with Visual Studio's collector; run it alone), `git_tests`, `claudepanel_tests`, `scripting_tests` | The library of that name |
| `cpptools_tests`, `cpptools_codegen_tests`, `cpptools_analysis_tests` | The Clang-based libraries |
| `cppdebug_tests` | The debugger and MCP; the DAP debugger from recordings (`fixtures/dap/README.md`) |
| `nativeeditcontrols_tests` | Editors, explorer, Designer, class edits |
| `ide_tests` | The parts of `ide/` that need no window |
| `guitest_tests` | `testharness`, driven through real input |
| `codetools_guitests` | The IDE, the same way |
| `bob_fault_tests` | Crashes in bob's front end; no window |

**GUI tests take over the mouse and keyboard.** They wait until you have been idle, and stop if they see input that isn't theirs. The
`*Mcp.*` tests in `codetools_guitests` use no input. The driver reads the window through newui's automation pipe; see
`3rdparty/newui/automation.md` and [gui-test-harness-plan.md](../gui-test-harness-plan.md).

The sidecar's own tests are in `tools/claude_panel/test_claude_panel.py`. Benchmarks are described in [benchmarks.md](../benchmarks.md).

`python tools/checkViewOwnership.py` checks the ownership rules in CLAUDE.md. Its `ALLOWED` list only shrinks.

### Useful arguments of codetools.exe

| Argument | Effect |
|---|---|
| `<folder>` | Opens it |
| `--no-restore` | Starts without the last folder |
| `--no-mcp` | Doesn't serve MCP; the Claude panel can't start then |
| `--settings <file>`, `--session <file>` | Uses these instead of the user's own |
| `--mcp-pipe <name>` | Serves on another pipe |
| `--debug-exe <exe>` | The program F5 debugs, in a folder without targets |
| `--automation <pipe>` | Starts the automation server |

`--settings` and `--session` together give a clean instance beside your daily one. `main.cpp` lists the rest, which are for tests.

## Recipes

### Add a command

1. In the feature's controller, in `bind()`: `context.commands->add({"area.verb", run, enabled, key, keyMask})`. Leave out what you don't
   need. Wrap it in `withIcon`, `mcpSafe` or `userOnly` as it applies.
2. Add a menu item in `ide/Resources/codetools.newui` with its `shortcutText`, and a row in `kMenuBindings`. Without a menu item, call
   `setLabel()`.
3. Call `commands->invalidate()` when what `enabled` reads changes.
4. Update [the shortcuts page](../guide/shortcuts-and-settings.md).

### Add a setting

1. A `Def` with key and default in `Settings.h`.
2. An entry in `OptionsCatalog::options()`. The dialog shows it without more work.
3. Read it where it is used, and react to a change if open views should follow.

### Add a panel

1. A `newui::SubView` that loads its `.newui` file as its own child, and a controller owned by the root view.
2. In `bind()`, add the panel to `context.docks`, and a `view.<name>` command that shows it.
3. Create and bind the controller in `IdeWindowController::frameDidLoad()`. Bind order is the order of the tabs.

### Add an operation for Claude and Python

1. A method on the interface in `include/scripting/idehosts.h`, with plain data, and its implementation in `ide/hosts/`.
2. The MCP tool: declared in `McpTools.cpp`, handled in the matching `Mcp*Tools.cpp`, given a level in `McpPolicy.cpp` and a path-table
   entry if it takes a path. Check what `claudepanel::Approvals` should do with it.
3. The Python binding in `src/scripting/`. Run `scripting_tests` with `CODETOOLS_UPDATE_PYTHON_API=1`, read the snapshot's diff, and update
   [py-codetools-module.md](../py-codetools-module.md).

### Add a language

1. A lexer and `Language` in `lex`, with `lex_tests`.
2. A `FileKind` in `CppEditor` for highlighting, comments and indentation.
3. For more than highlighting: a `LanguageController`, passed in `IdeWindowController.cpp` wherever `cpp_` and `bob_` are.

### Add a build system

A `build::Backend`, recognised in `detectBackend`, and a `ProjectModel` if the Products view should show and add targets.

### Add a project template

A folder in `ide/Resources/templates/` with a `template.json5`. No code is needed; the format is described in `ide/ProjectTemplates.h`.

### Add a source file

List it in the root `CMakeLists.txt`. A file in `extension/NativeEditControls` goes in `nativeeditcontrols_core` only, since every program
that needs it gets it from there. `ide_tests` compiles the `ide/` files it tests, so add new ones to `unittests/CMakeLists.txt` too.
