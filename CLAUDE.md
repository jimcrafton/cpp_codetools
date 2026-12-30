# CLAUDE.md

## Project
`cpp_codetools`: libclang-based C++ tools (Windows/MSVC, C++17).
- `cpptools` (static lib): parses C++ into a symbol tree plus diagnostics
- `cppoutline` (CLI): prints that outline for a file
- `lex` (static lib, std-lib only, `include/lex/`, `src/lex/`): lossless JSON5 lexer/parser, semantic diff, highlighting
- `ide/`: the `codetools` IDE, the current direction (docs/ide-plan.md)
- `docs/design/`: how the code is put together, and recipes; `docs/guide/`: the user guide. Update both when behavior, keys or settings change
- `extension/`: VS 2026 VSIX, FROZEN (no new work, keep it building; see `extension/CLAUDE.md`). `extension/NativeEditControls` is shared: it is the IDE's editors
- `newui` (author's Win32/Blend2D UI framework): fetched via CMake FetchContent from `jimcrafton/newui.git` branch `main` into `3rdparty/newui` (gitignored; its own repo and commits)
- Always use braces for `for`/`while`/`do` loops; no single-line loops.
- Always use braces for `if`/`then`/`else` blocks; no single-line if statements.
- Do not commit or push; the user makes all commits. At the end of a task, list every new file as well as the changed
  ones, per repo (this one and `3rdparty/newui`), so they go in one commit.


## Conventions
- Private members end in `_` (`name_`), not `m_name`.
- Indices and line/column counts are `std::size_t`, never `int`.
- "Shouldn't happen" checks in our code `throw std::runtime_error("Class::method: ...")`, not `assert()` (newui's own
  ownership checks use `assert`; leave those).
- No `std::min`/`std::max` (Windows.h macro clashes): use a comparison.
- A pointer-shaped C API resource gets a `unique_ptr` + custom-deleter alias; one that isn't pointer-shaped (`CXIndex`)
  gets a small hand-written RAII class.

## UI classes are views (newui ownership; same rules as D:\code\curvy\CLAUDE.md)
- A class that loads a `.newui` tree or holds pointers to views it wires derives from `newui::SubView` (or `Panel`) and
  loads its content as its own child; the view it sits in owns it, others keep a plain pointer. Only `Controller` /
  `FrameController` subclasses, dialogs and their sessions, and stateless builders/painters may drive views they do not
  derive from; such a class says so on the line above it: `// @ui role=session: <why>`. No wrapper classes owned from
  outside the tree.
- Before writing a new class, state its base class and owner in one line; ask first if a UI class is not a `SubView` / `Panel`.
- A class whose state views show derives from `newui::Model` and fires `onChanged`; a `*Model` name means a real model.
  Models are not copyable (give them `assign(other)`). No classes of only static members.
- Components (views, controllers, models, frames, menu items, text styles) are owned by their owner tree: `createOwned`,
  or `new` handed straight to `addChild` / `addComponent` / an adopting setter; keep plain pointers. Never hold one in
  `unique_ptr` / `shared_ptr` or by value, never `delete` one (`free()` it). Stop work and `cancelPosts(this)` in
  `beforeDestruction()`, not the destructor.
- An object refers only to something that outlives it. If the target can go first, the holder subscribes to its
  `onFreeing()` with `connect`; no `aliveFlag_` / weak guards, no null checks standing in for ownership.
- Events are `newui::Delegate`s and listeners use `connect`; a query is a Delegate whose last parameter is the result,
  called with `syncCallFirst`. No `std::function` event members, never store a lambda in another object's event.
  `std::function` is fine as a parameter called before the function returns, and in plain data.
- Never free a view from inside its own event handler: post the work under its owner.
- A modal `Dialog` may be on the stack: never `free()` it or give it an owner; its state lives in a plain session
  declared after it.
- Tests own their components through a `TestOwner` (newui `unittests/testowner.h`), not stack objects or `unique_ptr`s.
- Older code in `extension/NativeEditControls` and `ide/` breaks these rules (`docs/component-ownership-audit.md` lists
  them). Don't copy its patterns; fix them in the plan for that area.
- `python tools/checkViewOwnership.py` checks these rules (`--list` prints every finding). Its `ALLOWED` list is what
  is not fixed yet and only ever shrinks: when it reports something, change the design; never add to `ALLOWED` to get
  past it, and ask if a finding looks wrong. Take an entry out when its fix lands.

## Build
- Needs LLVM + Clang 23.1.2 built from source (default `D:\code\LLVM-23.1.2`; override with
  `-DCPPCODETOOLS_LLVM_ROOT=<path>`): libclang, and the Clang C++ libraries for `cpptools_codegen`, which llvm.org's
  binary release and VS's bundled LLVM do NOT have. Debug builds also need the Debug install
  (`D:\code\LLVM-23.1.2_debug`, `-DCPPCODETOOLS_LLVM_ROOT_DEBUG=<path>`).
- Configure: `cmake -S . -B build`
- Build. **Use the PowerShell tool, not Bash** (MSYS rewrites `/c` and breaks `cmd /c`):
```powershell
  cmd /c '"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" && cd /d D:\code\cpp_codetools && cmake --build build --config Debug --target cppoutline cpptools_tests'
```
- Main targets: `codetools` (the IDE), `testharness`, `cppoutline`; test exes are `*_tests` (`unittests/CMakeLists.txt`)
  and `codetools_guitests` (`guitest/`). The IDE is built from the `ninja-debug` / `ninja-release` presets;
  `installer` is what its MSI ships. A new file the IDE needs beside its exe goes in `cmake/install.cmake` too.
- Redirect build output to a log and grep for `error `/`Build FAILED`; inline output gets truncated.
- New exe linking `libclang::libclang`: call `cpptools_copy_libclang_dll(target)`.
- New `extension/NativeEditControls/*.cpp`: add to the `nativeeditcontrols_core` OBJECT library list only
  (shared by NativeEditControls, testharness, nativeeditcontrols_tests). Not per target.
- newui targets must be built from the nested dir:
  `cmake --build build/_deps/newui-build --config Debug --target newui`
  (from `build/` it fails with MSB1009).
- `CMakePresets.json` pins VS Open Folder to `build/`. If `out/build/` reappears, delete it.
  `ninja-debug`/`ninja-release` (for the codetools IDE) build into `out/ninja/<preset>/`: keep those.
- An existing `3rdparty/newui` checkout is always used as is (CMakeLists.txt sets `FETCHCONTENT_SOURCE_DIR_NEWUI`
  to it), so a new build folder never stashes/pops it; without one, configure fetches it.

## Tests
- Run the built test exes directly (`unittests\...\*_tests.exe`, `--gtest_filter=` to narrow); never `ctest`.
- `guitest` exes take over the mouse and keyboard: ask before each run (`*Mcp.*` tests don't).

## newui dependency gotchas
- newui's `cmake/ReflectGen.cmake` requires `tools/reflectgen/.venv`. Our root CMakeLists bootstraps it on
  first configure (needs Python and the network). By hand: `python -m venv .venv`, then `pip install -r requirements.txt`
  in that folder.
