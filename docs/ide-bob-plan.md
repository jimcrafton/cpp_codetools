# codetools++ IDE: bob support

Status (2026-12-15): planning only. bob is the user's statically typed, Smalltalk-style systems language (`bobc`,
LLVM back end, PE output with PDBs). Decided 2026-12-15: the IDE opens and builds **CMake** projects first and
**bob** projects next; `.sln` is lower priority. This doc covers bob. Items marked **[check bobc]** depend on how
`bobc` works today and need checking against the bob repo before building.

Goal: open a bob project, edit with highlighting and an outline, build with clickable problems, run, and debug, the
same loop as CMake in milestone 1. Then bob-specific views that a generic editor can't give.

## 1. A build backend interface

Today `build::BuildSession` and `ide/BuildController` assume CMake: presets, configure, `cmake --build`, the File API
for targets. Before bob, split that into an interface the IDE talks to:

```cpp
namespace build {
class Backend {                                   // one per open folder
public:
    virtual std::string kind() const = 0;         // "cmake", "bob"
    virtual std::vector<Preset> presets() = 0;    // CMake: presets; bob: profiles (debug, release, freestanding, ...)
    virtual std::vector<Target> targets() = 0;    // what can be built and run
    virtual bool needsConfigure() const = 0;      // bob: false
    virtual Command configureCommand(const Preset&) = 0;
    virtual Command buildCommand(const Preset&, const Target*, BuildKind kind) = 0;   // build / rebuild / clean
    virtual std::filesystem::path outputOf(const Preset&, const Target&) = 0;         // for Run and Debug
};
std::unique_ptr<Backend> detectBackend(const std::filesystem::path& folder);
}
```
- `BuildSession` keeps the process, cancel, streaming and diagnostics; it asks the backend what to run.
- `detectBackend`: a `CMakeLists.txt` → CMake; a bob project file (§2) → bob. Both present (a CMake project that
  builds bob code through custom commands): CMake wins, and bob sources still get bob editing.
- MCP needs no change: `build_presets`, `build_select`, `build_run` already speak presets and targets.
- `.sln` (lower priority) becomes a third backend later (`msbuild` command lines, targets from the `.sln`/`.vcxproj`
  files), with no change to the IDE side.

## 2. What a bob project is

**[check bobc]** Whether bob has a project or package file today, and how a multi-module program is built (one
`bobc` call with every module, or a module search path, `.bobi` interface files and separate compiles).

If there is none, propose a minimal one (`bob.json5` at the project root, read with the IDE's json5):
```json5
{
  name: "kernel",
  targets: [
    { name: "kernel",   kind: "uefi",   main: "src/kernel.bob" },
    { name: "tally",    kind: "dll",    main: "src/tally.bob" },
    { name: "tests",    kind: "exe",    main: "tests/main.bob", test: true },
  ],
  modulePaths: ["src", "lib"],
  profiles: {
    debug:   { flags: ["-g", "-O0"] },
    release: { flags: ["-g", "-O2"] },
  },
  outputDir: "out/${profile}",
}
```
Profiles appear in the IDE's preset picker, targets in the target picker. A `bob new` command (or a File → New
Project template) writes one.

## 3. Building

- `BobBackend::buildCommand` runs `bobc` through `build::Process`, so cancel, low priority and output streaming work
  as for CMake.
- **Diagnostics.** Add a bobc format to `DiagnosticParser`. Better: ask bobc for machine-readable output
  (`--diagnostics=json`, one object per line: file, line, column, end line/column, severity, id such as
  `sema.platformHosted`, message, notes with their own locations, fix-its). **[check bobc]** whether something like
  this exists; if not, it is a small bobc change that pays for itself (the IDE, MCP and the Claude panel all read
  problems). The problem id shows in the Problems list and links to the diagnostic's documentation.
- **Incremental builds.** **[check bobc]** whether bobc skips unchanged modules (interface fingerprints and `.bobi`
  files suggest it can). If not, the backend rebuilds everything at first, which is fine for now.
- **Run and debug** use `outputOf()`. UEFI and freestanding targets run under QEMU: a run configuration per target
  (QEMU command line, firmware path, serial output to the Output pane, the isa-debug-exit code as the exit code).

## 4. Editing

| Feature | How | Phase |
|---|---|---|
| Highlighting, folding, brackets | A bob lexer in `lex` (`bob_lexer`, `bob_language`), next to the C++, CMake and JSON5 ones. Lossless, like them. Keywords, `@[attributes]`, selectors (keyword parts like `at:put:` coloured as one), `#symbols`, string and character literals, comments. | B-1 |
| Outline and breadcrumbs | From the lexer at first (classes, records, enums, `msg` declarations, `extends`); later from bobc. | B-1 |
| Diagnostics while typing | From bobc's front end (below). | B-3 |
| Go to definition, find references, rename, hover types, completion after a send | From bobc's front end (below). | B-3/B-4 |

**bobc as a language server, out of process.** cpp_codetools links LLVM 23's libclang and LibTooling (`D:/code/LLVM-23.1.2`). bobc links
its own LLVM. **[check bobc]** its LLVM version. Linking both into one process risks two LLVM versions in one
address space, so run bobc's front end as a child process instead: `bobc --serve`, newline-delimited JSON (the same
shape as the MCP server and the Claude sidecar), with requests:
- `open`/`change`/`close` (document text from the editor, unsaved edits included);
- `diagnostics` (pushed after each change, debounced);
- `outline`, `definition`, `references`, `hover`, `complete` (with the receiver's static type, completion after a
  space in a send lists that type's selectors, which is where Smalltalk-style syntax gains most from tooling);
- `rename` (returns edits, applied through `DocumentEditService` as one undo step).

If bobc's front end is already a library with a clean API, the server is a thin `main` around it. This is close to
LSP's model on purpose, so bob also works in other editors later, but it doesn't need LSP's full protocol at first.

## 5. bob-specific views

Things a plain editor can't show, and that bob's design makes cheap. Each is a bobc server request plus a view.

- **Dispatch at the cursor.** For a send, show what `--explain-dispatch` says: static call, itable slot, or
  `perform:` (dynamic). Hover or a gutter mark. Helps keep hot paths static.
- **Effects.** Mark messages proven `@[noalloc]`, and on a failed check show the call path that allocates (the
  analyzer already produces it).
- **Ownership.** Show `@[weak]`/`@[unowned]` fields and reference cycles between classes, from the same analysis as
  the C++ ownership flow in `bluesky/bluesky.md` §13, but on bob code.
- **Layout.** For records and classes, field offsets, sizes and padding (the C++ struct-layout view, CV-02, for bob).
- **Interface changes.** When a module's interface fingerprint changes, list the importers that will rebuild.

## 6. Debugging

`cppdebug` already debugs bob programs as native code: bobc writes PDBs, so breakpoints, stepping and locals work
at the level CodeView describes them. Everything bob-specific is in `bob-proposal-debugging.md` §6 (Natvis loading,
frame names from the sidecar, `bob_*` MCP tools, the bob expression evaluator). Nothing extra is needed in the IDE
beyond those.

## 7. Designer

newui is being ported to bob (`newui-bob`). When that is usable, the Designer edits `.newui` files the same way, but
its codegen (controller wiring, field and method insertion) must write bob instead of C++. That needs the bob
equivalents of `cpptools_codegen`'s planners, built on the bobc server's `outline`/`definition` (§4) the way the C++
planners use libclang. Later than everything above.

## 8. Phases

| Phase | Deliverable | Exit test |
|---|---|---|
| B-0 Backend interface | `build::Backend`; the CMake code moved behind it; no behaviour change. | All `cppbuild_tests` and `codetools_guitests` pass unchanged. |
| B-1 Editing | `lex` bob lexer and language; highlighting, folding, lexer outline. | `lex_tests` over bob's own `tests/programs`; open a `.bob` file and see it highlighted. |
| B-2 Build and run | Project detection, `bob.json5` (or bobc's own format), `BobBackend`, bobc diagnostics in Problems, run configurations (exe, and QEMU for UEFI). | Build a bob example with an error; click the problem; fix; build; run. |
| B-3 bobc server | `bobc --serve`: diagnostics while typing, outline, definition, hover. | Typing an error shows a squiggle within a second; F12 on a selector opens its declaration. |
| B-4 Navigation and refactoring | References, rename, completion after a send. | Rename a selector across modules as one undo step. |
| B-5 bob views | Dispatch, effects, ownership, layout (§5). | Each view on the bob test programs. |
| B-6 Debugging | `bob-proposal-debugging.md` §6 inside the IDE. | Break in a bob method and see `Window>>draw:` in the call stack. |

B-1 and B-2 are small and independent of bobc changes beyond the diagnostics format. B-3 onwards needs bobc work,
so its order follows the bob roadmap.

## 9. Open questions

1. bob's project format (§2), and whether `bobc` or a separate tool reads it.
2. bobc's LLVM version, and whether its front end is usable as a library (§4).
3. Whether the bobc server lives in the bob repo (likely: it is bobc) with the IDE only as a client.
4. QEMU and firmware paths for UEFI targets: per user (settings) or per project.
