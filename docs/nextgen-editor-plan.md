# Integrating bluesky's C++ visualization plan into the real CppEditor

> **Correction (2026-10-04):** the statements below that no LibTooling code exists, and Phase 0 (rebuild
> LLVM with clang) with its CRT-consistency risk, are out of date. `cpptools_codegen` already links
> `clangTooling`/`clangASTMatchers` and a Debug `/MDd` install exists (`CPPCODETOOLS_LLVM_ROOT_DEBUG`).
> See `solution-explorer-plan.md`.

## Context

A month ago, `bluesky/bluesky.md` worked through a full planning pass for struct-layout and
control-flow-graph visualization (plus later explorations: memory-leak tracing, cross-file
tracing, ownership-flow, what-if/loop-stepping, a TTD-backed memory HUD) — landing on real
decisions (§6, §8): link Clang's C++ libraries **in-process** (not a subprocess), built
from source once at `D:\code\llvm-project-llvmorg-19.1.6`, **resident with preamble reuse from
day one** (not "start minimal, add residency if profiling says so" — this repo's stated
preference is to build foundational pieces correctly upfront, not rework later). None of that
was ever executed: zero LibTooling code exists anywhere in the tree today, and the LLVM source
tree at that path has never had `clang` enabled (`LLVM_ENABLE_PROJECTS` is empty, confirmed via
`build/CMakeCache.txt` — no `clang*.lib` anywhere under `build/` or `built/LLVM/`).

In the month since, `CppEditor` has grown substantially past what bluesky.md assumed: it now has
a real two-pass debounced worker pipeline (`HighlightController`), a persistent incrementally-
reparsed libclang session per open file (`cpptools::Session`/`CppDocument`), a proven
custom-painted reusable gutter-strip pattern (`MinimapStrip`), and DPI-correct sizing
(`newui::DisplayUnit`/`DisplayMetrics`). The mockups in the published artifact
(`bluesky/mockups/artifact.html`, https://claude.ai/artifact/JUvrTk2SXtQn6PTfMXXiSH) already show
exactly what the CFG ribbon/struct-layout panel/memory HUD should look like. This plan reconciles
bluesky.md's architectural decisions with the editor infrastructure that actually exists now, so
real implementation can start.

The tracker (`bluesky/project-tracker.xlsx`, `Tracker` sheet) already has a dedicated **"Code
visualization" area**, rows `CV-01`..`CV-06` — `CV-01` (link in-process, Done, decision only),
`CV-02` (struct layout, Not Started), `CV-03` (CFG, Not Started), `CV-04` (debounced pipeline, Not
Started), `CV-05` (Blend2D overlay painter, Not Started), `CV-06` (vision-level ideas, Deferred).
`CV-04`/`CV-05` are effectively superseded now — the generic worker/debounce/overlay machinery and
a proven gutter-painter pattern already exist (`HighlightController`, `MinimapStrip`) — this plan
reuses them rather than building new ones. Highest existing ticket number in any series is
`CCE-25`; this plan continues the `CV-` series from `CV-07`.

## Decisions locked in for this plan

1. **Sequencing: struct layout → CFG ribbon → memory-leak/UAF tracing**, matching bluesky.md's
   original ordering (struct layout is the smallest slice with no broken-AST-during-typing
   problem, proving the pipeline before CFG's harder edge cases). Leak-tracing (bluesky.md §11,
   "one of the best-supported ideas explored in this document") comes third — it reuses the
   existing squiggle/diagnostic machinery almost as-is, so it's cheap once the `cppviz` session
   substrate exists, but doesn't need to gate CFG.
2. **Struct-layout panel trigger: hover** over a struct/class declaration, matching the mockup.
   This needs new mouse-hover-line plumbing on `TextControl`/`CppEditor` that doesn't exist today
   (only click/caret APIs do) — scoped explicitly as new work in Phase 1, not assumed free.
3. **This session stays planning-only** — approving this plan document does not itself kick off
   Phase 0's rebuild or any other code/build work. Phase 0 (the LLVM+Clang rebuild) is a
   multi-hour, background-run task and should be the first real action whenever the user is ready
   to start executing, but that's a separate, explicit go-ahead from finalizing this plan.

## Phase 0 — LLVM+Clang build infrastructure (blocking, no editor code yet)

**Rebuild `D:\code\llvm-project-llvmorg-19.1.6`** with clang enabled — the exact next step
bluesky.md §8.3 already specified: reconfigure the existing `build/` tree (same VS-generator,
same `LLVM_TARGETS_TO_BUILD=X86`, **no CRT override** — the implicit `/MD` default is what's
needed) adding `-DLLVM_ENABLE_PROJECTS=clang;clang-tools-extra`, rebuild, `ninja install`/MSBuild
install into `built/LLVM/`. This is the same tree `D:\code\scratch-lang` already links against
(confirmed: its `.vcxproj`s just point `IncludePath`/`LibraryPath` at `built/LLVM/include`|`lib`,
`RuntimeLibrary=MultiThreadedDLL`, `_HAS_EXCEPTIONS=0`, `stdcpp17` — no CMake variables since it
isn't a CMake consumer). Expect **1–3+ hours and tens of GB** — run as a background build, not
interactively.

**Verify before building anything on top of it** (same "confirm the fix worked" discipline used
throughout bluesky.md): grep the resulting `built/LLVM/lib/clangAST.lib` for `/DEFAULTLIB:` linker
directives — must show `msvcrt.lib`/`msvcprt.lib` (dynamic CRT), not `libcmt.lib`/`libcpmt.lib`
(the official prebuilt archive's static CRT, already ruled out in bluesky.md §8.2).

**CMake integration in `D:\code\cpp_codetools\CMakeLists.txt`**, mirroring the existing libclang
block (`CPPCODETOOLS_LLVM_ROOT` → `find_path`/`find_library`/`find_file` → `libclang::libclang`
IMPORTED target, `cpptools_copy_libclang_dll()` helper) but for Clang's C++ libs:
- Prefer `find_package(LLVM REQUIRED CONFIG PATHS "${CPPCODETOOLS_CLANG_ROOT}/lib/cmake/llvm")`
  then `find_package(Clang REQUIRED CONFIG PATHS "${CPPCODETOOLS_CLANG_ROOT}/lib/cmake/clang")` —
  `ninja install`/MSBuild install of a clang-enabled build generates these config packages, giving
  real CMake targets (`clangAST`, `clangTooling`, `clangAnalysis`, `clangStaticAnalyzerCore`, etc.)
  instead of hand-listing every `.lib` the way `find_library` would require. Fall back to manual
  `find_library` per-lib only if the config-package route hits problems.
- New library archives here are **static `.lib` files, not DLLs** (default from-source build) —
  no `cpptools_copy_libclang_dll`-style DLL-copy step needed for this half of the dependency.
- New cache variable `CPPCODETOOLS_CLANG_ROOT` (default `D:/code/llvm-project-llvmorg-19.1.6/built/LLVM`,
  overridable like `CPPCODETOOLS_LLVM_ROOT`).

**New target `cppviz` (STATIC library)**, sitting alongside `cpptools` per bluesky.md §8.3 ("not
replacing it — `cpptools`'s existing libclang-based outline feature keeps working exactly as
today"). Needs `_HAS_EXCEPTIONS=0`/RTTI-off as **target-scoped** compile definitions (matching how
the linked Clang libs were built) — scoped only to `cppviz`, not repo-wide; `cpptools`/
`NativeEditControls` keep using exceptions as today (`CLAUDE.md`'s
`throw std::runtime_error(...)` convention is unaffected since they never `#include` real Clang
C++ headers).

**Open risk, not yet resolved by bluesky.md — CRT consistency across the whole Debug build.**
bluesky.md §8.2 confirmed `scratch-lang`'s from-source LLVM is built **Release-flavor (`/MD`)
only**, and `scratch-lang`'s own consuming project forces `/MD` in **both its Debug and Release**
vcxproj configs specifically to avoid also building a separate `/MDd` (debug CRT) LLVM — bluesky.md
§8.1/§8.2 only ever examined `scratch-lang`'s own single-target project, where that's a clean,
self-contained fix. `cpp_codetools` is not single-target: `NativeEditControls` (Debug config, the
one actually used day-to-day per `CLAUDE.md`) links `cpptools`/`newui`/`lex` in addition to the new
`cppviz`. If `cppviz` (and anything statically linking it) is forced to `/MD` while `cpptools`/
`newui`/`lex` keep MSVC's normal Debug default (`/MDd`), that's a **mixed-CRT single DLL** — a real
crash risk (mismatched allocators/iostreams across the CRT boundary), not a hypothetical. Two real
options, neither yet chosen — **needs a decision before Phase 0 is considered finished**:
1. Force `/MD` for the *entire* `cpp_codetools` Debug configuration (all targets), matching
   `scratch-lang`'s simplification but applied project-wide instead of to one isolated target —
   simplest, but means "Debug" no longer means MSVC's normal debug-CRT build for anything in this
   repo, a real behavior change worth the user's explicit sign-off.
2. Build the from-source LLVM+Clang tree **twice** — once `/MD` (Release, already planned) and
   once `/MDd` (Debug) — and let CMake pick the matching one per-config via generator expressions.
   Correctly isolated, but doubles Phase 0's already-multi-hour build cost, per bluesky.md
   §4.2(a)'s original CRT-doubling warning (raised there for a different reason, still the same
   real cost).

**Smallest possible probe** before any real extractor code (same "verify before relying on it"
approach as every earlier bluesky.md spike): one throwaway `.cpp` in `bluesky/spike/`, its own
tiny CMake target, that parses an in-memory buffer via `clang::tooling::runToolOnCodeWithArgs`,
calls `ASTContext::getASTRecordLayout` on a literal struct, and prints size/offsets — the
go/no-go check that Phase 0's link setup actually works, in both Debug and Release.

## Phase 1 — `cppviz::AstSession` + struct-layout vertical slice

**`cppviz::AstSession`** — a new resident, incrementally-reparsing session, deliberately shaped
like `cpptools::Session` (`include/cpptools/parser.h:86-114`: `update(path, content, args)`,
mutex-serialized, safe to call off the UI thread) but built on `clang::ASTUnit`
(`LoadFromCommandLine` + `Reparse` with `RemappedFile`s for the in-memory buffer, precompiled
preamble kept resident) rather than libclang's opaque `CXTranslationUnit` — needed because
`ASTContext`/`clang::CFG`/the static analyzer are only reachable from the real AST, not from
libclang's C ABI. **Spike/verify, don't assume**: measure whether `ASTUnit::Reparse`'s preamble
reuse gives comparable warm-reparse numbers to what `cpptools::Session` already measured for
libclang (CCE-17: ~13–70ms warm vs 145ms–2.2s cold on real project files) — if it's meaningfully
worse, that changes the debounce interval chosen below.

**Known, accepted cost**: every open `.cpp` file will now carry *two* live parsing sessions —
`CppDocument`'s existing `cpptools::Session` (driving squiggles/outline/rename, libclang-based)
and a new `cppviz::AstSession` (driving visualization, real-AST-based) — genuinely redundant
parsing of the same buffer/flags. Not solved by this plan (unifying them would mean replacing
libclang with the real AST API everywhere, a much larger rearchitecture, out of scope here); the
new session runs on its own, slower cadence (see below) to keep the added cost bounded.

**`cppviz::StructLayoutExtractor`** — transcribes the already-designed logic from bluesky.md §5.2
(and the vision doc's §5.1-5.2) into real code: `RecursiveASTVisitor` over `CXXRecordDecl`,
filtered via `SourceManager::isInMainFile` (the AST-API equivalent of `cpptools`'s existing
`clang_Location_isFromMainFile()` filter), `ASTContext::getASTRecordLayout` for size/align/offsets,
padding detected by comparing running field offset to `layout.getFieldOffset(...)` and final
offset to total size. Reuse the vision doc's own struct shapes verbatim: `FieldVisualData`
(name, typeName, offsetBits, sizeBits, isPadding), `StructVisualLayout` (structName, totalSizeBits,
alignmentBits, fields).

**New sibling controller `VisualizationController`** (own file, same shape/role as
`FindReplaceController.h/.cpp`, wired in `CppEditor::setupUI()` alongside `find_`) — NOT a third
`HighlightController` pass, since struct-layout is hover-triggered and positioned next to a
specific line rather than a continuously-reapplied text decoration (closer in spirit to how
`FindReplaceController` is already its own peer consumer, not a `HighlightController` pass). Owns:
- a `cppviz::AstSession`, debounced via its own `newui::RunLoop::postDelayed` timer mirroring
  `HighlightController::schedule()`'s generation-stamped stale-result-rejection pattern
  (`HighlightController.cpp:187-253`) — but a longer interval than the 600ms overlay pass (e.g.
  ~1000ms), since struct-layout doesn't need to track every keystroke as urgently as squiggles.
- **New hover-line plumbing** on `TextControl`/`CppEditor` (confirmed not to exist today — only
  click/caret offset APIs do): a mouse-move hook resolving screen point → text line, reusing
  `TextController::layoutEngine().hitTestRange(...)` (the same API `FindReplaceController`'s
  overlay-placement/`revealCaret()` logic already uses) to know which struct declaration is being
  hovered, cross-referenced against the existing `cpptools::Symbol` outline tree (already knows
  every struct/class's line range, no need to wait on the new AST pass just to know *where*).

**`StructLayoutPanel : newui::SubView`** — follows `MinimapStrip`'s proven pattern exactly
(`MinimapStrip.h/.cpp`): a plain, reusable, data-only custom-painted view (`setLayout
(StructVisualLayout)`, no knowledge of hover/editor state), `setLayoutIgnored(true)` +
`host.addChild(...)` (`FindReplaceController.cpp:135-178`'s pattern), own `paint(BLContext&)`
drawing the segmented byte-offset bar + padding hatching from the mockup, all chrome sizes as
`constexpr newui::DisplayValue(..., DisplayUnit::Dip)` resolved via `displayMetrics()` per paint
call (`MinimapStrip.cpp:12-17,69-75`'s exact pattern) — never a bare pixel literal. Positioned via
`TextController::layoutEngine().hitTestRange()` next to the hovered declaration's line, same as
`FindReplaceController`'s own overlay-placement math.

## Phase 2 — CFG gutter ribbon

`cppviz::CfgExtractor` — `RecursiveASTVisitor` targeting `FunctionDecl`, `clang::CFG::buildCFG`
(`AddImplicitDtors=true`, `AddInitializers=true`), producing `CFGBlockVisualData`/
`FunctionCFGVisualData` (vision doc §6.1 shapes) **extended from day one** per bluesky.md §1's own
recommendation — carry a per-block reachability flag, a per-branch-edge "both taken" slot, and
`Exception` as a first-class `ControlFlowEdge::Type` — cheap now, expensive to retrofit later.

**Broken-AST-during-typing fallback** (bluesky.md §4/§6.4, a real and expected failure mode, not
an edge case): cache the last-known-good `FunctionCFGVisualData` per function (keyed by qualified
name) and keep rendering that "ghost frame" when `buildCFG`/parse fails mid-edit — this is a
different mechanism from `HighlightController`'s stale-result rejection (that drops a *late*
result for text that's since changed; this is "no new result exists at all, reuse the old one").

`CfgRibbonGutter : newui::SubView` — same `MinimapStrip`-style custom-painted strip, positioned in
the **left** gutter between line numbers and code (matching the mockup) instead of the right-edge
minimap; `BLPath::cubicTo` edges, blue forward branches / crimson back-edges exactly as the
mockup and the original CLI spike (`bluesky/spike/cfg_dump.txt`) already validated structurally.
The mockup's double-click-to-expand block-diagram modal is an explicit stretch goal, not required
for the first cut.

## Phase 3 — Memory leak / use-after-free tracing

Reuses the same `cppviz::AstSession` — no new library dependency (`clangStaticAnalyzerCore`/
`Checkers`/`Frontend` already linked per Phase 0's library list).

**Open technical question, flagged rather than assumed**: confirm whether `cplusplus.NewDelete`/
`cplusplus.NewDeleteLeaks` can be driven against a `Decl`/`ASTContext` obtained from an
already-parsed `ASTUnit` outside the normal `-cc1 -analyze` `FrontendAction` pipeline, or whether
it needs its own separate analysis pass per file — small spike needed before committing to the
design below.

**Rendering reuses the existing squiggle/diagnostic path almost directly** — this is why bluesky.md
§11.4 called it one of the best-supported ideas: extend `CppDiagnostics.h/.cpp`'s diagnostic
shape with new categories ("Leak"/"UseAfterFree"), each carrying Clang's own already-ordered,
already-located path-note sequence (bluesky.md §11.2's example: "Calling 'makeWidget'" → "Memory
is allocated" → ... → "Potential leak"); squiggle via a new `kLeakStyleName` registered in
`highlightStyleSheet()` (`HighlightController.cpp:38-81`) alongside the existing
`kProblemStyleName`/`kWarningStyleName`; a click/hover-triggered path-narrative popup showing the
chain with jumps between each note's `SourceLocation` (each note already carries one — no new
data to compute, a rendering pass over what Clang already prints).

## Backlog — logged, not built yet

Cross-TU leak tracing (bluesky.md §12, needs `compile_commands.json`-wide `invocations.yaml`/
`externalDefMap.txt` plumbing), UML-style ownership flow (§13, needs new checker-writing against
`ProgramState`/`RegionStore`), what-if value pinning + symbolic loop stepping (§14, same "new
consumer code over the existing engine" category), TTD-backed memory HUD (§9 — a genuinely
different technology stack, live process instrumentation via WinDbg's experimental Replay SDK,
not source parsing — its own future phase), and the whole-project-scale items from §10
(namespace/include treemaps, "blast radius" explorer).

## Tracker updates (do alongside Phase 0/1 work, per the "keep tracker in sync" convention)

- `CV-04` ("Debounced async pipeline"): status note updated to point at `HighlightController`'s
  already-existing generic pattern being reused, not built from scratch.
- `CV-05` ("Blend2D overlay painter"): status note updated to point at `MinimapStrip` as the
  already-proven pattern being reused.
- New rows continuing the `CV-` series: `CV-07` (memory leak/UAF tracing), `CV-08` (cross-TU,
  parked), `CV-09` (UML ownership flow, parked), `CV-10` (what-if/loop-stepping, parked), `CV-11`
  (TTD memory HUD, parked/future phase).

## Detailed step-by-step checklist

Written so execution can start cold, in a later session, without re-deriving any of the above.

**Phase 0 — build infra**
1. Decide the CRT-consistency question above (project-wide `/MD` vs. building LLVM+Clang twice)
   *before* starting the rebuild — it changes what gets built.
2. `cmake -S llvm -B build -DLLVM_ENABLE_PROJECTS="clang;clang-tools-extra"` inside
   `D:\code\llvm-project-llvmorg-19.1.6`, reusing the existing `build/` tree's cached
   `LLVM_TARGETS_TO_BUILD=X86` and generator (Visual Studio) — do not delete/recreate `build/`.
3. Build + install (`ninja install`/MSBuild `INSTALL` target) into the existing `built/LLVM/`
   tree, for whichever config(s) step 1 decided (one `/MD` Release build, or both `/MD` and
   `/MDd`). Expect 1–3+ hours per config, tens of GB — run in the background, check in
   periodically rather than blocking on it.
4. Verify: grep `built/LLVM/lib/clangAST.lib` for `/DEFAULTLIB:` directives, confirm
   `msvcrt.lib`/`msvcprt.lib` (not `libcmt.lib`/`libcpmt.lib`).
5. Add `CPPCODETOOLS_CLANG_ROOT` cache variable + `find_package(LLVM CONFIG)`/
   `find_package(Clang CONFIG)` block to root `CMakeLists.txt`, modeled on the existing
   `CPPCODETOOLS_LLVM_ROOT`/libclang block just above it.
6. Add the new `cppviz` STATIC library target (empty/near-empty at this point — one placeholder
   `.cpp`), with `_HAS_EXCEPTIONS=0`/RTTI-off compile definitions scoped to just this target.
   `cmake -S . -B build` reconfigure to pick it up (new targets need this, same gotcha as every
   earlier "new source file needs a reconfigure" note in project memory).
7. Write and run the standalone probe in `bluesky/spike/` (own tiny CMake target, not part of
   `cppviz` yet): `clang::tooling::runToolOnCodeWithArgs` + `ASTContext::getASTRecordLayout`
   against a literal struct, in both Debug and Release. This is the actual go/no-go gate for
   everything after it — don't proceed to Phase 1 until it passes clean in both configs.

**Phase 1 — struct-layout vertical slice**
1. `cppviz::AstSession` (new header/impl under `include/cppviz/`, `src/`) — `update()`/mutex
   shape copied from `cpptools::Session` (`include/cpptools/parser.h:86-114`), backed by
   `clang::ASTUnit::LoadFromCommandLine`/`Reparse`.
2. Measure warm-reparse time against a real project file (reuse the same files CCE-17 already
   measured — `CppEditor.cpp`, `cpp_lexer.cpp`, `highlight.h`) — confirms or corrects the debounce
   interval chosen in step 6 below.
3. `cppviz::StructLayoutExtractor` + `FieldVisualData`/`StructVisualLayout` structs (new header
   under `include/cppviz/`).
4. New `cppviz_tests` GoogleTest target in `unittests/CMakeLists.txt` (mirrors `cpptools_tests`:
   links `cppviz` + `GTest::gtest_main`, no `newui`) — extractor tests against
   `bluesky/spike/probe.cpp`'s `PaddedThing` (already has known-correct expected output from the
   original CLI spike: 3 bytes padding after `a`, 7 after `c`, sizeof 24/align 8).
5. Hover-line plumbing: add a mouse-move → text-line hook (new code, confirmed nothing like it
   exists today) to `TextControl`/`CppEditor`, using `TextController::layoutEngine().hitTestRange`
   the same way `FindReplaceController`'s placement code already does; cross-reference against
   `cpptools::Symbol`'s outline tree to know which lines are struct/class declarations.
6. `VisualizationController.h/.cpp` (new file, `FindReplaceController`-shaped): owns the
   `cppviz::AstSession`, its own debounce timer (~1000ms, pending step 2's measurement), wired
   into `CppEditor::setupUI()` alongside `find_`.
7. `StructLayoutPanel.h/.cpp` (new file, `MinimapStrip`-shaped): `setLayout(StructVisualLayout)`,
   `paint(BLContext&)`, `constexpr DisplayValue` chrome sizes, `setLayoutIgnored(true)` +
   `host.addChild()`.
8. Register all new files in root `CMakeLists.txt` (`NativeEditControls` sources) and
   `unittests/CMakeLists.txt` (`nativeeditcontrols_tests` sources) — reconfigure after.
9. Real-pixel paint test for `StructLayoutPanel` (same technique as the Designer's drop-shadow
   verification — render, sample actual pixels).
10. Live check in testharness: open a real file with a padded struct, hover it, confirm the panel
    appears with correct offsets/padding on screen.

**Phase 2 — CFG gutter ribbon**
1. `cppviz::CfgExtractor` + `CFGBlockVisualData`/`FunctionCFGVisualData` (extended with
   reachability/coverage/exception-edge fields per the "design for the docx's four payoffs" note)
   — new header/impl under `include/cppviz/`.
2. Extractor tests against `bluesky/spike/probe.cpp`'s `branchyLoop` (known-correct expected block
   graph from the original CLI spike: `B6` for/condition, `B5` if, `B4`/`B3` branches, `B2`
   increment feeding back to `B6`).
3. Last-known-good cache (function qualified name → `FunctionCFGVisualData`) for the broken-AST
   "ghost frame" fallback — new small class, not part of `CfgExtractor` itself.
4. `CfgRibbonGutter.h/.cpp` (new file, `MinimapStrip`-shaped but left-gutter positioned): `BLPath`
   cubic-Bezier edges, blue forward / crimson back-edge, wired into `VisualizationController`
   alongside the struct-layout panel (same session, same debounce timer, second data product).
5. Register + reconfigure, real-pixel paint test, live check (open `branchyLoop`-shaped code,
   confirm ribbon renders correctly; deliberately break the syntax mid-function and confirm the
   ghost frame keeps showing the last good graph rather than blanking).

**Phase 3 — memory leak/UAF tracing**
1. Spike first (before any real code): confirm whether `cplusplus.NewDelete`/
   `cplusplus.NewDeleteLeaks` can run against an already-built `ASTUnit`'s `Decl`s, or need their
   own separate analysis entry point — resolve this before designing `cppviz`'s analyzer-facing
   API.
2. `cppviz::LeakTraceExtractor` (shape depends on spike result) — new header/impl.
3. Extend `CppDiagnostics.h/.cpp`'s diagnostic shape with "Leak"/"UseAfterFree" categories carrying
   Clang's ordered path-note sequence.
4. New `kLeakStyleName` in `HighlightController::highlightStyleSheet()` (`HighlightController.cpp:38-81`),
   alongside existing `kProblemStyleName`/`kWarningStyleName`.
5. Path-narrative popup UI (new, small — a click/hover-triggered multi-line view showing the note
   chain with jump-to-location on each line).
6. Tests against `bluesky/spike/leak_probe.cpp` (already has known-correct expected path from the
   original CLI spike). Live check: real leak/double-free in testharness, confirm squiggle +
   popup narrative both appear correctly.

## Verification strategy

- **Phase 0**: `grep -a`/`dumpbin` check on `clangAST.lib` for the dynamic-CRT linker directive;
  the standalone probe (`bluesky/spike/`) building and running clean in both Debug and Release.
- **Phase 1/2/3**: new `cppviz_tests` GoogleTest executable (mirrors `cpptools_tests`'s shape —
  links `cppviz` + `GTest::gtest_main`, no `newui`) covering each extractor against real probe
  files (`bluesky/spike/probe.cpp`'s `PaddedThing`/`branchyLoop`, `leak_probe.cpp`). Panel/ribbon
  painting gets a real-pixel test (same technique already used to verify the Designer's
  drop-shadow — render, sample actual `BLImage` pixels, don't just assert internal state, per
  this project's own established rule that state assertions don't prove visual correctness).
  **Every phase still ends with an explicit live check in testharness** (open a real file, hover
  a struct / look at the CFG gutter / trigger a real leak) — nothing here is called done until the
  user confirms it on screen, matching this whole project's established rhythm (Find/Replace,
  Rename, minimap all followed this same "built + tested ≠ done" discipline).
