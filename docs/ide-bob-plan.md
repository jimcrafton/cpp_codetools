# codetools++ IDE: bob support

Status (2026-12-20): B-0 (the build backend interface) built and committed; B-1 (editing: bob lexer, highlighting,
folding, lexer outline and breadcrumb) built, see "B-1 as built"; B-2 onwards is planning. bob is the user's statically typed, Smalltalk-style systems language (`bobc`,
LLVM back end, PE output with PDBs). Decided 2026-12-15: the IDE opens and builds **CMake** projects first and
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

So propose a minimal one (`bob.json5` at the project root, read with the IDE's json5):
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
| B-0 Backend interface (**built and committed 2026-12-20**, see "B-0 as built") | `build::Backend`; the CMake code moved behind it; no behaviour change. | All `cppbuild_tests` and `codetools_guitests` pass unchanged. |
| B-1 Editing (**built 2026-12-20**, see "B-1 as built") | `lex` bob lexer and language; highlighting, folding, lexer outline. | `lex_tests` over bob's own `tests/programs`; open a `.bob` file and see it highlighted. |
| B-2 Build and run | Project detection, `bob.json5` (or bobc's own format), `BobBackend`, bobc diagnostics in Problems, run configurations (exe, and QEMU for UEFI). | Build a bob example with an error; click the problem; fix; build; run. |
| B-3 bobc server | `bobc --serve`: diagnostics while typing, outline, definition, hover. | Typing an error shows a squiggle within a second; F12 on a selector opens its declaration. |
| B-4 Navigation and refactoring | References, rename, completion after a send. | Rename a selector across modules as one undo step. |
| B-5 bob views | Dispatch, effects, ownership, layout (§5). | Each view on the bob test programs. |
| B-6 Debugging | `bob-proposal-debugging.md` §6 inside the IDE. | Break in a bob method and see `Window>>draw:` in the call stack. |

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
- **Open after B-1:** the `}` outdent matches braces by count, so a brace inside a string or comment can misplace it;
  the breadcrumb and outline are lexer-only (B-3 replaces them with bobc's); no bob icon (`.bob` uses the source icon).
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

## 9. Open questions

1. bob's project format (§2), and whether `bobc` or a separate tool reads it.
2. ~~bobc's LLVM version, and whether its front end is usable as a library (§4).~~ Checked 2026-12-20: LLVM 23.1.2,
   the same as ours, and the front end (`bobSyntax`, `bobSemantic`) has no LLVM. Still open: in process or `--serve`.
3. Whether the bobc server lives in the bob repo (likely: it is bobc) with the IDE only as a client.
4. QEMU and firmware paths for UEFI targets: per user (settings) or per project.
