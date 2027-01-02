# codetools++ IDE: bob support

Status (2026-12-20): B-0 (the build backend interface) built and committed; B-1 (editing: bob lexer, highlighting,
folding, lexer outline and breadcrumb) built, see "B-1 as built"; B-2 (build and run: `bob.json5`, `BobBackend`, bobc's
problems, run, QEMU for uefi) built, see "B-2 as built"; B-3 (first with `bobc --serve`, since 2026-12-25 with bob's own libraries in the IDE, see "bobTooling as built": squiggles, hover, F12 into module sources, outline, Problems with fix-its, completion) built, see "B-3 as built"; references and rename (from B-4) built 2026-12-27; B-6 (debugging) built 2026-12-28, see "B-6 as built". Not built: B-5 (bob views). bob is the user's statically typed,
Smalltalk-style systems language (`bobc`, LLVM back end, PE output; PDBs with `-g` since 2026-12-28). Decided 2026-12-15: the IDE opens and builds **CMake** projects first and
**bob** projects next; `.sln` is lower priority. This doc covers bob. Items once marked **[check bobc]** (checked 2026-12-20, noted where they were) depend on how
`bobc` works today and need checking against the bob repo before building.

Goal: open a bob project, edit with highlighting and an outline, build with clickable problems, run, and debug, the
same loop as CMake in milestone 1. Then bob-specific views that a generic editor can't give.

## 1. A build backend interface

`build::BuildSession` used to assume CMake: presets, configure, `cmake --build`, the File API for targets. B-0 split
that into an interface the session talks to (`include/build/backend.h`, built 2026-12-20):

```cpp
namespace build {
class Backend {                                   // one per open folder; thread-safe
public:
    virtual std::string kind() const = 0;         // "cmake", "bob"
    virtual std::filesystem::path folder() const = 0;
    virtual void reload() = 0;                    // read the project files again
    virtual std::vector<Choice> choices() const = 0;   // {id, displayName}: CMake presets; bob profiles
    virtual std::filesystem::path buildDir(const std::string& choice) const = 0;
    // Targets of the watched choice; refreshTargets reads them in the background, readTargetsNow after a run.
    virtual void watch(const std::string& choice) = 0;
    virtual void refreshTargets() = 0;
    virtual void readTargetsNow(const std::string& choice) = 0;
    virtual std::vector<TargetInfo> targets() const = 0;
    virtual std::filesystem::path outputOf(const std::string& choice, const std::string& target) const = 0;
    virtual std::uint64_t version() const = 0;    // changes with choices or targets
    // A run, on the session's worker: the environment, then configure if needed, then the build.
    virtual bool prepare(const std::string& choice, Environment& env, const std::function<void(const std::string&)>& say,
                         std::string& error) = 0;
    virtual bool needsConfigure(const std::string& choice) const = 0;   // bob: false
    virtual std::vector<std::string> configureCommand(const std::string& choice) = 0;
    virtual std::vector<std::string> buildCommand(const std::string& choice, Action action, const std::string& target) = 0;
    virtual std::unique_ptr<OutputParser> parser(const std::string& choice) const = 0;   // reads its tools' problems
};
std::shared_ptr<Backend> detectBackend(const std::filesystem::path& folder, std::shared_ptr<DevEnvironmentSource> devEnv = nullptr);
}
```
- `BuildSession` keeps the process, worker thread, cancel, streaming, diagnostics, status, the selected choice and
  target, and `version()`; it asks the backend what to run, with what environment, and how to read the output.
- What only CMake has (presets, the File API model, cmake.exe) is on `CMakeBackend`, reached with
  `session.cmakeBackend()` (null for other kinds).
- `detectBackend`: a `CMakeLists.txt` → CMake; a bob project file (§2) → bob. Both present (a CMake project that
  builds bob code through custom commands): CMake wins, and bob sources still get bob editing.
- MCP needs no change: `build_presets`, `build_select`, `build_run` already speak presets and targets.
- `.sln` (lower priority) becomes a third backend later (`msbuild` command lines, targets from the `.sln`/`.vcxproj`
  files), with no change to the IDE side.

## 2. What a bob project is

**Checked 2026-12-20** (bob `abc8ef9`, read only):
- **No project or package file.** bobc takes exactly one `.bob` input per call, plus `.obj`/`.lib`/`.def` link
  inputs.
- **Multi-module programs are separate compiles.**
  - A unit declared `module name, 1.0.0` or `lib` compiles to `name.lib` (`-c`: `name.obj`) plus `name.bobi`, its
    interface in bob syntax; `--dll=bob` makes a DLL.
  - An importer finds `name.bobi` beside its source or on `--module-path=<dir>` (repeatable), and links the module's
    `.lib`.
- So the backend runs one bobc per module, in import order: the modules first, then the program.

**`bob.json5`** (decided and built in B-2) is the IDE's project file, at the folder's root, read with the IDE's json5.
Its keys are what bobc's command line takes; nothing in it is IDE-only except where bobc, QEMU and OVMF are:
```json5
{
  bobc: "C:/bob/out/build/x64-release/bin/bobc.exe",   // optional, see below
  modules: ["lib", "C:/shared/bob"],    // --module-path=; module / lib sources are looked for here, not in subfolders
  output: "out/${profile}",             // default; every .lib / .bobi / .exe of a profile goes here
  profiles: {                           // default: debug ["-O0", "-g"], release ["-O2"]
    debug:   { flags: ["-O0", "-g"] },
    release: { flags: ["-O2", "--contracts=off"] },
  },
  targets: [
    { name: "hello",  main: "src/hello.bob" },                         // kind exe is the default
    { name: "editor", main: "src/editor.bob", kind: "windows" },       // --subsystem=windows
    { name: "boot",   main: "src/boot.bob",   kind: "uefi" },          // --profile=uefi, writes boot.efi
    { name: "kernel", main: "src/kernel.bob", kind: "freestanding", entry: "kernelStart" },  // --profile=freestanding --entry=
    { name: "shapes", main: "lib/shapes.bob", kind: "lib" },           // a module / lib unit: .lib + .bobi
    { name: "tally",  main: "lib/tally.bob",  kind: "dll" },           // --dll: C dll + .lib + .h
    { name: "geo",    main: "lib/geo.bob",    kind: "bobdll", flags: ["--cpu=v3"] },  // --dll=bob; per-target flags last
  ],
  linuxRuntime: "C:/bob/linux/lib",                      // optional: the folder with libbobrt.a and libc.so.6
  qemu: "C:/Program Files/qemu/qemu-system-x86_64.exe",   // optional, for uefi runs
  ovmf: "C:/Program Files/qemu/share/edk2-x86_64-code.fd",
}
```
- **Kinds** are bobc's: a `program` unit is `exe`, `windows`, `uefi` or `freestanding` (with `entry`); a `module` /
  `lib` unit is `lib`, `dll` or `bobdll`. The main file's unit kind must match.
- **`system: "linux"`** (2026-12-30; `exe` and `lib` only): bobc makes it for Linux x86_64 (`--target=linux`), into `linux/` in the output folder with
  modules of its own. `-g` is left out when `bobDebug.py` isn't beside the runtime, as such a bobc refuses it. It runs with Debug > Run on Host, and F5 debugs it there. The runtime: `linuxRuntime`,
  else bobc's folder, else `out/build/linux-release/lib` beside bobc's build.
- **Paths** are relative to bob.json5. Unknown keys, a target without name or main, an unknown kind, two targets with
  one name and freestanding without entry are errors, listed in the build area (and `build_presets`' `errors`).
- **Profiles** are the IDE's choices (the preset picker), targets its target list. Nothing to configure.
- **Modules are compiled the same for every target kind** (no `--profile`; bob's own freestanding tests build the
  kernel's modules for Windows), so all targets share the output folder's `.lib` / `.bobi`.
- **Where bobc is:** bob.json5 `bobc`, else the IDE option **Build > bob > bob root** (`out/build/x64-release/bin`,
  then `x64-debug`), else the `BOB_ROOT` environment variable (the same two places), else `PATH`. A failed lookup names
  every place it looked.
- **QEMU:** bob.json5 `qemu`, the option Build > bob > QEMU, `PATH`, `C:\Program Files\qemu`. **OVMF:** bob.json5
  `ovmf`, the option, `share\edk2-x86_64-code.fd` beside QEMU.
- **No bob.json5** in a folder with `.bob` files: the build area says so and shows **Create bob.json5**. It opens a
  draft as an unsaved tab (nothing written until saved): a target per `program` unit (named by the unit, `-2` on a
  clash), and `modules` from the folders holding `module` / `lib` units. Build output, `.`-folders and `node_modules`
  are not scanned.

## 3. Building

- `BobBackend::buildSteps` (B-2) gives one `bobc` step per unit, which the session runs through `build::Process`, so
  cancel, low priority and output streaming work as for CMake.
- **Diagnostics.** Add a bobc format to `DiagnosticParser`. Better: ask bobc for machine-readable output
  (`--diagnostics=json`, one object per line: file, line, column, end line/column, severity, id such as
  `sema.platformHosted`, message, notes with their own locations, fix-its).
  - Checked 2026-12-20: there is no such mode. The text form is `path:line:col: severity: message [code]`, then the
    source line, a caret line, and `fix: replace '...' with '...'` lines.
  - Its first line is the clang shape `DiagnosticParser` already reads. A bob `OutputParser` (B-0) only has to take
    the `[code]` off the end and skip the caret and `fix:` lines.
  - JSON is still the better end: it is a small bobc change that pays for itself (the IDE, MCP and the Claude panel all read
  problems). The problem id shows in the Problems list and links to the diagnostic's documentation.
- **Incremental builds.** Checked 2026-12-20: bobc does not skip anything itself.
  - Each `.bobi` carries a fingerprint and records those of the interfaces it was compiled against.
  - A changed implementation keeps the fingerprint: rebuild that module and relink.
  - A changed interface makes bobc name the stale importers ("'shapes' was compiled against a different interface of
    'geometry'"), but it does not rebuild them.
  - So the backend decides what to rebuild: a module whose source is newer than its `.lib`, then the importers whose
    recorded fingerprints no longer match. Rebuilding everything is fine at first.
- **Run and debug** use `outputOf()`. UEFI and freestanding targets run under QEMU: a run configuration per target
  (QEMU command line, firmware path, serial output to the Output pane, the isa-debug-exit code as the exit code).

## 4. Editing

| Feature | How | Phase |
|---|---|---|
| Highlighting, folding, brackets | A bob lexer in `lex` (`bob_lexer`, `bob_language`), next to the C++, CMake and JSON5 ones. Lossless, like them. Reserved words, `@[attributes]`, keyword selector parts (`at:`, `put:`), string (with `\(` interpolation) and character literals, `#` and `#{ }#` comments. (bob has no `#symbols`: `#` always starts a comment.) | B-1 (built) |
| Outline and breadcrumbs | From the lexer at first (unit, imports, classes, protocols, records, enums, sections, fields, `msg` declarations, `extends`); later from bobc. | B-1 (built) |
| Diagnostics while typing | From bobc's front end (below). | B-3 |
| Go to definition, find references, rename, hover types, completion after a send | From bobc's front end (below). | B-3/B-4 |

*(Superseded 2026-12-25: the front end is linked in, see "bobTooling as built".)*

**bobc as a language server, out of process.** cpp_codetools links LLVM 23's libclang and LibTooling (`D:/code/LLVM-23.1.2`). bobc links
its own LLVM. Checked 2026-12-20: bob's presets use the same LLVM 23.1.2 roots (`BOB_LLVM_ROOT`; 22.1 or later
works), and `bobSyntax` and `bobSemantic` (the front end) don't use LLVM at all. In-process use of the front end is
therefore possible later. Linking both into one process risks two LLVM versions in one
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

Built 2026-12-28 on bobc's `-g` (CodeView, a PDB and a Natvis; bob's `docs/debugging.md`): see "B-6 as built" below.
Still ahead, in `bob-proposal-debugging.md` §6: the sidecar, the `bob_*` MCP tools and bob expressions.

## 7. Designer

newui is being ported to bob (`newui-bob`). When that is usable, the Designer edits `.newui` files the same way, but
its codegen (controller wiring, field and method insertion) must write bob instead of C++. That needs the bob
equivalents of `cpptools_codegen`'s planners, built on the bobc server's `outline`/`definition` (§4) the way the C++
planners use libclang. Later than everything above.

## 8. Phases

| Phase | Deliverable | Exit test |
|---|---|---|
| B-0 Backend interface (**built and committed 2026-12-20**, see "B-0 as built") | `build::Backend`; the CMake code moved behind it; no behaviour change. | All `cppbuild_tests` and `codetools_guitests` pass unchanged. |
| B-1 Editing (**built 2026-12-20**, see "B-1 as built") | `lex` bob lexer and language; highlighting, folding, lexer outline. | `lex_tests` over bob's own `tests/programs`; open a `.bob` file and see it highlighted. |
| B-2 Build and run (**built 2026-12-20**, see "B-2 as built") | Project detection, `bob.json5` (or bobc's own format), `BobBackend`, bobc diagnostics in Problems, run configurations (exe, and QEMU for UEFI). | Build a bob example with an error; click the problem; fix; build; run. |
| B-3 bobc server (**built 2026-12-21**, see "B-3 as built") | `bobc --serve`: diagnostics while typing, outline, definition, hover. | Typing an error shows a squiggle within a second; F12 on a selector opens its declaration. |
| B-4 Navigation and refactoring | References, rename, completion after a send. | Rename a selector across modules as one undo step. |
| B-5 bob views | Dispatch, effects, ownership, layout (§5). | Each view on the bob test programs. |
| B-6 Debugging (**built 2026-12-28**, see "B-6 as built") | `bob-proposal-debugging.md` §6 inside the IDE. | Break in a bob method and see `Window>>draw:` in the call stack. |

B-1 (built) and B-2 are small and independent of bobc changes beyond the diagnostics format. B-3 onwards needs bobc work,
so its order follows the bob roadmap.

B-0 as built (2026-12-20).
- **`include/build/backend.h`**: `Backend`, `Choice`, `TargetInfo` and `Action` (moved from session.h), and
  `detectBackend`.
  - A `CMakeLists.txt`, `CMakePresets.json` or `CMakeUserPresets.json` gives `CMakeBackend`; anything else gives none.
  - The bob check (B-2) goes after CMake's, with a comment that CMake wins when both are present.
- **`build::CMakeBackend`** (`cmakebackend.h/.cpp`): today's CMake code, moved.
  - It reads the presets, and the File API on a loader thread of its own, sequenced so a later read wins.
  - `prepare` captures the VS environment through `DevEnvironmentSource` and finds cmake.exe.
  - `needsConfigure` is the old "configured" check: a cache, a File API reply, and compile_commands.json where the
    generator writes one.
  - The configure command requests the File API queries first. The build command is unchanged (`--preset`,
    `--target`, `--clean-first`, `--parallel` for Ninja).
  - Its parser is the existing `DiagnosticParser`.
  - CMake-only accessors: `presets()`, `model()`, `cmakeExe()`.
- **`DevEnvironmentSource`** (devenv.h) is the captured VS environment, shared by every backend the session makes. A
  folder switch doesn't capture it again, as before, and a failed capture is tried again next time.
- **`OutputParser`** (diagnostics.h) is the parser interface; `DiagnosticParser` implements it.
- **`BuildSession`**:
  - Its public API is today's, except: `choices()` returns `Choice` (id, display name), and `presets()` and
    `cmakeExe()` moved to `cmakeBackend()`.
  - New: `backend()`, `cmakeBackend()`, `outputOf(target)`, and `setFolder(folder, backend)` for a given backend.
  - `model()` stays as a forward to the CMake backend's model, because the unchanged cppbuild tests use it.
  - `setFolder` on the same folder keeps the backend when its kind is the same, and re-reads its project files.
  - `version()` is the session's counter plus the backend's. When the backend is replaced, the old one's count is
    added in, so it never goes back.
  - The "nothing to build" message is unchanged; it lists what it recognises.
- **Callers changed:**
  - BuildController: `build::Choice`.
  - `build_presets`: the same output for CMake through `cmakeBackend()`; for other kinds, `{id, name, buildDir}` per
    choice.
  - The `cmake_*` tools reach the model through `cmakeBackend()`, and say "the folder is not built with CMake" for
    another kind.
  - RunController's "no CMake project" became "the folder has nothing to build".
  - ExplorerController, WorkspaceController, RunTarget, IdeWindowController and the other MCP build tools are
    unchanged.
- **Not through the session, as before:**
  - The class edits' CMake line (`cmakemodel::planAddSource`) uses the explorer's own File API model
    (`ProjectExplorer::cmakeShared`), not the build's.
  - The explorer's own configure (`ProjectExplorer` runs cmake when the reply is missing) is left as it is.
  - Both are CMake-only by nature; bob's equivalents come with B-2.
- **`outputOf`** is on the interface and the session. Run and Debug still read `TargetInfo::artifact`, which the CMake
  backend fills from the same File API data.
- **Tests** (`unittests/test_build_backend.cpp`, in cppbuild_tests; test_build.cpp unchanged):
  - detectBackend: CMakeLists, presets only, nothing;
  - the session keeps its backend for the same folder, and its version only rises across a backend swap;
  - a fake backend's build: configures first, runs in the environment `prepare` gave, streams the fake compiler error,
    reads it with the backend's parser, reports "Build failed: 1 error" and the targets it left, and doesn't configure
    a second time;
  - cancel stops a fake backend's run ("Rebuild cancelled");
  - a failed `prepare` is a problem, and nothing runs.
- **Results:**
  - cppbuild_tests 36/36: the 31 existing, with real Ninja builds, plus the 5 new.
  - ide 28, claudepanel 116, cppdebug 77, nativeeditcontrols 1265; checkViewOwnership clean.
  - The full GUI suites: codetools_guitests 93/93; guitest_tests 30 passed and 2 skipped, the same 2 as before (a
    sample needing CMake, and the VS-hosted test).

B-1 as built (2026-12-20; bob `abc8ef9`, read only).
- **Open after B-1:** ~~the `}` outdent matches braces by count~~ (fixed with B-2: it matches with the language's
  lexer tokens, C++, CMake and bob); the breadcrumb and outline are lexer-only (B-3 replaces them with bobc's); no bob icon (`.bob` uses the source icon).
- **The lexer** (`include/lex/bob_lexer.h`, `src/lex/bob_lexer.cpp`, `lex::BobLexer`): bobSyntax's rules
  (`src/syntax/lexer/lexer.cpp`, `literals.cpp`), not the plan's examples.
  - Token kinds as bob's: identifier, keywordSelector (`at:`; the colon is part of it, never before `=`, never after a
    reserved word), the 22 reserved words, integer / real / version literals, string, stringHead / stringMiddle /
    stringTail (`"a \(x) b"`), char, binary operators, `:=`, `->`, punctuation and `@[`.
  - Numbers: decimal, `0x`, `0b`, `_` separators, reals with exponents, suffixes `i8`..`i128`, `u8`..`u128`, `r32`,
    `r64` (an integer with an `r` suffix is a real), versions (three or more dotted integers). What bob's
    `decodeNumber` rejects (unknown suffix, no digits, hex or binary real, integer suffix on a real, over 64 bits) is
    flagged invalid.
  - Strings and chars: one line, escapes `\n \t \r \0 \\ \" \' \u{...}` checked as bob does; interpolation nests,
    with the paren count per level in the lexer state, and never crosses a line end.
  - Comments: `#` to the line end, `#{ ... }#` over lines (not nested), carried across lines in split mode.
  - Invalid as in bob: `~`, `@` without `[`, non-ASCII outside strings and comments.
  - Lossless and incremental like the C++ lexer (relexing from a line start; the block comment and interpolation
    state is saved per line).
  - `bob::dumpName` gives bob's own token names, for the comparison below.
- **Highlighting** (`bob_language.h/.cpp`, `bobLanguage()`), with two new theme roles in `lex`, `Type` and `Function`
  (light and dark colours; HighlightController maps them to `type` / `function` styles):
  - reserved words keyword, `nil` / `true` / `false` constant; keyword selector parts function;
  - `@[`, each attribute name and the closing `]` preprocessor;
  - the contextual words (`program lib module import use class record extends enum type namespace public private
    interface implementation inherits implements msg unsafe error pre post cFunction`) are keywords only where they
    declare, else plain names;
  - class names as types after `class` / `record` / `extends` / `enum` / `type` / `inherits` / `implements`, after `->`,
    a field's type, and a parameter's type on a `msg` line; the selector after `msg` as a function.
- **The outline** (`bob_outline.h/.cpp`, `lex::bob::outline`): unit (kind and version), imports and uses, namespaces,
  interface / implementation sections, classes (a class with `@[protocol]` is a protocol), records, enums, `type`
  aliases, `extends`, `public { }` / `private { }` sections, fields (with their type), messages by selector (`frame`,
  `at:put:`, `count:=`, `+`, with `-> T`; also the `at :` and old `at: i:T` forms), and unit-level globals; each with
  its first and last line.
  Since 2026-12-28 also `generic [T: type] { }` (named by its blanks) with `requires T { }`, classes and extensions in it; an extension's name is its
  whole target (`array of: T`). Both as bob's own outline has them, which the IDE now takes over too.
- **The editor** (CppEditor):
  - `.bob` and `.bobi` are `FileKind::Bob`: `analyzeBob` colours them and folds every multi-line `{ }`, multi-line
    `#{ }#`, and run of two or more comment-only `#` lines. No libclang pass. The explorer counts their lines; `.bob`
    has the source icon, `.bobi` the header one.
  - The breadcrumb: a Label above a bob file's text with the path to the caret (`setters > Box > public > frame`);
    clicking it opens the whole outline as a menu, and an entry goes to its line. Rebuilt when the colours pass lands.
  - For every language with a lexer (C++, CMake, bob), new: Ctrl+/ toggles the line comment (`//`, `#`, `#`) over the
    selected lines at their common indent; Enter keeps the indent and the file's line break, one level more after a
    `{`, and between `{` and `}` puts the `}` on its own line; a typed `}` alone on its line lines up with its `{`
    line. The text transforms are plain functions (`EditorTyping.h`).
  - newui: `TextControl::onCharTyped` (a character was typed), `VK_OEM_2` maps to `vkForwardSlash`, and an automation
    query `textStyles` (a TextControl's styled ranges and folds; the GUI driver's `App::textStyles`).
- **Tests:**
  - lex_tests (11 new, 96 in all): golden tokens for every literal and comment form, interpolation, selectors and
    `:=`, operators and invalid characters; relexing after an edit; highlighting; outline goldens (a module with
    imports, sections, fields and messages; a protocol, record, enum, type alias, extends, global and namespace;
    setters).
  - On bob's own 152 programs (`tests/programs` and `examples`; `CPPCODETOOLS_BOB_ROOT`, default `D:/code/bob`,
    skipped without a checkout): each round-trips byte for byte, split and unsplit; **every token matches
    `bobc --dump-tokens`** (kind, line and text, on all 152, none with lex errors); and **the outline finds exactly
    the declarations `bobc --dump-ast=json` has** (1830: units, imports, namespaces, classes, records, enums, type
    aliases, fields and messages, by name or selector and line).
  - nativeeditcontrols_tests: EditorTyping (5) and EditorFileKinds (bob kind, bob folds, the breadcrumb shown only for
    bob).
  - codetools_guitests `CodetoolsBobGui`: opens bob's `tests/programs/run/setters.bob` from the explorer; checks the
    styles (comment, keyword, type, number, preprocessor, function, string), the folds (a class body, the leading
    comment run, none for a one-line block), the breadcrumb at a field, the outline menu and a jump from it, Ctrl+/
    on and off, and Enter / `}` keeping a CRLF file's shape.
- **Results:** lex 96, nativeeditcontrols 1272, newui 2153 and the other suites pass; checkViewOwnership clean;
  codetools_guitests 94/94; guitest_tests 29 passed and 3 skipped (two monitors at 100% for the DPI test, a sample
  needing CMake, and the VS-hosted test).
- **Differences from bob found:** none left in tokens or declarations. Two quirks, not in the test programs: bob's
  lexer lets a backslash at a line end swallow the line break inside a string (ours stops the string at the line
  end, as the editor needs), and a keyword part written `toString : (t: T)` (space before the colon) is one selector
  part to bob, which the outline now reads the same way.
- **The plan's examples got wrong:**
  - no `#symbols`: `#` always starts a comment, and comments are `#` and `#{ }#`, never `//`;
  - no `protocol` keyword: a protocol is `@[protocol] class X { msg ...; }`;
  - `class`, `record`, `program`, `module`, `import`, `public`, `msg` and the rest are contextual words, plain names
    elsewhere; only 22 words are reserved;
  - a setter is declared `msg count := (n: T)` (selector `count:=`), and a parameter is `(name: Type)`;
  - `.bobi` interfaces are written by the compiler (from a `module` / `lib` unit), not by hand. (`bob.json5` in §2 is
    this plan's own proposal for a project file, since bob has none; it is a B-2 decision, not a bob fact.)

B-2 as built (2026-12-20; bob `abc8ef9`, read only).
- **Follow-up from B-1:** the typed `}` outdent (`EditorTyping::outdentClosingBrace`) takes the editor's language
  (C++, CMake or bob) and matches braces with its lexer's tokens: a brace in a string, a comment or a bob `#{ }#`
  doesn't count, and a `}` typed inside one changes nothing. Test: `EditorTyping.BracesInStringsAndCommentsDoNot...`.
- **`bob.json5`** as in §2 (`include/build/bobproject.h`, `src/build/bobproject.cpp`, namespace `build::bob`):
  - `parseProject` / `readProject`;
  - `unitOf` / `readUnit`: a file's unit kind, name and imports from the B-1 lexer outline (cppbuild now links `lex`);
  - `buildOrder` and `bobcCommand`, described below;
  - `findBobc`;
  - `hasSourcesWithoutProject` and `draftProject` ("Create bob.json5");
  - `planUefiRun`.
- **The import order** follows bobc's lookup. Each import is looked for in the importer's folder first, then in each
  `modules` folder, never in subfolders.
  - A `.bob` whose unit is a module or lib with that name (not its file name) is compiled, before whatever imports it.
  - A `.bobi` with no source is taken as prebuilt and skipped.
  - A missing module is an error naming the importer and the folders searched.
  - A cycle is an error naming it: `import cycle: a -> b -> c -> a`.
- **The bobc command line** for each unit, in this order:
  - `bobc <file> -o <output>`;
  - for the target's main file only, its kind's flags;
  - `--module-path=<output folder>`, then each `modules` folder;
  - the profile's flags, then the target's.
  - A module's `-o` is `<output>/<name>.lib`, and bobc writes the `.bobi` beside it.
- **The `Backend` interface changed:** `buildCommand` became
  `buildSteps(choice, action, target, steps, error)`, which returns a list of `BuildStep`s. Each step is a command, or
  in-process `work` (bob's Clean).
  - A failed plan is an error before anything runs.
  - No steps means "Everything is up to date.", and an empty `configureCommand` means "Nothing to configure."
  - The session stops at the first step that fails.
  - New `problem()`: why there are no choices (bob.json5's errors).
  - `CMakeBackend` returns its one `cmake --build` step.
- **`build::BobBackend`** (`bobbackend.h/.cpp`). `detectBackend` picks it when there is a bob.json5 and no CMake
  files; CMake wins when both are there.
  - The choices are the profiles. `needsConfigure` is false. The targets come from bob.json5 (exe / uefi / library;
    artifact = `outputOf`).
  - `prepare` finds bobc (the error lists where it looked).
  - **Build of a target:** its modules in import order, then its main file. A module two targets share is compiled
    once per run.
  - **Up-to-date skipping is done** (on Build; Rebuild compiles everything). A module is skipped when its `.lib` and
    `.bobi` exist and are newer than:
    - its source;
    - bob.json5;
    - the `.bobi` of each module it imports.
    - A module this run recompiles counts as changed for everything that imports it.
    - A program also has to be newer than every module `.lib`.
    - Times only: bobc's interface fingerprints are not read. A changed implementation with the same interface still
      rebuilds the importers, which is safe but more than needed.
  - **Clean** deletes the files the build writes for each unit, and nothing else in the folder: the exe / efi / dll /
    lib, the `.bobi`, and a dll's `.lib`, `.h` and `.exp`.
  - **Tool paths** come from `build::setBobToolOptions`. BuildController feeds it from the IDE's settings before each
    run: `CodeTools.bob.root`, `.qemu` and `.ovmf`, under Options > Build > bob.
- **`BobOutputParser`** (diagnostics.h) reads bobc's output:
  - `path:line:col: severity: message [code]`: the code goes on `Diagnostic::code` and is taken off the message.
    Relative paths are resolved against the folder.
  - The source and caret lines are skipped.
  - `    fix: replace 'X' with 'Y'` attaches to the diagnostic before it. `Diagnostic` gained
    `std::vector<FixIt> fixes`: the Problems description shows "(fix: replace 'X' with 'Y')", and MCP's problems
    have `fixes: [{replace, with}]`.
  - Driver errors (`bobc: error: ...`) and lld-link's are file-less problems. "2 errors" and other lines are ignored.
  - Problems click to their place as CMake's do.
- **IDE:**
  - **The build toolbar** has a **Create bob.json5** button, shown only for a folder with `.bob` files and no
    bob.json5, with "This folder has .bob files but no bob.json5." in the status. It opens the draft as an unsaved tab
    (`DocumentsController::openNewText`).
  - **bob.json5 is watched:** the poll compares its timestamp. Made, edited or removed, the backend is detected
    again, so saving the draft turns the folder into a bob project with no reopen.
  - **The build status** shows bob.json5's errors when there are no profiles.
  - **Run:**
    - An exe target runs like a CMake one.
    - A uefi target (`EFI application`) runs under QEMU (bob's docs/boot.md command line, `-serial stdio`, output in
      the Program tab). Its `.efi` is copied to `<output>/<target>.esp/EFI/BOOT/BOOTX64.EFI`.
    - Without QEMU or OVMF, the message names what is missing and where it looked.
  - **Start Debugging:** on a bob exe it builds with `-g` and launches it under the debugger (B-6). On a uefi target it runs under QEMU and says it can't be debugged yet.
- **MCP:**
  - `build_presets` has `kind` (cmake / bob) and the profiles as choices, plus bob.json5's errors in `errors` and a
    note when there is no bob.json5.
  - `build_select` and `build_run` work unchanged.
  - The `cmake_*` tools say "the folder is not built with CMake (it builds with bob; see build_presets)".
  - New command `build.createBobProject`.
- **Tests:**
  - `unittests/test_bob_build.cpp` (in cppbuild_tests, 14 tests):
    - bob.json5 reading and each error;
    - units from the outline;
    - the import order, including a unit found by name, a prebuilt `.bobi`, a missing module, a wrong main kind and
      a cycle;
    - the bobc command lines per profile and kind;
    - the bobc lookup order;
    - the parser on bobc output captured from real runs (`unittests/fixtures/bob`: syntaxError, notYet, setterFix,
      importNotFound, lintWarning, driverError);
    - Create bob.json5 on a folder;
    - detection and the choices;
    - the build steps, covering modules first, shared modules once, up to date, a changed module, Clean, and a missing
      module;
    - the no-project message;
    - the uefi plan;
    - a real build with bobc (an error in the module, fixed, the run prints "twice 21 is 42", then up to date).
  - GUI (`guitest/codetools_bob_tests.cpp`):
    - `ABobProjectBuildsModulesFirstShowsItsProblemsAndRuns` is the exit test. The build fails in the module, before
      the program; the problem opens line 4; it is fixed with keys; the next build compiles the module before the
      program; Ctrl+F5 prints "twice 21 is 42".
    - `CreateBobJson5DraftsOneAsAnUnsavedTab`: the button, the draft, nothing on disk until Ctrl+S, then a bob
      project.
- **Results:**
  - cppbuild 50, nativeeditcontrols 1273, lex 96, newui 2153, cpptools 120, codegen 162, ide 28, claudepanel 116,
    classmodel 17, analysis 35, cppdebug 77; checkViewOwnership clean.
  - codetools_guitests 96/96; guitest_tests 30 passed and 2 skipped (Templates code size, VS-hosted).
- **Open after B-2:**
  - no QEMU run was tried for real (no QEMU here); the command line is bob's docs/boot.md one;
  - no PDBs (bobc);
  - fingerprints aren't read;
  - `.json5` files open as plain text;
  - bob.json5's `modules` folders are not recursive;
  - the explorer's Products view doesn't show bob targets yet.
- **bobc changes that would have made this easier:**
  - **JSON diagnostics** (`--diagnostics=json`). Fix-its carry no location (only the text to replace), and the
    message is UTF-8 with no stated encoding.
  - **A `--deps` / `--imports` query.** Then the IDE wouldn't need its own lexer outline to find imports and wouldn't
    have to repeat bobc's lookup order.
  - **The importer's folder is searched before `--module-path`.** So a stale `name.bobi` beside the sources shadows the
    one the build just wrote. The IDE can't stop this, only avoid writing there.
  - **No rebuild of stale importers.** bobc names them; a `--rebuild-stale` (or a fingerprint query) would let the
    IDE skip work by interface rather than by time.
  - **Debug info** (`-g` and lld-link `/debug`), needed for any source-level debugging.
  - The driver's errors (`bobc: error: input file ... not found`) carry no code.

B-3 as built, first slice (2026-12-21). Decided at the start: `bobc --serve` lives in the bob repo (§9 q2-3), and the IDE
is only a client.
- **In bob** (`src/serve`, library `bobServe`, no LLVM; bob's `docs/serve.md` is the protocol):
  - `serve::Workspace` holds the open documents and answers with plain structs: diagnostics (with codes and fix-its
    that have ranges), outline, definition, hover. It wraps `query::Session`, so analysis is exactly bobc's front end,
    minus compile-time evaluation.
  - `serve::Server` is the JSON-lines loop. A reader thread queues lines; a `change` with a newer one for the same
    document queued is stored but not analyzed, so fast typing analyzes only the latest text.
  - `bobc --serve` takes `--module-path`, `--profile`, `--entry`, `--reflect-max` and `--contracts` as defaults;
    `open` can override them per document.
  - Tests: `tests/serveTests.cpp` (12). They cover the JSON, each answer, an imported module's interface, the
    protocol's errors and the queued-change coalescing. A sweep asks for definition and hover at every word of
    bob's `tests/programs/run` programs: no crash, and every in-file definition lands on a name. bobTests stays
    541/541.
- **In the IDE:**
  - `build::BobServer` (`include/build/bobserve.h`): the child process (`build::Process` with a stdin pipe),
    requests with handlers on its worker thread, diagnostics as `BobDiagnostics`. `jsonQuote` moved from
    claudepanel to `mcp/json.h` so both use it.
  - **Shared with C++ (added 2026-12-21, after the first slice):** `codetools::LanguageController` (`ide/LanguageController.*`)
    is the base of a language's editor tooling. It polls the tabs every 200 ms (paths, `editVersion()`, plus the
    subclass's `pollKey()`), hooks each editor of its language (`CppEditor::onPointerRest` after 500 ms of rest, plus
    whatever `connectEditor()` adds; dropped with the editor), calls `documentsChanged()`, and opens what Go to
    Definition finds (`definitionFound()`, or "no declaration found"). `LanguageCommandsController` owns F12 and routes
    it to the language of the selected tab. Subclasses, all owned by the window's root:
    - `BobLanguageController`: below.
    - `CppLanguageController`: the editor's own libclang parse. New `cpptools::Session::describeAt` (hover text: "local
      int total", "method int Item::cost() const", "struct Item" plus its `///` brief comment) and `definitionAt` (the
      definition, or from a definition its first declaration; headers too). `CppEditor::describeAt` / `goToDefinition`
      run them on a worker (`HighlightController::requestLookup`) and answer with `onDescribed` / `onDefinitionFound`.
      Macros aren't seen (no preprocessing record); columns are libclang's bytes.
  - `codetools::BobLanguageController` (`ide/BobLanguageController.*`, a `LanguageController`):
    - On a change it opens, changes and closes the server's documents to match the bob tabs.
    - The server is started with the first bob tab and stopped with the last. It is restarted when bobc or the
      module folders change (bob.json5's `modules` plus the selected profile's output). After a failed start it
      isn't retried until they change.
    - A uefi or freestanding target's main file opens with that profile.
  - Diagnostics are squiggles through `showBuildProblems` on their own layer ("bobc --serve"), with the code after
    the message. Ones for an older version than the last sent are dropped.
  - **Edit > Go to Definition (F12)** on a bob tab: the caret's line and column (code points) go to `definition`, and
    the answer opens with `openAt`. A declaration in an imported module opens its `.bobi` interface.
  - **Hover:** resting the pointer on a name asks the server (`hover`) and shows its answer in the editor's tooltip
    (`CppEditor::showHover`; dropped if the pointer moved or the text changed). Problems still win: a squiggle's message
    shows instead. The tooltip hides on a key, a click or an edit, and once the pointer is off the editor's window (a
    100 ms watch while it shows: no mouse-leave comes when the pointer goes to another tab or a dialog; a tooltip left
    up broke the class diagram test's Find by Name). C++ hover reparses first when the kept parse lags the text
    (`Session::holds`), so it never describes the name that used to be there.
  - The server's start, and why it couldn't start or stopped, go to the Output pane and the status bar.
- **Tests:**
  - `unittests/test_bob_serve.cpp` (cppbuild_tests): it parses diagnostics lines, and a request with no server
    answers at once. Against the real bobc it covers diagnostics, an error appearing and its version, definition and
    hover, an error answer, and stop, with a non-ASCII path. It is skipped without a bobc that has `--serve`.
  - GUI `CodetoolsBobGui.TypingAnErrorShowsBobcsSquiggleF12GoesToTheDeclarationAndHoverSaysWhatANameIs`, the exit
    test. `price` becomes `pricey` and the squiggle shows (159 ms in the first run). Backspace clears it, F12 on `cost`
    in `item cost` puts the caret on line 5, and hover says "local total: int64" and "msg Item>>cost ...".
  - C++: `SessionHoverTest` / `SessionDefinitionTest` (cpptools_tests, 3) and GUI
    `CodetoolsGui.HoverSaysWhatACppNameIsAndF12OpensItsDefinition` (hover on a local, a struct with its doc comment and
    a method; F12 on a call opens `item.h` at the definition).
- **Found on the way:**
  - `CppEditor::publishUnsavedText` publishes C++ files only, so bob edits never reach WorkspaceInfo. The controller
    reads `CppEditor::editVersion()` (new, read-only) instead.
  - `showBuildProblems` with the same run number and fewer problems returns early. A live source that replaces its
    marks needs a new run number on every call.
- **Not in the first slice** (all built since, below): the outline from the server, `.bobi` to source, importers of an
  open module's unsaved text, diagnostics in Problems.

B-3 as built, the rest (2026-12-21). The repo is named for each change.
- **The outline from the server.**
  - bob: `outline` answers carry `version` (the text they describe), since queued changes coalesce.
  - IDE: `BobServer::outline`. `BobLanguageController` asks after every open and change, and also when an edit is undone
    back to the text the server has. It hands the answer to `CppEditor::setServerOutline(editVersion, items)` if the
    text is still the one sent.
  - `CppEditor::refreshOutline` uses the server's outline while its version is the editor's `editVersion()`, and the
    lexer outline otherwise (while typing, and while the server starts).
  - bobc's outline has enum members (`OutlineKind::Member`, new in `lex::bob`), which the lexer's doesn't.
- **`.bobi` to source.**
  - bob records where an interface came from: `writeInterface(..., sourcePath)` writes `source: "<absolute .bob>"` in
    the `.bobi` header, after `depends:`. It is not part of the fingerprint. The driver passes the input file, made
    absolute. `ModuleInfo::sourcePath` reads it back.
  - The server's `definition` maps a declaration found in a `.bobi` to the module's source. It takes the declaration's
    path of names in the interface (class, then message, sections skipped) and finds the same path in the source's
    outline (an open document's current text, else the file).
  - The source is the recorded one, else `<module>.bob` beside the importer or in a module path. The IDE passes
    bob.json5's `modules` folders as module paths, so a `.bobi` without `source:` still finds a module kept there.
  - The answer is the source location, with `interface: {path, range}` for the `.bobi` place. When no source is found
    it is the `.bobi`, as before. The IDE opens whatever path comes back.
- **Unsaved imported modules (bob).**
  - `AnalyzeOptions::interfaces` (module name to `InterfaceText{path, text, source}`) is used before any `.bobi` on
    disk.
  - The workspace gives each analysis the interfaces of the other open modules. Each is written from its current text
    with `writeInterface` and cached until that text changes. A module whose interface can't be written falls back to
    the `.bobi`.
  - `Workspace::importersOf(path)` finds the open documents whose analysis took that module, directly or through
    another open module, and drops their analyses. It works from what each one's last analysis imported, and from its
    `import` lines, so one whose import wasn't found yet still counts.
  - The server pushes importers' diagnostics after an `open`, `change` or `close` of a module (on close they go back
    to the `.bobi`). The IDE needed no change: those are ordinary `diagnostics` notifications.
- **Problems panel.**
  - `BuildController::setLiveProblems(source, file, problems)` takes a live source's problems per document; an empty
    list clears them. They are listed after the class edits' and before the build's. A build problem equal to a live
    one is left out, and the summary counts what is listed.
  - `BobLanguageController` feeds it the server's diagnostics, as `build::Diagnostic` with tool "bobc --serve". It
    clears a document's rows when the tab closes, or when the server stops (the stop handler used to forget the
    documents before clearing their marks, leaving squiggles; fixed).
  - `build::FixIt` has an optional range (line/column to endLine/endColumn, code points). `replace` is what the range
    held when the problem was reported, taken from the text the server analyzed or from the file the build compiled.
  - `BuildController::applyFix`: opens the file, checks that the range still holds `replace`, and replaces it in one
    `HistoryTextModel` group. If the text has changed it says so and does nothing.
  - Where a fix is applied from:
    - Problems' new "Apply fix" button, enabled for a row with a ranged fix.
    - **Edit > Quick Fix (Ctrl+.)**: the ranged fixes of the problems on the caret's line, as a menu at the pointer.
  - newui: Ctrl+. never reached a command, because key-downs of `VK_OEM_PERIOD` / `VK_OEM_COMMA` became no key when
    Ctrl typed no character. Both are now `vkPeriod` / `vkComma`, as the brackets and `/` already were (utils.cpp).
- **`bobc --diagnostics=json` (bob).**
  - One object per line on stderr: the server's diagnostic writer (`serve::problemsOf` + `serve::diagnosticLines`,
    so bobCompiler now links bobServe) plus `path`. The "N errors" line stays. `--diagnostics=text` is the default.
  - Notes are their own lines, with severity `note` and their location. bob reports a note as a diagnostic of its
    own, never attached to an error, so there is no `notes` array to fill.
  - IDE: `BobBackend::prepare` reads `bobc --help` once per bobc (path and timestamp) and passes `--diagnostics=json`
    when it is listed. `BobOutputParser` reads JSON lines (via `BobServer::parseProblemLine` and `build::toDiagnostic`)
    and keeps the text parser for an older bobc. Build problems from such a bobc carry ranged fixes, so Apply fix
    works on them too.
- **Completion.**
  - bob: `complete` is a request handler. After a receiver and a space (`item |`, `item co|`) it lists the selectors
    of the receiver's static type. That type is read from the expression types, a local's or field's type, or a type
    name for its class side.
  - The selectors are the class's messages, its superclasses' and protocols' (private ones left out), extensions, and
    an enum's members on the type. Otherwise it lists the names in scope: the message's parameters, the locals declared
    before the position, block locals, fields up the class chain, `self` / `super`, the program's messages, and the
    unit's classes, records, enums and imported modules.
  - Filtered by the word typed so far, whose range is in the answer.
  - Not listed: built-in types' messages (`asInt32`, `printString`, ...), which the analyzer knows in code rather than
    in tables.
  - The answer has `receiver` (the receiver's type, empty for names in scope), so a client asking on its own after a
    space shows only selectors.
  - IDE (built 2026-12-22, shared by bob and C++):
    - `CompletionController` (NativeEditControls, owned by each editor's text control) is the list under the caret:
      icon, name and dimmed detail. It narrows as you type (prefix, any case; else contains). Up/Down/Page Up/Page Down
      move, Enter/Tab/click insert (one undo step), Escape closes. It also closes when the caret leaves the word, a
      character that can't be in a name is typed, or the text loses the focus.
    - `LanguageController::complete()` (base) asks the language and shows the answer if the text hasn't changed
      since. A language implements `requestCompletions()` and `triggersCompletion()`.
    - bob: `BobServer::complete`; it triggers on a space after a name, literal or closing bracket, and shows only a
      receiver's selectors when it asked on its own.
    - C++: `cpptools::Session::completeAt` (libclang `clang_codeCompleteAt` against the editor's current text, on the
      editor's lookup worker); it triggers after `.`, `->` and `::`.
    - **Edit > Complete (Ctrl+Space)** asks at the caret in either language.
    - newui: a `PopupFrame` answers `WM_MOUSEACTIVATE` with `MA_NOACTIVATE`, and a root view in a no-activate window
      never takes the focus (created or clicked). Before, a popup took the keys from the editor; DropDownList restored
      the focus by hand. Automation lists a showing popup's views like a dialog's.
    - Typing a letter in a word not asked about yet also asks (both languages; so once per word: not again after Escape
      or when nothing fitted), unless the caret is in a comment or string (the
      editor's colors, and the language's line-comment marker for one not colored yet). An answer that comes after more
      of the same word is typed is still shown, narrowed (`HighlightController::requestLookup(..., evenIfChanged)` for
      C++). Enter on a word already typed out in full is a new line, not a choice.
    - Rows with the same name are one row, "(+N overloads)" in the detail (a class and its constructors, overloads).
    - A click elsewhere closes the list and still lands (newui `PopupFrame::setSwallowsOutsideClick(false)`; a dropdown
      keeps swallowing it).
    - Ranked by how well each name fits what is typed (`CompletionController::fit`): the same name, the same in another
      case, a prefix, a prefix in another case, word starts (`cwt` for `costWithTax:`, `gfn` for `get_file_name`),
      contained, letters in order. Then shorter names for a prefix or word starts, then the language's order. The best
      is selected.
- **Tests.**
  - bob `serveTests` (18), and 561/561 for all of bobTests:
    - the outline's version and enum members;
    - `.bobi` to source by the recorded path and by name;
    - in-memory interfaces, including an importer whose import wasn't found until the module opened;
    - the server pushing importers' diagnostics;
    - `complete` (selectors with prefix, inherited and generated `copy`, enum members, names in scope);
    - the driver's `--diagnostics=json`.
  - cppbuild_tests: JSON lines with ranged fixes (a real bobc capture, `unittests/fixtures/bob/setterFix.json.txt` with
    `setter.bob`), and `textInRange` in code points.
  - GUI (`codetools_bob_tests.cpp`), with the B-3 exit test still passing (squiggle in 165-287 ms):
    - `TheBreadcrumbShowsBobcsOutline`
    - `F12IntoAnImportedModuleOpensItsSource`
    - `AnImportersSquiggleFollowsAnOpenModulesUnsavedText`
    - `AFixItIsAppliedFromProblemsAndFromTheQuickFixMenu`
    - `CompleteListsTheReceiversSelectors` (the list: Ctrl+Space, Down, Enter, undo; a space after a receiver; narrowing;
      Escape; nothing after a keyword)
    - `CodetoolsGui.CompletionListsACppObjectsMembersAfterADot` (`codetools_tests.cpp`: `item.`, narrowing, Enter, undo,
      Ctrl+Space, a click on a row) and `CompletionOpensWhileTypingAPlainWord` (`it` lists `item` and `Item`; Enter on
      `item` typed out is a new line; nothing in a `//` comment); the bob test types `tot` for the local `total`
  - cpptools_tests `SessionCompleteTest` (2), nativeeditcontrols_tests `CompletionListTest` (7).
  - The B-2 test waits for Problems to empty after its build: the live rows follow the typing a poll later.
  - The GUI driver got `openPopupByKey` (a menu a key opens).

bobTooling as built (2026-12-25). bob's front end is compiled into the IDE (bob's docs/tooling.md, spec
`bob-proposal-tooling.md`); `bobc --serve` is only the fallback after crashes (below); "the server" in "B-3 as built" is this now.
- **CMake.** `CPPCODETOOLS_BOB_ROOT` (default `D:/code/bob`) names the checkout; its `bob::tooling` is linked into `cppbuild`.
  Whatever is in that checkout is compiled, so a half-done change there can break this build. Without a checkout the IDE
  builds with bob analysis off, and Symbols says so.
- **`build::BobAnalysis`** (include/build/bobanalysis.h): a `Workspace` on a thread of its own with an 8 MB stack. Requests go
  in order and before checking; a changed document is checked first, then its importers, then the rest. A bug in bob
  (`InternalError`), out of memory and a document that isn't open are caught per request. `stop()` waits 2 s for an
  analysis and then leaves the thread behind. Crashes and endless loops: "Crash containment as built" below.
- **`BobService`** (ide): the one analysis for the tabs, Symbols and the diagrams. It has every `.bob` file of the folder
  open (at most 2000), unsaved buffers over the disk, tabs over both. So an import is checked against the module's text as
  it is now: no build and no open tab needed. Of two files with one module name, bob takes the last by path.
- **Class edit checks** use a `BobAnalysis` of their own, so the shared one never sees an edit that isn't made.
- **bobc** is only needed to build and run. The project's `bobc --version` is compared with the front end built in, and a
  difference is said once in Output and the status bar.
- **Completion** works on an unfinished line (`Console `).
- **References and rename** (2026-12-27): `Workspace::references`, `prepareRename` and `rename` behind `BobFrontEnd`, so `bobc --serve`
  answers them too. Edits are dropped if a document changed since. UI: feature-roadmap.md, feature 10.
- Tests: `BobAnalysis.*` (cppbuild_tests), `BobClasses.*` (ide_tests), `CodetoolsBobGui.*`.

Crash containment as built (2026-12-26). A fault in bob costs one file its analysis, not the IDE.
- **Two front ends, one interface** (`build::BobFrontEnd`): `BobAnalysis` in this process, `BobServer` (`bobc --serve`) in one of
  its own. `makeBobFrontEnd` picks. `BobContainment` says where dumps go, the time limit, and who hears of a `BobFault`.
- **The filter.** The worker's loop runs under `__try/__except` for access violation, stack overflow, illegal instruction,
  integer division by zero and array bounds, and only while bob's code runs (`inBob`): a fault in one of our handlers
  still ends the IDE. 64 KB of stack are kept back for the filter, which only wakes the *watcher* thread and waits; the
  watcher writes the dump. bob and `cppbuild` are built `/EHsc`, so no destructor runs on the way out: that leaks the
  workspace, as intended, and a lock held at that moment would stay locked.
- **Locks and answers.** So no lock is held while bob runs. One was: a check was queued with the queue's lock held around
  `Workspace::keyOf`; the worker now makes that key itself, before locking. Answers are copies (bob's contract). The
  request bob was in and those waiting are answered with `ok == false`, so nobody waits for the lost thread.
- **Dumps**: `%LOCALAPPDATA%\codetools\workspaces\<folder>\bob-crashes\bob-crash-<time>-<process>.dmp`, with a `.txt` naming
  the request, the document and its version, and the front end. Not cleaned up. A single file opened without a folder has
  no private folder and gets no dump.
- **Quarantine** (`BobService`): the document bob was on is left out until its text changes (a hash is kept) or "Try again"
  on the line above its text (`EditorNotice`). Its row in Problems is a warning, since Problems doesn't list notes.
  An `InternalError` quarantines too, but the analysis goes on. Files that import a quarantined module may show it missing.
- **Second crash** of the session: bob moves to `bobc --serve` until the IDE closes. Options > Text Editor > bob > "bob
  analysis" picks that from the start. Without a bobc, analysis is then off, and the message says how to set one. A bobc
  that ends blames the document it was on; three ends with no document to blame turn analysis off.
- **Time limit** (Options > Text Editor > bob > "Analysis time limit", 30 s): the document is quarantined and a fresh analysis
  starts. **The abandoned thread keeps using a core until the IDE closes**, one per loop: Windows has no safe way to end
  it. It doesn't count towards the move to a separate process. A `bobc --serve` over the limit is simply ended.
- **Class edit checks** run where the shared analysis does. A crash there counts, and the edit's review says the edit
  wasn't checked rather than showing no errors.
- Tests: `bob_fault_tests` (guitest/, a console program: no window or input, Debug only), `BobServe.*` (cppbuild_tests), and
  `CodetoolsBobGui.ACrashInBob...`, `ASecondCrash...`, `AnInternalError...`. The hook is a `# bob-test-fault: null|stack|loop|internal`
  line in a document, compiled into Debug builds only and off without `--test-bob-faults`.

- **Left before CL-6 (bob in the class view)** (all done 2026-12-24, see "CL-6 as built" in class-view-plan.md):
  - The server's outline has classes, fields with their declared type text, and messages with their return type text.
  - It has no access: whether a member is in `private { }` or `public { }`, `isPrivate`, or `@[static]`.
  - It has no resolved types (the field's `Type`, a message's parameters with labels and types).
  - It has no superclass and protocols as resolved names (only the `detail` text).
  - It has nothing for members inherited from other modules' classes.
  - So CL-6 needs a `classes` request (or an outline flag) answering, per class: name, superclass, protocols, and
    fields (name, type name, access). For messages: selector, parameters (label, name, type), return type, access,
    instance or class side, and where each is declared. All of that is in `query::Session::classes()` / `ClassInfo`
    already: a request handler and its JSON, not front-end work.

### B-6 as built (2026-12-28)

- **Start Debugging builds with `-g`.** The default debug profile, the templates and "Create bob.json5" have it. A profile
  without it gets it for that build, and the build output says so; what was built without debug info is built again. An
  image with no PDB beside it still says it has no symbols.
- **Breakpoints** (C++ too): one row is one engine breakpoint per address of the line, matched on the full path. A line
  without code moves to the next one with code in the same function. No module with the full path: matched by file name,
  and the row says so. Modules loaded later are looked at as they load. Space in the Breakpoints panel or Ctrl+F9 in
  the editor turns one off and on.
- **Call stack:** bob's names from the PDB. Frames without source, and C++ under bob's own `src/`, are "external": dimmed,
  one "External code (N frames)" row that a click, Space or Enter opens. Options > Debugger > "Show external code" lists them all.
- **Values:** locals, children and watches were already read through the data model (`dx`), so Natvis applies: strings,
  arrays, optionals, enums with payloads, a base-class variable's real class. `self` is first. Watch takes C++
  expressions and says so in a bob frame.
- **Stepping** passes code without lines and bob's runtime. A runtime callback into user code (`destroy` from a release)
  is stepped over; a breakpoint in it stops.
- **Traps:** `bobRuntimeTrap(int32 reason)` and `bobContractFailed(part, message, text, file, line, column)` stop with the
  bob line's frame selected and the message in the status line. The runtime passes a trap only its reason number; its
  text is read from the program's `bobTrapReasonText` (bob P12-48, 2026-12-28). A program from an older bobc has none: then from
  a copy (`src/dbg/bobruntime.cpp`), which no longer grows. Both are options, on by default.
- **MCP and Python:** `debug_*` frames have `language` and `external`, stops have `selectedFrame` and a trap's `text`, and
  breakpoints have `addresses`, `enabled` and `note`. New: `debug_enable_breakpoint`.
- **Known gap:** `dx` prints `.` for characters beyond Latin-1. Fixed in bobc 2026-12-28 (P12-46, P12-47), with tests here: a
  breakpoint on a `for` header stops once, and Step Into lands on the message's first statement, where its variables show.
- Tests: `DebugLines.*`, `DebugBob.*` (cppdebug_tests), `ABuildForDebuggingHasDebugInformation` (cppbuild_tests),
  `CodetoolsDebugGui.ABobProgramStopsInItsMessageAndAtItsTrap`.

## 9. Open questions

1. ~~bob's project format (§2)~~ Decided in B-2: `bob.json5`, read by the IDE only. Whether bobc should read it too
   (`bobc build`) stays open.
2. ~~bobc's LLVM version, and whether its front end is usable as a library (§4).~~ Checked 2026-12-20: LLVM 23.1.2,
   the same as ours, and the front end (`bobSyntax`, `bobSemantic`) has no LLVM. Decided 2026-12-21: `bobc --serve`, out of process (B-3).
3. ~~Whether the bobc server lives in the bob repo~~ Decided 2026-12-21: it does (`src/serve`, bob's docs/serve.md); the IDE is only a client.
4. ~~QEMU and firmware paths for UEFI targets~~ Both (B-2): bob.json5 first, then the IDE's options.
