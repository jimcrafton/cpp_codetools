# CLAUDE.md

## Project
`cpp_codetools`: libclang-based C++ tools (Windows/MSVC, C++17).
- `cpptools` (static lib): parses C++ into a symbol tree plus diagnostics
- `cppoutline` (CLI): prints that outline for a file
- `lex` (static lib, std-lib only, `include/lex/`, `src/lex/`): lossless JSON5 lexer/parser, semantic diff, highlighting
- `ide/`: the `codetools` IDE, the current direction (docs/ide-plan.md)
- `extension/`: VS 2026 VSIX, FROZEN (no new work, keep it building; see `extension/CLAUDE.md`). `extension/NativeEditControls` is shared: it is the IDE's editors
- `newui` (author's Win32/Blend2D UI framework): fetched via CMake FetchContent from `jimcrafton/newui.git` branch `cpptools` into `3rdparty/newui` (gitignored)
- Always use braces for `for`/`while`/`do` loops; no single-line loops (a hook enforces this).
- Always use braces for `if`/`then`/`else` blocks; no single-line if statements (a hook enforces this).
- Do not commit or push; the user makes all commits.


## Build
- Needs a standalone LLVM install with `clang-c/Index.h`, `lib/libclang.lib`, `bin/libclang.dll`
  (default `C:\Program Files\LLVM`, v19.1.0; override with `-DCPPCODETOOLS_LLVM_ROOT=<path>`).
  VS's bundled clang-tidy/clang-format do NOT include these.
- Configure: `cmake -S . -B build`
- Build. **Use the PowerShell tool, not Bash** (MSYS rewrites `/c` and breaks `cmd /c`):
```powershell
  cmd /c '"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" && cd /d D:\code\cpp_codetools && cmake --build build --config Debug --target cppoutline cpptools_tests'
```
- Targets: `cpptools`, `cppoutline`, `cpptools_tests`, `lex`, `lex_tests`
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

## newui dependency gotchas
- newui's `cmake/ReflectGen.cmake` requires `tools/reflectgen/.venv`. Our root CMakeLists bootstraps it on
  first