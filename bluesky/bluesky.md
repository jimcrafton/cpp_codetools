# Bluesky: Fusing the Visualization Plans

Planning-only document. No code here yet — this reconciles three source documents (kept
alongside this file) into one coherent direction for `cpp_codetools`. Nothing below is
committed to; it's the synthesis needed before any of it becomes a real plan.

This is a personal tool, built for one user, not a product aimed at adoption by anyone else — the
motivation is dissatisfaction with Microsoft's own editing tools and a belief that something built
to this user's own taste can do better. Worth stating explicitly because it changes which risks
in this document actually matter: adoption curves, market fit, and "will other people bother
learning this" are not real risks here and shouldn't be weighted as if they were (see §7.5's
correction). What matters is whether it's technically sound and whether it's actually good to use
day to day.

Sources:
- `A Control Flow Graph.docx` — the *why*: what a CFG buys a developer.
- `c++code-viz-plan.md` — a concrete implementation plan (LibTooling + Blend2D, threading).
- `Next-Generation C++ Code Visualization Editor-plan.md` — the broad product vision (CFG/layout
  plan is a subset of it, plus many other feature areas).

## 1. What each document actually contributes

**`A Control Flow Graph.docx`** is not an implementation plan — it's the *justification* for
building CFG tooling at all, framed around four developer-facing payoffs a raw "draw some
curvy lines in the gutter" feature doesn't automatically deliver on its own:

- **Static analysis / code quality**: dead/unreachable blocks, uninitialized-variable paths,
  resource-leak paths (a `delete`/smart-pointer release missing on *some* exit path, found by
  walking all paths from entry to every exit block).
- **Test coverage**: branch coverage (did both edges of every conditional fire?) and cyclomatic
  complexity (`edges − nodes + 2`), computed directly from the same block/edge graph the renderer
  already needs.
- **Exception flow**: exception edges as a distinct edge type, so `try`/`catch` placement can be
  visually verified against where control can actually transfer.
- **Compiler-optimization intuition**: back-edges (loops) and inlining candidates, i.e. showing
  the developer roughly what the optimizer sees.

The implication for the two plan docs: `CFGBlockVisualData`/`ControlFlowEdge` as specified
(block id, line range, successor ids, loop flag) is necessary but not sufficient. Cyclomatic
complexity, branch-coverage state, and leak/dead-code flags are all *derivable from the same
graph* with modest extra bookkeeping (per-block reachability, per-edge "both branches seen"
instrumentation hook, per-exit-path resource-release check) — worth designing the data structures
to carry that from day one rather than bolting it on after the ribbon-rendering ships, since it's
the difference between "pretty curves" and the actual value proposition in the docx.

**`c++code-viz-plan.md`** is the tighter, narrower of the two plans: struct-layout extraction +
CFG extraction, a debounced async pipeline (300ms debounce → background worker → lock-free SPSC
queue → UI thread), and a Blend2D compositor. Directory layout under `src/visualization/`.

**`Next-Generation C++ Code Visualization Editor-plan.md`** is the superset: the same
struct-layout + CFG pipeline (§5–6 of that doc are effectively a more detailed rewrite of the
entirety of `c++code-viz-plan.md`, down to matching struct names), plus six more feature areas
(§2.1–2.7: UML/architecture mapping, spatial zoomable "code bubbles" canvas, live runtime/memory
HUD with time-travel debugging, template/`if constexpr` unrolling, dependency/include heatmaps,
hardware profiling overlays) that are vision-level, not planned to any implementation depth. It
also carries the one open architectural question actually worth resolving: **plugin for an
existing IDE vs. a standalone editor** — for this project that question is already answered by
the existing VSIX work (see §2 below), so it should be struck from the open-questions list rather
than carried forward as still-undecided.

## 2. How this lands on what already exists

This isn't a greenfield decision — `cpp_codetools` already has real infrastructure that both
plan docs implicitly assume from scratch:

- **Rendering engine is already chosen and integrated.** Both plans pick Blend2D. `newui`
  (already a real linked dependency, not just declared) is a Blend2D-based UI framework, and the
  VSIX (`extension/`) already hosts a live `newui::RootView`/`TextControl` inside Visual Studio.
  The "plugin vs. standalone" open question in the vision doc is moot: it's a VS 2026 plugin,
  already scaffolded, already rendering real text via Blend2D through `newui`.
- **A background-thread + cross-thread-marshaling pattern already exists**, but it's the wrong
  shape for this. `EditThreadHost` runs a dedicated thread with its own `newui::RunLoop`, and
  `Load`/`Save`/`IsDirty`/`ExecCommand` marshal onto it *synchronously* via `RunAndWait()` —
  correct for one-shot commands issued from VS's UI thread, wrong for the plans' debounced,
  continuous, "re-parse 300ms after the last keystroke and push a payload back" pattern. The
  extraction pipeline the plans describe wants a *third* thread (parse worker) feeding the
  existing edit thread via an async queue, not another blocking round-trip through
  `RunAndWait()`. `EditThreadHost` is a plausible home for the *consumer* side (it already owns
  the `RunLoop` that would pop the queue and trigger a repaint) but the debounce timer + parse
  worker + SPSC queue itself is new.
- **The semantic engine is the real fork in the road, and it isn't a matter of picking the better
  API — it's a matter of what's already linked.** `cpptools` is built on **libclang**, the stable
  C ABI (`clang-c/Index.h`), deliberately — that's the whole reason `ClangIndex`/the
  `unique_ptr<CXTranslationUnitImpl,...>` RAII split in `parser.cpp` exists, and why
  `cpptools_copy_libclang_dll` has to ship `libclang.dll` next to every consumer. Both plan docs
  assume **Clang LibTooling / the C++ AST API** instead — `RecursiveASTVisitor`,
  `ASTContext::getASTRecordLayout`, `clang::CFG::buildCFG`, `SourceManager` — none of which is
  reachable through libclang's C ABI at all. libclang exposes cursors and (via
  `clang_getOffsetOfBase`/limited layout queries) *some* offset info, but not
  `ASTRecordLayout`-level padding/alignment detail, and it has **no CFG API whatsoever** — no
  wrapped equivalent of `clang::CFG`. So "extend `cpptools`" and "follow these two plans as
  written" are in tension: getting struct-padding maps and CFG ribbons as specified means either
  (a) linking against real Clang/LLVM C++ libraries (`libClangTooling`, `libClangAST`,
  `libClangAnalysis`, ...) as a second, separate dependency alongside the existing libclang one —
  heavier, ABI-fragile across LLVM versions, no more `libclang.dll`-style single-DLL redistribute
  story — or (b) staying on libclang and hand-rolling a much cruder approximation (padding from
  cursor-visible field types/`clang_Type_getSizeOf`/`clang_Type_getAlignOf`, a syntactic
  approximation of CFG from the cursor tree instead of a real basic-block graph). This has to be
  a deliberate choice, made once, before Phase 2/Phase 3 of either plan starts — not discovered
  midway through implementing `ast_layout_extractor.cpp`.
- **The debounce/worker/broken-AST-tolerance shape is good and should be kept as-is.** Both
  plans' Phase 4/§6.4 (debounce → background parse → SPSC queue → UI) and the "don't purge the
  visualization on a broken parse, keep the last known-good frame" fallback are architecturally
  sound regardless of which semantic engine wins the choice above, and match the project's
  existing bias toward not blocking the UI thread (`EditThreadHost` already exists for exactly
  this reason).

## 3. A plausible combined shape

Not a commitment — a sketch of how the pieces above compose if this goes forward:

1. **Resolve the libclang-vs-LibTooling question first**, as a small spike: try to get
   `ASTContext::getASTRecordLayout` and `clang::CFG::buildCFG` linking and running standalone
   against one `.cpp` file, outside `cpptools` entirely, to find out what actually breaks (link
   surface, DLL/redistribute story, version coupling to the installed LLVM 19.1.0). Only decide
   "extend `cpptools`" vs. "new parallel library next to it" once that's known, not before.
2. **Struct-layout visualization first, CFG second** — both plans effectively agree on this
   ordering already (struct layout is Phase 1–2 in `c++code-viz-plan.md`, §5 before §6 in the
   other), and it's the right call independent of that: layout extraction is a single-declaration
   query with no control-flow analysis and no "broken AST mid-typing" edge case to solve, so it's
   the smaller slice to prove the whole pipeline (worker thread → queue → Blend2D paint →
   `newui::RootView` overlay) end to end before taking on CFG's harder problems (loop/back-edge
   detection, the broken-AST fallback in §4/§6.4 of the two plans, cyclomatic complexity).
3. **Design the CFG data structures for the docx's four payoffs, not just rendering.** Concretely:
   carry a reachability flag per block (dead-code detection), a "both edges taken" slot per
   branch edge that a later coverage-instrumentation pass can fill in, and treat `Exception` as
   a first-class `ControlFlowEdge::Type` (already in the vision doc's struct) rather than an
   afterthought — these are cheap to add to the graph now and expensive to retrofit once the
   renderer already assumes the narrower "just successors + loop flag" shape from
   `c++code-viz-plan.md`.
4. **Reuse `EditThreadHost`'s `RunLoop` as the queue consumer**, not as another `RunAndWait()`
   caller — add a new debounce-timer + parse-worker thread whose only job is to push completed
   `StructVisualLayout`/`FunctionCFGVisualData` payloads into an SPSC queue that the existing
   edit thread drains on each loop tick, then invalidates/repaints the `newui::RootView`. This
   keeps the new pipeline additive to the existing `NativeEditControl` rather than restructuring
   its threading model.
5. **Everything in the vision doc's §2.1–2.7 (UML mapping, code-bubbles canvas, memory/runtime
   HUD, template unrolling, dependency heatmaps, profiling overlays) stays parked** until struct
   layout + CFG prove the pipeline shape works — they're valuable ideas but each implies its own
   data source (debugger/runtime hooks for the memory HUD and time-travel debugger, a
   `compile_commands.json`-wide pass for dependency heatmaps, profiler integration for §2.7) well
   beyond what a single-file Clang parse produces, and shouldn't gate or complicate the first two
   feature slices.

## 4. Resolving the libclang-vs-LibTooling question

### 4.1 Verified current state (checked directly, not assumed)

`C:\Program Files\LLVM` (the installed LLVM 19.1.0, from the `LLVM-*-win64.exe` release
installer per `CLAUDE.md`) was inspected directly:

- `include/` contains only `clang-c/` and `llvm-c/` — the C API headers. **There is no
  `include/clang/` tree at all** — no `clang/AST`, `clang/Tooling`, `clang/Analysis/CFG.h`,
  `clang/Basic`, etc. None of the headers either plan's code examples `#include` exist on this
  machine today.
- `lib/` contains `libclang.lib` and `LLVM-C.lib` only. **No `clangAST.lib`, `clangTooling.lib`,
  `clangAnalysis.lib`, `clangFrontend.lib`, `clangSema.lib`, `clangBasic.lib`, `clangLex.lib`, or
  any LLVM support libs** (`LLVMSupport.lib`, `LLVMCore.lib`, ...). There is nothing to link
  against for the C++ API even if the headers existed.
- `bin/` does ship a full roster of prebuilt LibTooling-based executables —
  `clang-tidy.exe`, `clang-check.exe`, `clang-query.exe`, `clang-doc.exe`, `clang-rename.exe`,
  `clang-move.exe`, `clang-refactor.exe`, and more. These prove the full Clang C++ AST/Tooling/
  Analysis stack *was* built for this LLVM release (each of those tools statically links large
  chunks of it) — the installer just doesn't expose the reusable library/header artifacts, only
  the finished binaries.

So this isn't "which API is technically better" — it's that **one of the two APIs the plans
assume isn't present on the dev machine at all**, in either header or library form. That's the
actual blocker to size up.

### 4.2 The three real paths, and what each costs

**(a) Build LLVM+Clang from source locally**, with `-DLLVM_ENABLE_PROJECTS=clang` and
`-DCMAKE_INSTALL_PREFIX` pointed somewhere, then `ninja install` (or MSBuild) to get a real
`include/clang/*` + `lib/clang*.lib` tree. This is the only way to get an exact version/ABI
match with the existing libclang install (same 19.1.0 checkout). Known costs, not estimates to
take lightly:
- A full LLVM+Clang Release build on Windows/MSVC is commonly **1–3+ hours** and **tens of GB**
  of disk for build artifacts, even restricting `LLVM_TARGETS_TO_BUILD` to `X86` and
  `LLVM_ENABLE_PROJECTS` to just `clang`. Needs Ninja (faster than MSBuild for this), Python,
  and enough free disk (historically people report 30–60GB+ for a full Debug+RelWithDebInfo
  tree; Release-only is smaller but still large).
- Must decide up front which CRT/runtime settings to build with (`/MD` vs `/MDd`, i.e.
  `LLVM_USE_CRT_RELEASE`/`LLVM_USE_CRT_DEBUG` in LLVM's CMake) — **these have to match whatever
  `cpp_codetools`/`NativeEditControl(s).dll`/`newui` build with**, or the two will crash at
  runtime (mixing CRT allocators across a DLL boundary is a classic, hard-to-diagnose Windows
  failure mode). Since this repo builds both Debug and Release configs, a from-source LLVM would
  need both CRT variants built too, roughly doubling the build cost.
- Ongoing maintenance: every time the LLVM version bumps (already a real event here, given
  libclang is manually version-pinned to 19.1.0), the from-source Clang libs need rebuilding too.
  This is a genuinely heavier commitment than "install a new LLVM .exe."

**(b) Find a prebuilt Windows dev archive that includes the C++ headers/libs.** LLVM's GitHub
release assets have, for some past versions, included a separate `clang+llvm-<ver>-x86_64-pc-
windows-msvc.tar.xz` (distinct from the `LLVM-<ver>-win64.exe` installer) that *does* carry the
full `include/clang` + `lib/clang*.lib` tree. Whether that asset exists, and in what CRT/Release-
vs-Debug flavor, **for 19.1.0 specifically has not been checked yet** (would need a web lookup of
the actual GitHub releases page — not done here, don't want to assert an unverified URL/filename)
. Even if it exists, it's typically a Release-CRT-only build, which reintroduces the CRT-matching
concern from (a) for anything linked into a Debug build of `NativeEditControl(s).dll`. vcpkg's
`llvm` port is the other option in this bucket (`vcpkg install llvm[clang,tools]`) but it builds
from source under the hood — same time/disk cost as (a), just with vcpkg managing the CMake
invocation.

**(c) Sidestep in-process linking entirely: a separate, standalone LibTooling helper process.**
Build a small, independent CLI tool (its own CMake project, *not* linked into `cpptools` or
`NativeEditControl(s).dll`) that takes a file path + compile args, runs the LibTooling extraction
(`ASTContext::getASTRecordLayout`, `clang::CFG::buildCFG`), and prints the resulting
`StructVisualLayout`/`FunctionCFGVisualData` payload as JSON (or another simple wire format) on
stdout. The existing debounced background-worker thread (§3.4 above) shells out to this helper
instead of calling into an in-process extractor.
- This still needs the LibTooling dev headers/libs to *build* the helper once — so it still needs
  path (a) or (b) to exist *somewhere* (a dev machine, CI) — but that build's CRT/ABI settings
  only have to be self-consistent within the helper's own process. It never has to match
  `cpp_codetools`'s own compiler settings, RTTI, or CRT, because nothing crosses a DLL boundary —
  only a subprocess boundary with a text/JSON pipe. This eliminates the single scariest class of
  failure in (a)/(b) (silent ABI/CRT mismatch crashes) at the cost of process-spawn latency and a
  serialization layer.
- Fits this project's existing shape well: `cppoutline` is already a separate deployable CLI
  built the same way `NativeEditControl(s).dll` is (both driven off the same root
  `CMakeLists.txt`), so "another small standalone tool, invoked as a subprocess" is not a new
  pattern here, just a new tool.
- Process-spawn cost (tens of ms typically on Windows for a small console exe) is very likely
  fine given the pipeline is already built around a 300ms debounce — this is not a per-keystroke
  hot path.
- Distribution gets *easier*, not harder, than in-process linking: ship one more small `.exe`
  next to `NativeEditControl(s).dll`, the way `libclang.dll` already gets copied next to
  `cppoutline`/`cpptools_tests` today via `cpptools_copy_libclang_dll`. No large static-link
  footprint inside the VSIX's main native DLL.

### 4.3 Cross-cutting risks, regardless of path chosen

- **RTTI/exceptions**: LLVM/Clang's own libraries are typically built with
  `LLVM_ENABLE_RTTI=OFF`. This matters less than it sounds, because Clang's own AST classes use
  LLVM's custom `isa<>`/`cast<>`/`dyn_cast<>` RTTI instead of `dynamic_cast`/`typeid` — so
  consuming code doesn't generally need compiler RTTI enabled to walk the AST. Still worth
  confirming with the actual header set once obtained, rather than assuming.
- **Version coupling**: unlike libclang's C ABI (explicitly designed to stay source/binary
  stable across LLVM releases — this is the whole reason `cpptools` picked it originally per
  `CLAUDE.md`), the C++ AST/Tooling/Analysis API has no such stability guarantee and does shift
  between LLVM releases. Whatever gets built in 4.2(a)/(b) is tied to 19.1.0 specifically and
  will need re-validation on the next LLVM upgrade — a real, recurring cost that libclang-only
  code doesn't pay.
- **Binary size**: LibTooling pulls in a large fraction of Clang's parser/sema/serialization
  machinery even for read-only AST walks (it's a full frontend, not a lightweight query API).
  Worth measuring actual `.exe`/`.dll` size delta once a probe links successfully, since "how big
  does the VSIX get" is a legitimate deployment concern with the redistribute story already
  covered in `CLAUDE.md`.

### 4.4 Smallest concrete spike (before touching `cpptools` at all)

1. Determine which of 4.2(a)/(b) is actually achievable in reasonable time — start with a web
   lookup of whether an LLVM 19.1.0 Windows dev archive with `include/clang`+`lib/clang*.lib`
   exists as a GitHub release asset (path b); fall back to path (a) only if nothing suitable
   turns up.
2. Once headers/libs exist somewhere, write the smallest possible standalone probe — a single
   `.cpp`, its own throwaway CMake target, **outside** `cpptools`/`NativeEditControl(s)` — that:
   parses one in-memory buffer containing a small `struct`, calls
   `ASTContext::getASTRecordLayout` on it, parses a second buffer containing one function with a
   branch and a loop, calls `clang::CFG::buildCFG`, and prints block/edge counts. This is the
   actual go/no-go test for 4.2(a)/(b).
3. Try both a Debug and a Release build of that probe against whatever was obtained in step 1, to
   surface the CRT-mismatch failure mode from §4.3 early rather than after `cpptools` integration
   work has started.
4. In parallel (cheap, no dependency on 1–3), prototype the 4.2(c) subprocess shape using
   whichever prebuilt `clang-*.exe` tool already on this machine comes closest to the need —
   e.g. check what `clang-check.exe -ast-dump` or `clang-query.exe` can already emit for a struct/
   function, purely to validate the "spawn a Clang tool, parse its stdout" mechanics, before
   committing to writing a *custom* helper tool at all. If an existing shipped tool's output can
   be parsed well enough, that avoids needing 4.2(a)/(b) altogether for a first version.
5. Decide based on 1–4's actual findings, not preference: if (b) turns up a usable prebuilt
   archive and the probe links cleanly in both configs, in-process LibTooling (extending
   `cpptools` or a new sibling library) is viable. If not, default to 4.2(c) — it's the only path
   that doesn't gate on solving the from-source-build problem at all.

### 4.5 Spike results (run 2026-08-31)

Ran steps 1 and 4 of §4.4. Artifacts in `bluesky/spike/` (`probe.cpp`, `layout_dump.txt`,
`cfg_dump.txt`).

**Path (b) is confirmed to exist, version-matched.** The GitHub API for the `llvmorg-19.1.0` tag
lists `clang+llvm-19.1.0-x86_64-pc-windows-msvc.tar.xz` as a real release asset, alongside the
`LLVM-19.1.0-win64.exe` installer already in use. This is the exact LLVM version already
installed, so it's the natural next candidate for getting real `include/clang`+`lib/clang*.lib`
without a from-source build.

**Update — downloaded and verified (2026-08-31): it has exactly what's needed.** Pulled the
806MB archive (via the GitHub API's `browser_download_url`, size confirmed as
`844572776` bytes both in the API metadata and on disk) and listed its contents with `tar -tJf`
(4,847 total entries; listing alone validates the whole xz stream decompresses cleanly — this
isn't a truncated/corrupt download). Confirmed present, individually, with real byte content after
extraction (not just matched by name in the listing):

- `include/clang/Analysis/CFG.h`, `include/clang/AST/ASTContext.h`,
  `include/clang/AST/RecordLayout.h`, `include/clang/AST/RecursiveASTVisitor.h` — everything
  §4.2's spike-scoped probe (§4.4 step 2) would need.
- `include/clang/Tooling/` — 79 files.
- `lib/clangAST.lib` (26MB), `lib/clangTooling.lib` (1MB), `lib/clangAnalysis.lib` (5.4MB),
  `lib/clangSema.lib` (36MB), `lib/clangFrontend.lib` (6MB), `lib/clangBasic.lib`,
  `lib/clangLex.lib` — the full link closure for `RecursiveASTVisitor`/
  `ASTContext::getASTRecordLayout`/`clang::CFG::buildCFG`. 233 `clang*.lib`/`LLVM*.lib` files
  total.
- **Bonus, directly relevant to §5.3's resident/preamble-reuse plan**: `lib/clangDaemon.lib`
  (19MB) and `lib/clangdMain.lib` — clangd's own implementation, including its preamble/
  incremental-reparse machinery, is present as a **linkable library**, not just something to
  study and reimplement. Whether it's usable as a dependency (its internal APIs weren't designed
  for external consumption, so this needs its own small spike before relying on it) is unverified,
  but it's a meaningfully better starting point than expected — worth investigating before
  hand-rolling `PrecompiledPreamble` usage from scratch.

This resolves path (b) as viable and version-matched — **no from-source LLVM+Clang build (path
a) is needed**. Files staged locally at
`%LOCALAPPDATA%\...\scratchpad\llvm-dev\extracted\clang+llvm-19.1.0-x86_64-pc-windows-msvc\`
(session-scoped scratch space, not part of this repo) for whenever the actual helper build
starts. Still unverified: CRT flavor (Release vs. Debug) the libs were built with — moot for the
subprocess-boundary design §4.6 already settled on (only matters for in-process linking, which
this project isn't doing), so not worth chasing further unless the plan changes.

**Incidental finding, worth recording so it doesn't cost time again**: this environment's
Git-Bash/MSYS `tar` can *list* archive contents correctly (`-tJf`) but silently extracts zero
bytes on `-x`, for any archive/destination combination tried, xz-compressed or plain `.tar` alike
— it reports exit code 0 and even prints per-file names under `-v` as if it succeeded. Windows'
own built-in `tar.exe` (invoke via the PowerShell tool, not Bash — `tar.exe -xf archive -C
destdir pattern`, note `-C` must precede the file-pattern arguments, and it doesn't support
GNU tar's `--wildcards` flag, but matches glob patterns by default without it) extracted correctly
with real content. If this comes up again: use the PowerShell tool for any real `tar -x` in this
environment, not Bash.

**Path (c) turned out cheaper than scoped — no custom helper tool needs to be written at all for
a first version.** §4.2(c) originally proposed *building* a standalone LibTooling-based CLI
helper. The spike instead pointed the **already-installed `clang++.exe`** (no LibTooling headers/
libs needed, on this machine or in the shipped product — it's the exact same binary
`cpptools_copy_libclang_dll`'s LLVM install already requires) at Clang's internal debug-dump
flags, on `probe.cpp` (a `struct PaddedThing { char a; int b; char c; double d; };` plus a
`branchyLoop` function with an `if` inside a `for`):

- **Struct layout**: `clang++.exe -Xclang -fdump-record-layouts-complete -fsyntax-only probe.cpp`
  prints exact byte offsets, `sizeof`, and `align` per struct directly:
  ```
  0 | struct PaddedThing
  0 |   char a
  4 |   int b        <- confirms 3 bytes of inter-field padding after `a`
  8 |   char c
 16 |   double d      <- confirms 7 bytes of padding after `c`
    | [sizeof=24, align=8, nvsize=24, nvalign=8]
  ```
  This is exactly the offset/padding data `ast_layout_extractor.cpp`/`VisualDataExtractor` in
  both plan docs set out to compute via `ASTContext::getASTRecordLayout` — obtained here with a
  command-line flag instead of a linked API call. (Note: `-fdump-record-layouts`, without
  `-complete`, dumps nothing for a struct that's merely declared and never instantiated/used —
  layout computation is lazy; `-complete` forces it for every record regardless of use, which is
  what's needed for a "just show me every struct in this buffer" use case.)
- **Control flow graph**: `clang++.exe -cc1 -analyze -analyzer-checker=debug.DumpCFG probe.cpp`
  (the `-cc1`-direct form was needed — going through the normal driver with
  `-Xclang -analyze -Xclang -analyzer-checker=...` hit an unrelated `-fsyntax-only`-vs-`-analyze`
  "action ignored" conflict) prints a full basic-block graph with predecessor/successor lists and
  branch/loop terminators, e.g. for `branchyLoop`: `B6` is the `for (...; i < n; ...)` condition
  block with two successors (`B5`, the loop body entry, and `B1`, the return block — i.e. the
  loop-exit edge), `B5` is the `if (i % 2 == 0)` block with two successors (`B4`/`B3`, the two
  branches), and `B2` (the `++i` increment) feeds back into `B6`, i.e. the back-edge. This is
  structurally the same graph `clang::CFG::buildCFG()` builds — because it *is* the same builder,
  just invoked via the analyzer's debug checker instead of a linked API call.

**New caveats surfaced only by actually running this, not foreseeable from the plan docs alone:**

- **No JSON/structured form for the CFG dump.** Checked `-cc1 -analyzer-config-help` for a
  structured-output option; the only JSON-related analyzer config is `serialize-stats`
  (statistics, unrelated). The CFG dump is LLVM's internal ad hoc pretty-printer text, not a
  documented or versioned wire format — parsing it means writing a bespoke text parser, which
  carries its own version-fragility risk (the same category of cost as §4.3's "no ABI stability"
  concern for in-process LibTooling, just relocated from binary ABI to text-format shape).
- **The CFG dump has no source line numbers.** It prints pretty-printed statement text
  (`total`, `[B3.2] (ImplicitCastExpr, LValueToRValue, int)`, `T: if [B5.6]`) per block, not the
  `startLine`/`endLine` that both plans' `CFGBlockVisualData` want for gutter placement. Getting
  real line ranges this way would need a second pass — e.g. cross-referencing against
  `-Xclang -ast-dump=json` output (which does carry `"line"`/`"range"` `SourceLocation` fields)
  by statement identity — that cross-referencing is unsolved and untested by this spike; it's the
  single biggest remaining gap in the "just shell out to clang++.exe" approach and the right
  target for the next spike increment if this path is pursued further.
- **`-fdump-record-layouts-complete` dumps every complete record type in the translation unit**,
  including compiler-injected ones with no source presence at all (`__NSConstantString_tag`
  showed up unprompted in the output, ahead of `PaddedThing`). Needs filtering by declaring
  file/name — the same problem `cpptools`'s existing libclang-based parser already solves via
  `clang_Location_isFromMainFile()`, so that filtering logic is reusable in spirit even though the
  data source here is different.
- **Unrelated but worth flagging separately**: the installed LLVM 19 clang++ rejects the
  installed VS "Insiders" MSVC STL headers outright (`static assertion failed: error STL1000:
  Unexpected compiler version, expected Clang 20 or newer`) the moment a real standard-library
  header (even just `<cstdint>`) gets included. Irrelevant to the probe above (it only ever fed
  clang++ a raw, header-free buffer, which is the same shape the debounced-worker pipeline would
  feed it — editor buffer text, not a fully-`#include`-resolved translation unit), but it means
  this subprocess approach can't be pointed at a real project `.cpp` file that includes `<vector>`
  etc. without hitting the same wall — a separate, orthogonal problem (this dev machine's LLVM/VS
  STL version pairing, not the CFG/layout extraction approach itself) worth its own note if this
  path gets pursued past single-buffer probes.

**Initial recommendation (superseded — see §4.6)**: both struct-layout and CFG data are obtainable
*today*, from the LLVM install already required by this project, with zero build/link work and
zero new binary to write — which makes "shell out to `clang++.exe` with debug-dump flags, parse
the text" the cheapest path to a working first version. On review this undervalued how structural
(not incidental) the gaps found above are, and how much of the rest of this project's ambition
depends on real AST access regardless. See §4.6.

### 4.6 Revised direction: build the LibTooling helper once, out-of-tree

User review of §4.5 raised the right objection: the clang++.exe-scraping path is fast to reach a
demo, but the two gaps it hit — no source line numbers, no stable/structured output — aren't
incidental parsing annoyances to patch later. They're inherent to using an internal debug
pretty-printer as a data source instead of the real API, and closing them for real (proper
`SourceManager`-derived line ranges, a JSON schema under our own control) means building against
LibTooling anyway. Writing the pipeline-integration side (worker thread, debounce, queue,
`newui`/Blend2D consumer — §3.4) against scraped clang++.exe text now, only to redo the extractor
half once line numbers/structured output/deeper queries (UML mapping, ownership graphs, template
unrolling — §1's vision-doc features, all needing real AST traversal, not debug dump flags) force
a move to LibTooling, means paying the integration cost twice for no lasting benefit — the scraped
text format was never going to be the long-term data source.

This reframes what "build LibTooling" actually requires, in a way that changes the calculus in
§4.2 and §4.3:

- **It doesn't need to be built inside `cpp_codetools`'s own build, or even on every dev
  machine's normal edit-build-test loop.** Same shape as this project's existing relationship
  with LLVM itself: LLVM 19.1.0 isn't `FetchContent`-built by `cpp_codetools`'s own
  `CMakeLists.txt` (unlike `newui`) — it's an external prerequisite the build expects to already
  exist, pointed at via `CPPCODETOOLS_LLVM_ROOT`. A LibTooling-based helper tool built once,
  living outside this tree, is the same pattern one level further out: a standalone artifact with
  its own (infrequent) build/upgrade cycle, decoupled from `cpp_codetools`'s own release cadence.
- **It doesn't need to be linked in-process.** §4.3's CRT/ABI-matching risk (the single scariest
  item in that section — mismatched `/MD` vs `/MDd` across a DLL boundary causing hard-to-diagnose
  crashes) only applies to *linking*. A helper invoked as a subprocess, the way `cppoutline`
  already is a separate deployable `.exe` next to `NativeEditControl(s).dll`, only has to *run*
  correctly — its own internal CRT/RTTI/exception settings never have to match
  `cpp_codetools`'s. This was already 4.2(c)'s original framing, before the spike's clang++.exe
  shortcut made it look temptingly avoidable; the shortcut turned out to not actually replace it.
- **We get to define the wire format**, instead of parsing an internal, versionless debug dump.
  A helper built with real LibTooling can emit exactly `StructVisualLayout`/
  `FunctionCFGVisualData`-shaped JSON (matching §1's data-structure discussion, including the
  reachability/coverage/exception-edge fields the docx's payoffs call for) directly from
  `ASTContext::getASTRecordLayout`/`clang::CFG` and real `SourceManager` line numbers — solving
  both gaps §4.5 found, by construction, rather than by cross-referencing two different debug
  dumps and hoping their statement identities line up.
- **What doesn't go away**: version coupling to a specific LLVM release (the helper's build is
  still pinned to whichever LibTooling headers/libs it's built against, and the C++ AST API still
  has no stability guarantee across LLVM versions — §4.3), and the one-time build cost itself
  (§4.2(a)'s hours/tens-of-GB, or §4.2(b)'s now-confirmed `clang+llvm-19.1.0-x86_64-pc-windows-
  msvc.tar.xz` archive, still unverified for actual header/lib contents and CRT flavor). Framing
  it as "pay once, outside the tree" doesn't erase that cost — it just means it's paid once and
  amortized, rather than avoided at the price of building on a foundation likely to get thrown
  away.

**Updated recommendation**: target a standalone LibTooling-based helper CLI, built once outside
`cpp_codetools`, invoked via subprocess from the debounced worker thread (§3.4) — i.e. 4.2(c) as
originally scoped, not the clang++.exe-scraping variant. Start by pulling
`clang+llvm-19.1.0-x86_64-pc-windows-msvc.tar.xz` (§4.2(b), now confirmed to exist and version-
matched) and checking whether it actually contains the needed `include/clang`+`lib/clang*.lib`
tree and in what CRT flavor, before falling back to a from-source build (§4.2(a)) only if it
doesn't pan out. The clang++.exe-scraping spike (§4.5) isn't wasted — it already validated that
both struct-layout and CFG *shape* (what fields/blocks/edges look like for real code) match the
plan docs' expectations, which is useful ground truth for designing the helper's JSON schema and
for a quick sanity-check harness — it just shouldn't be the thing the actual editor pipeline
integrates against. **This recommendation needs one more constraint layered on: see §5 —
"subprocess" turns out to mean a resident, long-lived helper, not spawn-per-keystroke-pause.**

## 5. Real-time / perceived-latency budget

A concern raised on review: this has to feel real-time to the person typing. The first pass at
this section used a ~100ms perceived-lag threshold; on further review that was corrected to defer
to the ~300ms debounce both plan docs already specify (§3) as the working figure, rather than
inventing a separate, stricter number not grounded in either source doc. That correction loosens
some of what follows below without invalidating the underlying shape of the concern — recorded
here rather than silently rewritten, since it changes which conclusions are load-bearing and
which were an artifact of the tighter number.

### 5.1 Two different budgets, not one

- **The 300ms debounce (§3, both plan docs) absorbs keystroke-to-keystroke timing**, and is now
  also the working figure for how long the round trip *after* the debounce fires can reasonably
  take — spawn/dispatch → parse → extract → serialize → transmit → deserialize → repaint — before
  it reads as a second, separate lag stacked on top of the pause the user already expects. That's
  a materially more forgiving target than the original 100ms draft used, and it changes how urgent
  the mitigations in §5.3 actually are (see below).
- **Anything with no debounce cushion at all is still the real risk, and this part is unaffected
  by the 100ms→300ms correction.** The vision doc's §2.2 "X-ray" hover lens, a hover tooltip on a
  struct-padding segment (§4.1/§5.4 of the vision doc), or panning/zooming the "blast radius"
  mini-radar (§4.3) are interaction-triggered, not edit-triggered — there was never a debounce
  budget covering these regardless of whether the number above it is 100ms or 300ms. A hover
  tooltip taking 300ms to appear would itself read as laggy. These still need to be served from
  **already-computed, in-memory data from the last successful parse**, never a fresh
  parse-on-demand — a rendering/caching-layer requirement, not an extraction-engine one, but one
  that has to be designed in from the start. Worth flagging so the Blend2D-side design (§3 point
  4, the `EditThreadHost`-owned queue consumer) explicitly separates "latest committed frame,
  always available for hover/pan/zoom" from "next frame, being computed."
- **Separately, the Blend2D repaint itself has its own, much tighter budget** — the plan docs'
  120+FPS target is ~8ms/frame, far stricter than either 100ms or 300ms. That's already addressed
  by the existing design (persisted `BLPath` allocations, `BLImage` layer-caching, viewport
  culling — Phase 5 of `c++code-viz-plan.md`, §4.5 of the vision doc) and is orthogonal to this
  section: it's about redrawing already-computed geometry smoothly, not about how fresh that
  geometry is.

### 5.2 What was actually measured, and what it means against the corrected budget

Timed the already-installed `clang++.exe` (not a purpose-built helper — the closest available
stand-in for "cost of invoking a Clang-linked binary per request") against `probe.cpp` from the
§4.5 spike, via PowerShell `Measure-Command`:

- First invocation: ~31ms. Five warm repeats via the normal driver: ~18–20ms each. Five warm
  repeats via `-cc1` directly (skipping the driver's own re-exec of `clang.exe` as a
  subprocess of itself, which the plain driver path does internally): ~15ms each, aside from one
  ~26ms outlier.
- **This is a best-case lower bound, not a realistic estimate**, for the same reason as before:
  `probe.cpp` has zero `#include`s and no real compile args — no header search paths, no resolved
  `compile_commands.json` entries, no STL. Both plan docs' pipelines pull real compile args from
  `compile_commands.json` specifically *because* accurate struct layout and CFG data needs real
  type definitions. The moment real project headers get pulled in, parse time is dominated by
  header parsing, not the small edited buffer — a cost this measurement doesn't capture, and one
  well known to be far larger than ~15ms for any nontrivial header set. (Also still where §4.5's
  STL1000 rejection would surface — unresolved, orthogonal to timing.)
- **Against a 300ms budget instead of 100ms, this measurement reads more comfortably.** ~15–30ms
  of pure spawn+trivial-parse overhead leaves roughly an order of magnitude more headroom for the
  unmeasured real-header-parsing cost than it did against the original, tighter number. It no
  longer looks like a foregone conclusion that a from-scratch full reparse per debounce tick blows
  the budget for typical single-file or moderate-header-set edits — it looks like a genuinely open
  question that depends on real header-set size, one worth actually profiling against a realistic
  project file before assuming either outcome.

### 5.3 What this changes about "resident process, not spawn-per-tick"

The architectural direction from the original draft of this section — favor a long-lived resident
helper over spawning fresh per debounce tick — still holds, but for a narrower and more honest set
of reasons now that the budget is 300ms rather than 100ms:

- **Still worth doing, but no longer justified purely by "100ms is too tight to survive process
  spawn."** It measurably isn't, even against real headers, until proven otherwise by profiling.
  The remaining case for a resident process is the same one that already motivated
  `EditThreadHost` in this project: avoiding repeated `CompilerInstance`/`TargetInfo`/builtin-
  macro-table setup cost session-over-session is good practice and matches an established local
  pattern, not an emergency fix for a budget about to be blown.
- **Preamble/incremental reparse (`clang::PrecompiledPreamble`, the technique clangd is built
  around) downgrades from "materially larger required scope, needed to hit the budget" to "the
  right investment if and when profiling on real project files shows a from-scratch reparse
  doesn't fit in 300ms."** It may still turn out to be necessary — large header graphs (heavy STL
  use, big project headers) are a real possibility this hasn't been tested against — but it's no
  longer something to build defensively before there's evidence it's needed. `clangd.exe` (already
  present at `C:\Program Files\LLVM\bin\clangd.exe`) remains worth a look for the *technique* if
  that evidence shows up, though its own LSP surface doesn't expose CFG/layout data directly and
  wouldn't replace the §4.6 helper.
  **Addendum from §7's research**: clangd's own documentation describes preamble reuse as "the
  most important optimization in clangd," with a real, published shape to the cost curve —
  **the initial preamble build can take tens of seconds**, while incremental builds against an
  already-built preamble are sub-second. That's a genuinely useful number this section didn't have
  before: it validates "build once, reuse" for the steady state (the 300ms budget is realistic
  *after* the preamble exists), but it also means **first file open, and any edit that touches the
  preamble region itself (an `#include` line), is not going to fit inside 300ms regardless of
  helper architecture** — that's a cost to design the UI around (an explicit "indexing..."/"parsing
  headers..." state, matching how the vision doc's "ghost frame" fallback already handles broken
  parses) rather than a latency bug to chase.
- **Cached "last good frame" stays required regardless of any of the above** — §4.4 of the vision
  doc and Phase 4 of `c++code-viz-plan.md` already call for retaining the last known-good
  structural data when a parse fails on broken syntax mid-edit, and the same cache doubles as the
  answer to 5.1's "no debounce cushion" interactions. This conclusion doesn't depend on the
  100ms-vs-300ms question at all.

**Net effect on §4.6's recommendation**: unchanged in direction (build the LibTooling helper once,
out-of-tree, real AST access, JSON we control). The resident-process shape is still the better
long-term target, but is no longer asserted as a day-one hard requirement to hit the latency
budget — a first version doing a straightforward full reparse per debounce tick, invoked via
subprocess, is a reasonable place to start and measure from, with "make it resident" and "add
preamble reuse" as the next increments *if profiling on real project files says they're needed*,
not assumed up front. **Superseded by §6 below** — the evidence-driven sequencing this paragraph
proposed was reconsidered against a stated preference for building foundational pieces correctly
the first time, rather than starting minimal and reworking later.

## 6. Decisions

Two things below are decided, not just recommended — both settled on the same stated principle:
build foundational, hard-to-reverse pieces correctly the first time rather than a minimal version
meant to be reworked once evidence comes in.

1. **Extraction engine: the standalone LibTooling helper (§4.6), not the clang++.exe-scraping
   shortcut.** Decided specifically because CFG data isn't really obtainable any other way — the
   clang++.exe debug-dump route (§4.5) got a demo-shaped answer fast, but hit structural gaps (no
   source line numbers, no stable/versioned output format) that scraping a debug pretty-printer
   can't close, only a real `clang::CFG`/`SourceManager` walk can. §4.5's spike output is still
   useful ground truth for the helper's JSON schema, just not something to build the real pipeline
   against.
2. **Build it resident, with preamble/incremental reparse, from the start — not the
   evidence-driven "start with per-tick full reparse, add residency only if profiling shows it's
   needed" sequencing §5.3 originally proposed.** This is the same "do it correctly upfront"
   reasoning applied to the second open question: since the helper is being built once and
   properly anyway (decision 1), starting with the naive spawn-per-tick version and likely
   reworking a meaningful fraction of it later once a real project's header set turns out too slow
   cuts against that same reasoning. Recorded explicitly as an *extension* of the stated principle
   to a second decision, not something separately re-argued on its own latency merits — §5.1's
   two-budgets framing and §5.2's spawn-cost measurement remain accurate background (they explain
   *why* residency isn't forced by the numbers alone), they just no longer gate *when* the resident/
   preamble architecture gets built.

Net shape of the helper going forward: a standalone LibTooling-based CLI/server, built once
outside `cpp_codetools`, resident for the life of an editor session (started once, the same
lazy-shared-instance pattern `EditThreadHost` already uses), using `clang::PrecompiledPreamble`-
style incremental reparse rather than a from-scratch parse per debounce tick, talking to the
editor's worker thread over a persistent channel (not `CreateProcess` per request), emitting a
JSON schema we control directly from `ASTContext::getASTRecordLayout`/`clang::CFG`/`SourceManager`
line numbers. Still unbuilt — this is still a planning document — but no longer an open question
to revisit without new evidence.

## 7. Prior art

Before going further, checked whether any of this has been tried before and what happened. Four
areas, matching the plan docs' own feature breakdown:

### 7.1 Spatial "code bubbles" canvas (vision doc §2.2)

**Validated, then abandoned for non-technical reasons.** Code Bubbles (Brown University,
Bragdon et al., CHI/ICSE 2010) is the actual research project the vision doc's phrasing is drawn
from — a real controlled user study found subjects completed coding-comprehension tasks **33.2%
faster** than with Eclipse. Microsoft Research and the Visual Studio product team took it
seriously enough to ship it as **Debugger Canvas**, a free VS2010 SP1 Power Tool, in June 2011.
It never got a release past v1.1 (Jan 2012) and quietly stopped getting updates — no technical
failure on record, it reads as a maintenance/investment decision. The published "industrial
experience" writeup's own conclusion is directly relevant here: the paradigm worked well **"when
the user has a long or complex call path, a large or unfamiliar code base, or complex control
patterns,"** but succeeds **"as a mode in the existing user experience rather than a
replacement."** That's an independent, evidence-backed argument for something this project already
does by construction — `codetools++` is registered as an *alternate* editor at low priority, never
the default (CLAUDE.md) — not a new consideration, but good confirmation the existing framing is
the right one.

### 7.2 Struct-layout/padding visualization (§1 Phase 1–2 of both plan docs)

**Already solved and shipped, just not in the live-while-typing form this project wants.**
`Viladoman/StructLayout` is a real, actively-maintained Visual Studio extension (and there are VS
Code equivalents) that already does almost exactly the Phase 1–2 struct-layout visualization —
**extracted via Clang LibTooling**, which independently confirms LibTooling as a workable
extraction mechanism for this specific data (reinforcing §4.6's decision from a different angle:
someone else already built the "parse a struct, get its layout" half of this and it works). The
one thing it doesn't do is update live/automatically — it's triggered on demand (right-click /
keybinding), not on a debounce timer. That on-demand-vs-live gap is the actual novel slice of this
project's struct-layout feature, not the extraction technique itself, which is already
de-risked.

### 7.3 Live/interactive CFG visualization for C/C++ (§6 of both plan docs)

**Thin precedent, and what exists corroborates this project's own conclusions rather than
challenging them.** Clang's own documentation describes the `debug.ViewCFG`/`debug.DumpCFG`
checkers used in the §4.5 spike as tooling for the static analyzer's *own developers* to debug the
analyzer, explicitly noting it "should not be used normally" — independent confirmation, from
Clang's own docs, of §4.5/§6's conclusion that scraping those checkers isn't a real integration
target. The closest thing to a live interactive C++ code-structure explorer, Sourcetrail, shipped
for years, was open-sourced in 2019, then discontinued by its own team in 2021 — their stated
reason was commercial ("not enough paid customers... hard to sell"), not technical. No precedent
was found either way for a *live-while-typing* CFG overlay specifically — this looks like
genuinely less-charted territory than struct-layout (§7.2), where shipped, working precedent
exists.

### 7.4 Real-time Clang parsing feeding a live UI

**The infrastructure problem is solved and proven at scale — with real numbers, folded into §5.3
above.** clangd's preamble-reuse strategy is mature, documented, and comes with a published cost
shape (tens-of-seconds cold build, sub-second warm incremental builds) that directly firms up the
latency discussion. What wasn't found anywhere: a tool feeding live semantic data (CFG, memory
layout, or anything comparable) into a **custom low-level 2D renderer** (Blend2D, Skia, Direct2D)
rather than LSP-based editor decorations. That absence, against how much *did* turn up for the
other three areas via the same search effort, is itself informative — it's the one piece of this
plan without a "someone already tried this" reference point in either direction.

### 7.5 Overall read

Most of the individual pieces here are not unexplored — struct-layout extraction, spatial-canvas
UX, and incremental-parse infrastructure all have real, mostly positive prior art to lean on. The
two places genuinely pushing past what's been tried before are **live (not on-demand) CFG
visualization** and **a bespoke low-level renderer instead of LSP decorations** — both worth
treating as the actual research risk in this plan, rather than the extraction-engine or
architecture questions §4–§6 already worked through.

**Correction on the closing point of the original research pass**: it flagged that the two closest
shipped precedents (Debugger Canvas, Sourcetrail) both worked technically and still died — of
maintenance/investment and commercial adoption respectively — and framed that as a risk category
this project should track. On reflection that framing doesn't fit: this is a personal tool for one
user (see the top of this document), not a product that needs paying customers or broad
voluntary adoption to justify itself. Debugger Canvas's and Sourcetrail's actual failure modes —
nobody kept funding the team, not enough people would pay for it — have no analogue here; the only
thing that can make this "fail" is if it isn't technically sound or isn't actually pleasant to use
day to day, which is squarely what §4–§6 are already working through. The useful part of that
research pass isn't the cautionary framing, it's the positive technical validation: Code Bubbles'
UX was measured to work, StructLayout proves LibTooling extraction works, clangd's preamble
strategy proves the latency problem is solvable. That's what's worth carrying forward.

## 8. Revised: link in-process, not subprocess

§4.6/§6 decided on a subprocess-invoked helper specifically to sidestep the CRT/ABI-matching risk
described in §4.3. On review, that risk was overweighted for this project's actual circumstances,
and the decision is reversed: **link the Clang C++ libraries directly, in-process.**

### 8.1 Why the reversal

- **Real, working precedent exists, on this machine, from this user** — not a hypothetical. A
  separate project, `D:\code\scratch-lang`, links LLVM's C++ libraries (`LLVMCore`,
  `LLVMOrcJIT`, `LLVMExecutionEngine`, `LLVMCodeGen`, and more — a JIT compiler backend, the LLVM
  side rather than Clang's AST/frontend side, but the same category of non-ABI-stable C++ library
  linking) directly into a real, working `.vcxproj`-based build. §4.3's risk was framed
  abstractly, weighing hypothetical failure modes; this is direct counter-evidence that the
  approach works in practice, for this exact user, on this exact machine.
- **The Release-vs-Debug distinction §4.3 raised as the scary case is, in the user's own
  assessment, "annoying but can be worked around,"** and this is a personal tool with no
  obligation to support unknown build configurations or a wide compatibility matrix — the
  "'multiple unknown consumers might mismatch CRT settings' worry that motivated §4.3 doesn't
  apply when there's exactly one consumer, fully under the same person's control.
- **No obligation to chase the latest LLVM version** was explicitly stated as acceptable — pin to
  one version, stay there. This directly addresses §4.3's "recurring cost on every LLVM upgrade"
  concern: it's only a recurring cost if upgrades are mandatory, and they aren't here.
- **It's simpler**, and simpler was the deciding factor in the user's own words ("easier to
  manipulate things"). In-process linking means direct function calls into `RecursiveASTVisitor`/
  `ASTContext`/`clang::CFG` results, no JSON wire-format design, no pipe/IPC protocol, no process
  lifecycle management, no serialization/deserialization layer. A meaningful amount of the
  complexity §5 and §6 worked through (resident-process architecture, preamble-reuse-over-a-pipe)
  was solving problems specific to the subprocess boundary — most of that complexity evaporates
  once the boundary is gone.

### 8.2 What was verified, not assumed

Checked the actual CRT flavor of the prebuilt archive from §4.5/§4.6, rather than continuing to
treat it as an open question:

- **The official prebuilt `clang+llvm-*-windows-msvc.tar.xz` archive is linked against `/MT`**
  (static Release CRT) — confirmed via `grep -a` for embedded linker directives in
  `clangAST.lib`: `/DEFAULTLIB:libcmt.lib`, `/DEFAULTLIB:libcpmt.lib` (the static-CRT import
  libs; a `/MD` build would instead reference `msvcrt.lib`/`msvcprt.lib`). This is a real,
  practical mismatch if `cpp_codetools` builds `/MD` (its own `CMakeLists.txt` has no explicit
  `CMAKE_MSVC_RUNTIME_LIBRARY`/CRT override, so it inherits CMake/MSVC's own default, which for a
  Visual-Studio-generator project is `/MD` — not independently confirmed by inspecting a built
  `cpp_codetools` binary, but a reasonable inference from the absence of any override).
- **`scratch-lang`'s own from-source LLVM build is `/MD`** (`RuntimeLibrary: MultiThreadedDLL` in
  `scratch-tool.vcxproj`, both Debug and Release configs) — and its `build\CMakeCache.txt` has
  **no `LLVM_USE_CRT_RELEASE`/`CMAKE_MSVC_RUNTIME_LIBRARY` override at all**. The `/MD` result
  isn't from a special flag — it's what a plain `cmake -G "Visual Studio 17 2022" ...` build
  produces by default. The official prebuilt binaries are the ones that deliberately override to
  `/MT`, for standalone redistribution (no VCRUNTIME DLL dependency to ship alongside them) — a
  concern that doesn't apply to a library meant to be linked into this project's own build.
- **That same `CMakeCache.txt` also confirms `LLVM_ENABLE_EH:BOOL=OFF` and
  `LLVM_ENABLE_RTTI:BOOL=OFF`**, and the consuming `scratch-tool.vcxproj` matches with
  `_HAS_EXCEPTIONS=0` as a preprocessor define — a concrete, already-solved answer to §4.3's
  RTTI/exceptions question, not something to figure out from scratch.
- **`LLVM_ENABLE_PROJECTS` is empty in that build** (`LLVM_ENABLE_PROJECTS_USED:BOOL=OFF`) — it's
  LLVM-only, confirmed by `built/LLVM/include` containing only `llvm`/`llvm-c`, no `clang` at all.
  It doesn't yet have what this project needs, but the fix is one CMake flag on an already-proven
  recipe, not a new build system to figure out: add `-DLLVM_ENABLE_PROJECTS=clang` (and
  `clang-tools-extra` too, to also get `clangDaemon.lib`/`clangdMain.lib` — see §4.5's note on
  those being useful for preamble reuse), same generator (`Visual Studio 17 2022`), same
  `LLVM_TARGETS_TO_BUILD=X86` scoping that already kept the original build's scope reasonable.
- **No collision with the existing libclang-based `cpptools`.** `scratch-lang`'s LLVM build
  installs to `C:\Program Files (x86)\LLVM` — a different location from the `C:\Program
  Files\LLVM` install `cpptools`/`cppoutline` already depend on (per `CLAUDE.md`). More
  fundamentally, `cpptools` only ever calls into `libclang.dll` through its pure C ABI
  (`clang-c/Index.h`) — a C-ABI-only boundary is immune to the CRT-matching problem in the first
  place (that's a substantial part of why libclang was designed as a C API), so nothing about
  adding a `/MD`, clang-enabled LLVM build changes anything about how `cpptools` already works.

### 8.3 Net shape, revised

Supersedes §4.6's "Updated recommendation" and §5's subprocess-focused latency discussion (kept
in place above as the reasoning trail, not deleted — see §4.6/§5.3 for what changed and why):

- **Build LLVM+Clang from source**, reusing the exact proven recipe already sitting at
  `D:\code\llvm-project-llvmorg-19.1.6` (same generator, same `LLVM_TARGETS_TO_BUILD=X86`
  scoping, same implicit `/MD` default — don't add a CRT override, the absence of one is what
  produces the right answer), with `LLVM_ENABLE_PROJECTS=clang;clang-tools-extra` added. This
  supersedes §4.2(b)'s prebuilt-archive path — the archive is still useful as a fast way to get
  headers for reference/IDE purposes, but not as the actual link target, since its `/MT` CRT
  doesn't match.
- **Link the resulting `clangAST.lib`/`clangTooling.lib`/`clangAnalysis.lib`/`clangSema.lib`/
  `clangFrontend.lib`/etc. directly into a new `cpp_codetools` target** — likely a new library
  sitting alongside `cpptools` (not replacing it; `cpptools`'s existing libclang-based outline
  feature keeps working exactly as today), consumed by `NativeEditControl(s).dll`'s new
  struct-layout/CFG visualization code. Direct function calls, no wire format, no IPC.
  `_HAS_EXCEPTIONS=0`/RTTI-off need to propagate to this new target's own compile settings to
  match what the linked Clang libs were built with.
- **§5's latency concerns simplify substantially.** Process-spawn cost, serialization cost, and
  pipe round-trip latency all disappear — they were specific to the subprocess boundary. What's
  still true regardless: parsing is still slow relative to a UI frame budget, so the work still
  belongs on a background worker thread (not the UI thread), still behind the same 300ms debounce,
  still benefiting from preamble/incremental reparse for large header sets (now directly available
  in-process via `clang::PrecompiledPreamble`, or potentially by linking `clangDaemon.lib`
  directly rather than reimplementing its logic — still worth its own small spike, per §4.5's
  note, now more attractive since there's no IPC layer to design around it).
- **Concrete next step**: rebuild `D:\code\llvm-project-llvmorg-19.1.6`'s configure with
  `clang;clang-tools-extra` added to `LLVM_ENABLE_PROJECTS` (a reconfigure + rebuild of an
  existing tree, not starting over), then verify the resulting `clangAST.lib` etc. actually link
  against `msvcrt.lib`/`msvcprt.lib` rather than `libcmt.lib`/`libcpmt.lib` (same `grep -a`
  check used in §8.2) before writing any integration code — confirm the fix worked before
  building on top of it.

## 9. Looking into §2.3: Live Runtime & Memory HUDs

The vision doc's §2.3 (memory-layout visualizer with lifetime/cache-miss coloring, plus
gutter-scrubbable time-travel debugging) was explicitly parked in §3 point 5 as needing "its own
data source... well beyond what a single-file Clang parse produces." Checked what that data
source would actually have to be, since "needs a debugger" was a placeholder, not an answer.

### 9.1 This is a different technology stack, not an extension of the current one

Everything decided in §4–§8 is about **static source analysis** — parsing text, walking an AST,
no running program involved. §2.3 needs the opposite: **live process instrumentation** — reading
actual stack/heap contents, actual execution history, from a process that is actually running.
That's a different API family entirely (Windows debug-engine-style COM interfaces, not
`clang::CFG`/`ASTContext`), and it's worth being explicit that in-process-linking the Clang
libraries (§8) buys nothing here — this would be a separate integration, likely its own separate
helper/component, not an extension of the struct-layout/CFG one.

### 9.2 Time-travel debugging: real, current, load-bearing prior art

Checked whether Microsoft's own Time Travel Debugging (TTD, shipped with WinDbg Preview) still
exists and whether it's usable as a building block rather than something to reimplement —
deterministic record/replay of a running process is one of the genuinely hardest problems in
systems software, not something to take on from scratch for a personal tool.

- **TTD is real, current, and Microsoft's own.** It records a full execution trace of a process
  and replays it forward *and backward*, with queries over the whole trace — exactly the
  "scrubbing through loop iterations and mutations" the vision doc describes, already built and
  maintained by the team that makes the debugger this whole editor concept is trying to replace.
- **As of a recent WinDbg release (1.2510.7001.0), Microsoft shipped an experimental Replay API
  SDK for external integration** — documented as *"the same API that the debugger uses to
  interact with TTD"* (the same machinery behind WinDbg's own `.Calls()`/`.Memory()` commands),
  at `aka.ms/ttdsdk`. This is the single biggest de-risking finding in this section: instead of
  building a recording VM (a multi-year undertaking even for an expert team), the realistic path
  is `TTTracer.exe` (already documented, ships with WinDbg) to record a trace, then this Replay
  SDK to query it programmatically and drive a custom gutter-scrubber UI.
- **Real caveat, not glossed over**: the SDK is explicitly *experimental* — no stability
  guarantee, could change shape or be pulled in a future WinDbg release, and its actual
  language/ABI surface (COM? a C API? what a consuming `.lib`/header set looks like) hasn't been
  checked — that's the concrete next step if this gets picked up, the same "verify before building
  on it" discipline applied to the LLVM archive in §4.5/§8.2, not yet done here.
- **This also substantially de-risks the memory-HUD's "lifetime" piece for free**: if TTD
  integration happens at all, "what does the stack/heap look like at this recorded instant" is
  exactly what the Replay SDK is *for* — querying memory state at an arbitrary point in a trace is
  TTD's whole reason to exist, not a separate capability to build.

### 9.3 Cache-miss frequency: the genuinely hard piece, probably not worth it as stated

Checked what real cache-miss/PMU (hardware performance counter) data actually requires on
Windows, since the vision doc lists it alongside lifetime/padding coloring as if it's the same
tier of difficulty. It isn't:

- There's no simple, direct Windows API for this. The realistic options are Intel VTune (a full
  profiling suite with its own SDK and its own sampling driver — a heavyweight, Intel-specific
  third-party dependency), or ARM-specific tooling (WindowsPerf) that doesn't apply here, or
  Precise Event-Based Sampling (PEBS), an Intel hardware feature accessed through the same kind of
  specialized driver/SDK stack.
- **None of that is proportionate to what this buys for a personal tool.** Recommend *not*
  chasing real PMU cache-miss data at all, and instead doing what's basically free once the
  struct-layout work (already decided, §1–§3) exists: a **static heuristic proxy** — flag fields
  that straddle a 64-byte cache-line boundary, or large structs sitting in a hot loop — computed
  from data the pipeline is building anyway, no runtime dependency, no third-party SDK. This isn't
  real cache-miss telemetry, and the HUD should say so (label it "layout risk," not "cache
  misses"), but it captures most of the actual developer value (spotting a bad layout) without
  taking on VTune as a dependency.

### 9.4 Net read

Two of the three sub-features in §2.3 are more tractable than the original "parked, needs
debugger hooks" framing suggested — TTD's own Replay SDK is a real, current integration point for
time-travel debugging and, incidentally, for live memory-state queries too. The third
(cache-miss frequency) is the one piece that's genuinely disproportionate for what it costs versus
a nearly-free static approximation. None of this changes §3's original call to keep this parked
until struct-layout + CFG ship — it's a categorically different technology stack (live debugging,
not source parsing) and deserves its own future phase, not a detour from the current one — but
it's no longer a vague "needs runtime hooks" placeholder; there's now a concrete first move
(spike the TTD Replay SDK's actual API surface) whenever this phase starts.

## 10. Feasibility of §2's remaining items (excluding debugger/runtime-dependent ones)

Went through every sub-item in the vision doc's §2, applying the same test as §9: does it need
live process execution (excluded, same logic as §2.3), or is it reachable from the already-decided
static AST/CFG pipeline (§4–§8)? One judgment call made explicit rather than silently applied:
§2.7 (flame graph gutters, thread contention ribbons) isn't literally "a debugger," but both need
actual profiler/runtime trace data — the same "needs a running program, not just source" category
§2.3 was excluded for — so both are excluded here too, flagged rather than assumed.

**Feasible now, same technology and scale already decided** (single-buffer LibTooling parse,
no new subsystem):

- **§2.1 diagram-as-code** (class/inheritance/collaboration) — mostly already built (the
  Architecture canvas mockup); a more formal UML-notation treatment is a variation, not new work.
- **§2.1 smart-pointer/ownership graphs** — a type-based heuristic (a class holding a
  `unique_ptr<Foo>` member "owns" `Foo` by composition), not a runtime ownership tracker. Same
  `RecursiveASTVisitor` walk already being built for struct layout, different query.
- **§2.2 "X-ray" lens** (hover a template instantiation / `std::ranges` pipeline to see the
  resolved type) — Sema already computes the fully-resolved type during parsing; this is a query
  against data that already exists mid-parse, not a new analysis pass.
- **§2.4 "ghost layer"** — macro-expansion and `if constexpr` branch resolution are both easy
  (the preprocessor already tracks macro expansions; `Sema` already resolves which `constexpr`
  branch survives). Showing a *generic* template's body "unrolled" without an instantiation
  present is moderate work (would mean forcing on-demand instantiation via the same Sema machinery
  Clang already uses, not new machinery) — the two easy cases are worth doing well before
  attempting the harder one.
- **§2.4 concepts & constraints matrix** — Clang's own concept-checking diagnostics already
  compute exactly this (which specific requirement failed, and why) for a failed instantiation;
  extracting it is a formatting problem, not a new analysis capability.
- **§2.5 VTable / memory-layout tree** — `clang::MicrosoftVTableContext` (the MS-ABI vtable
  layout logic, since this is a Windows-only tool) lives in `clangAST` — the exact library already
  being linked for struct layout (§8). No new dependency.
- **§2.6 include minimizer** — turns out to already exist: `clang-include-cleaner.exe` ships in
  the same LLVM install already confirmed in §4.1's directory listing, doing exactly this (which
  includes are unused, which could be forward declarations). Worth reusing/studying rather than
  rebuilding, similar to how §4.5 leaned on `clang++.exe`'s own debug-dump flags.

**Feasible, but a different scale of analysis** — needs a whole-project pass over
`compile_commands.json` (multiple translation units), not the live single-buffer pipeline §4–§8
are built around. Real, buildable, just a bigger lift — v2+ scope, not blocking the current plan:

- **§2.1 namespace & include treemaps**
- **§2.6 "blast radius" explorer**

**Excluded, same reasoning as §2.3** (needs actual runtime/profiler execution data, not source
analysis — flagged explicitly since "flame graph" and "thread contention" don't sound
debugger-related on first read, but the underlying data requirement is the same category):

- **§2.7 flame graph gutters** (needs a Tracy/VTune/perf trace)
- **§2.7 thread contention ribbons** (needs runtime thread-contention events)

## 11. Memory ownership tracing — where an allocation goes, and whether it's freed correctly

Not in either source plan's own feature list, but asked for directly: given an allocation, trace
where it's passed, where it's used, and whether it's ultimately freed correctly — and if not, why
not. Checked whether this is genuinely new territory (like §9's runtime tracking) or whether it
fits the already-decided static pipeline — it's overwhelmingly the latter, and better-supported by
existing Clang machinery than almost anything else explored in this document.

### 11.1 This is static, path-sensitive analysis — not runtime tracking, and not a new dependency

The **Clang Static Analyzer** (the `-cc1 -analyze` engine already used for the §4.5 spike's CFG
dump) has two checkers that do exactly this, confirmed present via
`-cc1 -analyzer-checker-help`:

- **`cplusplus.NewDelete`** — "Check for double-free and use-after-free problems. Traces memory
  managed by new/delete."
- **`cplusplus.NewDeleteLeaks`** — "Check for memory leaks. Traces memory managed by new/delete."
- (`unix.Malloc` is the equivalent pair for `malloc`/`free`, for any C-style allocation.)

This is **symbolic execution over all possible paths through the CFG** — the same kind of
structure §6's `clang::CFG::buildCFG()` already builds, just walked path-sensitively with an
abstract allocation-state machine (allocated → escaped/passed-on → released → leaked/double-freed)
instead of rendered as ribbons. It runs on the current buffer alone, no running program, no
debugger, no TTD — it fits the exact same debounced single-buffer pipeline already decided in
§4–§8, not the different technology stack §9 needed. And the three libraries it needs
(`clangStaticAnalyzerCore`, `clangStaticAnalyzerCheckers`, `clangStaticAnalyzerFrontend`) are
already confirmed present in the same LLVM+Clang archive verified in §4.5/§8.2 — zero new
dependencies beyond what's already being linked.

### 11.2 Verified against a real example, not assumed

Wrote a small probe (`bluesky/spike/leak_probe.cpp`) with a deliberate conditional leak and a
deliberate double-free, and ran the actual checkers against it
(`clang++.exe -cc1 -analyze -analyzer-checker=cplusplus.NewDelete,cplusplus.NewDeleteLeaks
-analyzer-output=text leak_probe.cpp`). The real output is a **step-by-step path narrative**,
already exactly answering "where does it get passed, is it freed properly, if not why not" —
this isn't a designed feature yet, it's what Clang already prints today:

```
leak_probe.cpp:10:17: note: Calling 'makeWidget'
leak_probe.cpp:6:12:  note: Memory is allocated
leak_probe.cpp:10:17: note: Returned allocated memory
leak_probe.cpp:12:9:  note: Assuming 'ready' is false
leak_probe.cpp:12:5:  note: Taking false branch
leak_probe.cpp:15:1:  note: Potential leak of memory pointed to by 'w'
```

and, for the double-free case:

```
leak_probe.cpp:18:17: note: Memory is allocated
leak_probe.cpp:19:5:  note: Memory is released
leak_probe.cpp:20:5:  note: Attempt to free released memory
```

Each `note` already carries a source location — the whole feature is substantially a rendering
problem (turn this existing, ordered, located sequence into a connected on-canvas trace) rather
than a new analysis to design and build.

### 11.3 Real limits, stated plainly

- **This proves "there exists a path that leaks/double-frees," not "this specific run did."**
  That's arguably more useful for catching bugs (every possible path gets checked, not just the
  one you happened to hit while testing) — but it's a different claim than §9's TTD-based
  approach, which shows what actually happened on one recorded run. Worth surfacing both framings
  correctly rather than blurring "possible" and "actual."
- **Static path-sensitive analysis has real, inherent false positives and false negatives** —
  complex aliasing, opaque calls into code the analyzer can't see into, and deep call chains are
  known limitation categories for this class of tool, not something this project would fix by
  building on it. The UI should present findings as a strong, explained hint, not a proof.
- **Full accuracy on ownership that escapes into another translation unit** benefits from the
  same whole-project `compile_commands.json` pass flagged as v2+ scope in §10 for treemaps/blast-
  radius — within-file and within-call-chain tracing (inlining callees up to a bound, which the
  analyzer already does, as seen in the `makeWidget` inlining above) works today on a single
  buffer; cross-TU ownership chains are a real but deferrable enhancement.

### 11.4 Net read

This is one of the best-supported ideas explored in this document — Clang has already built
nearly the entire hard part (the allocation-state symbolic execution and the located path
narrative), it needs zero dependencies beyond what §8 already decided to link, and it fits the
existing single-buffer pipeline without needing §9's separate runtime-tracking phase. The
remaining work is genuinely a rendering problem: turn the ordered, source-located note sequence
above into a connected on-canvas trace.

## 12. Cross-file memory tracing — the v2+ scope from §11.3, actually tried

§11.3 flagged cross-TU ownership tracing as a real but deferrable gap. Rather than leave that as
a guess, tried it directly — Clang's static analyzer has a real, if still labeled experimental,
answer: **Cross Translation Unit (CTU) analysis**, and `clang-extdef-mapping.exe` (needed to build
its cross-file index) is already confirmed present in both the installed LLVM and the archive
verified in §4.5/§8.2.

### 12.1 Verified end to end, across two real files

Built a minimal split-file repro at `bluesky/spike/ctu/`: `widget.h` declares `Widget`,
`makeWidget()`, `release()`; `allocator.cpp` *defines* both (the `new`/`delete` live here);
`consumer.cpp` only *calls* them, in the same conditional-leak shape as §11.2's single-file probe.
Neither file alone contains enough information to know a leak is possible — `consumer.cpp` calling
an external `makeWidget()` with no visible body gives the analyzer nothing to track without CTU.

The real recipe, including two gotchas that cost real time and are worth recording so they don't
cost it again:

1. `clang-extdef-mapping.exe -p . allocator.cpp consumer.cpp` → a USR-to-file index
   (`externalDefMap.txt`, the exact default name `-analyzer-config-help` documents — matching it
   matters, a wrong name silently no-ops with no error).
2. **Gotcha 1**: pointing `-analyzer-config ctu-dir=.` at that index alone produces *zero* output
   and *zero* error — not a crash, just silence, functionally indistinguishable from "no bugs
   found." The missing piece is `invocations.yaml` (also a fixed default name): CTU's "on-demand"
   loading needs to know what compiler flags to parse the *other* file with, and without that
   mapping it silently declines to load anything.
3. **Gotcha 2** (the one actually worth remembering): `-analyzer-config` on `-cc1` wants each
   `key=value` as its **own** `-analyzer-config` flag — the comma-joined single-flag form the
   option's own `USAGE:` line shows as an alternative (`-analyzer-config OPT1=VAL,OPT2=VAL`) did
   not work in practice here; `-analyzer-config experimental-enable-naive-ctu-analysis=true
   -analyzer-config ctu-dir=. -analyzer-config display-ctu-progress=true` (repeated flag, not
   comma-joined) is what actually worked.
4. With both files in place: `display-ctu-progress=true` printed `CTU loaded AST file:
   .../allocator.cpp` — direct proof cross-file loading actually happened, not inferred from the
   final result alone.

### 12.2 The result: a diagnostic path that genuinely crosses a file boundary

```
consumer.cpp:9:1: warning: Potential leak of memory pointed to by 'w' [cplusplus.NewDeleteLeaks]
consumer.cpp:4:17:            note: Calling 'makeWidget'
allocator.cpp:4:12:            note: Memory is allocated          <- different file
consumer.cpp:4:17:            note: Returned allocated memory
consumer.cpp:6:9:              note: Assuming 'ready' is false
consumer.cpp:6:5:              note: Taking false branch
consumer.cpp:9:1:              note: Potential leak of memory pointed to by 'w'
```

The file path changes mid-trace, exactly at the "Memory is allocated" note — Clang's own
diagnostic already carries a full path per note, so a UI rendering this only has to notice the
file changed and render a cross-file jump, not compute one. Same conclusion as §11.4: this is
substantially a rendering problem on top of data Clang already produces, not a new analysis.

### 12.3 Honest limits, on top of §11.3's

- **The enabling flag's own name is `experimental-enable-naive-ctu-analysis`** — Clang's own
  description calls it "an experimental feature," the same caveat weight as §9's TTD Replay SDK.
  Not a reason to avoid it, but not to be presented to a user as a settled, permanent guarantee
  either.
- **Scales in a bounded way, not unboundedly**: `ctu-import-threshold`/`ctu-import-cpp-threshold`
  (default 24 / 8 translation units considered for import) exist specifically because naively
  following every cross-TU call in a large real project is a real cost — a tuning knob to revisit
  once this runs against an actual multi-file project, not a blocker now.
- **Still needs the whole project's compile flags known up front** (the `invocations.yaml`
  requirement) — for a real project this means deriving it from `compile_commands.json` (already
  the plan for §10's other "different scale" items), not a new data-collection problem, but a real
  piece of plumbing this needs before it works on anything beyond a hand-built repro.

### 12.4 Net read

The v2+ deferral in §11.3 was the right call to make at the time (untested), and it holds up now
that it's actually been tried: CTU works, needs no new dependency, and produces a genuinely
cross-file path narrative — but it also needs real plumbing (a project-wide extdef map and
invocation list, both derivable from `compile_commands.json`) that single-file struct-layout/CFG
work never had to build. Worth sequencing after the single-file memory trace from §11 ships, not
before it — same "prove the pipeline on the smaller slice first" logic §3 used to order
struct-layout before CFG originally.

## 13. UML-style ownership flow: class → method → branch, raw vs. refcounted

A further extension: instead of a linear trace, show the object's flow as it moves between
classes/methods — including branching into multiple simultaneous references, and flagging when
different holders use different ownership mechanisms (a raw pointer here, a `shared_ptr` there).

**Direct answer to "shouldn't this be traceable via the AST, keeping track of the various
bits" — yes, and to be precise about what that claim rests on**: this is not asking whether it's
*possible* (it clearly is, on the same engine §11/§12 already verified), it's asking *how much of
it is rendering existing output* (as §11/§12 turned out to be) versus *how much is new code against
already-linked APIs*. Worth being exact about that split rather than leaving it vague:

- **Which class/method currently holds the pointer, at each step** — already effectively proven.
  §11.2's leak trace already narrates "Calling 'makeWidget'" / "Returned allocated memory" by
  walking the same `MemRegion`/call-stack structure this would need; extending each step with
  "which class instance / which field" is reading further down a chain the analyzer already
  builds, not a new capability.
- **Ownership kind at each holder (raw `T*` vs. `unique_ptr<T>` vs. `shared_ptr<T>` vs.
  `weak_ptr<T>`)** — doesn't even need the Static Analyzer's symbolic execution. This is a plain
  AST/type question at each holder's declaration (a field, a parameter, a local) — the same kind
  of query already confirmed feasible for §10's smart-pointer ownership graphs. The cheapest,
  most-certain piece of this whole idea.
- **Detecting a branch into multiple simultaneous live references** — checked for an existing
  off-the-shelf checker that already does this (the way `cplusplus.NewDeleteLeaks` already did
  the work for §11): there isn't one. The closest hit, `alpha.cplusplus.SmartPtr` (an explicitly
  unstable, development-only checker for null-dereference through a smart pointer), confirms the
  analyzer's region/symbol tracking already has *some* smart-pointer awareness, but not this
  pattern specifically. **This is the one real "new code" piece**: the underlying data — which
  regions currently bind to a given symbolic value — already lives in the analyzer's
  `ProgramState`/`RegionStore` (part of `clangStaticAnalyzerCore`, already linked, no new
  dependency), and §11.2's own double-free trace is indirect proof the engine *does* recognize
  when two operations resolve to the same underlying allocation. What doesn't exist yet is a
  checker that walks that state and reports it as "N live references, here's each one and its
  ownership kind" — that's a checker/consumer this project would write against Clang's own public
  Static Analyzer APIs, not one to discover already shipped. Same category of work as any checker
  Clang itself ships, just not yet written.
- **The "mixed ownership is dangerous" warning** (a raw non-owning pointer coexisting with a
  `shared_ptr` that actually controls the lifetime) — not confirmed as an existing built-in check
  either. A real, valuable rule to build on the same infrastructure once the branch-detection
  piece above exists, not something to claim is already there.

**Net read**: everything here is buildable on exactly the stack already decided (§4–§8's in-process
Static Analyzer libraries, zero new dependencies) — the honest split is that the class/method flow
and the ownership-kind tagging are close to free (reading data/types the pipeline already touches),
while the branching/multi-reference visualization is real, original checker-writing work on top of
that same engine, not a rendering pass over something Clang already prints. Worth sequencing after
§11's linear trace ships — it's the natural next layer on the same foundation, not a detour.

## 14. Two more user-suggested ideas: what-if value tracing, symbolic loop stepping

Two further ideas, not in either source plan: (a) pin a variable to a specific value at some point
in the code, without running anything, and see the ripple — which branches get taken, what happens
downstream; (b) step through a loop's iterations symbolically, seeing how an index-dependent value
changes pass to pass. Checked whether these are real Static Analyzer capability or would need new
technology — same "verify before designing UI around a claim" discipline as everywhere else in this
document.

**(a) is the exact same engine as §11/§12/§13, just aimed by the user instead of the checker.** The
`ConstraintManager`/`ProgramState` machinery that already auto-explores both branches of `if
(ready)` to find §11's leak (`"Assuming 'ready' is false"`, `"Taking false branch"`) is symbolic
execution over an assumption — nothing stops the same machinery being pointed at a user-chosen
assumption instead of one the checker happened to explore while hunting for bugs. This needs no new
dependency, but does need real, new consumer code (a custom checker/`BugReporterVisitor` that seeds
one specific assumption and renders the resulting path) — same category as §13's fork-detection
piece, not a rendering pass over existing output the way §11/§12 were.

**(b) verified against a real probe, not assumed** — `bluesky/spike/loop_probe/loop_probe.cpp`:

```cpp
void fillBuffer() {
    int buffer[5];
    for (int i = 0; i <= 5; ++i) {   // off-by-one, i reaches 5
        buffer[i] = i * 2;
    }
}
```

`-analyzer-checker-help` confirms two real, real config options (both off by default):
`unroll-loops` ("Whether the analysis should try to unroll loops with known bounds") and
`widen-loops`. Running `clang++ -cc1 -analyze -analyzer-checker=core,alpha.security.ArrayBoundV2
-analyzer-config unroll-loops=true -analyzer-output=text` against the probe genuinely walks each
concrete iteration — the diagnostic path contains **six** distinct `"Loop condition is true.
Entering loop body"` notes (one per iteration, i=0..5) before the final note that correctly pins
the exact failing iteration: `"Access of 'buffer' at index 5, while it holds only 5 'int'
elements"`. This is real, internal per-iteration symbolic state, not a guess.

**Real gap, checked in both plain-text and HTML analyzer output**: the default diagnostic doesn't
print the concrete/symbolic *value* at each iteration — every "Entering loop body" note is
identical text, differentiated only by its position in the path, not by "i=0" / "i=1" / etc. (the
HTML report's `PathIndex` counter is purely positional too). So the per-iteration state clearly
exists in `ProgramState` internally (the final note proves it — it knows the index was exactly 5),
but surfacing it as a rendered "i=N, value=X" trace needs new consumer code querying
`ProgramState`/`SVal` at each unrolled loop-body-entry program point. Same category of gap as (a) —
real and buildable on the already-linked engine, but not free the way §11/§12's leak/CTU traces
were.

**Mockups added** to the same published artifact (`bluesky/mockups/artifact.html`) — "What-if
tracer" (reuses §11's `leak_probe.cpp`/`processConditional`, a real `ready = false/true` toggle
switching between the already-shown auto-found leak path and the new user-pinned no-leak path) and
"Loop scrubber" (reuses the `branchyLoop` probe already used in the Editor view/Memory HUD tabs,
static snapshot at iteration 6/9, deliberately styled like the Memory HUD's TTD scrubber to make the
feasibility contrast obvious in the caption: this one needs no recorded run, no debugger, ever).
