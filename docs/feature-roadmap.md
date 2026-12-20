# cpp_codetools — Feature Roadmap

*Drafted 2026-12-17. Companion to the syntax-highlighting design plan.*

## Thesis

Most C++ IDEs already run on Clang. Developers' frustration is less about missing features and more about tools that are **slow, opaque, and noisy**: typing lag, re-indexing, squiggles with no explanation, unreadable template errors, invisible macros. cpp_codetools should win on **responsiveness and transparency**, using clang libtooling directly for all language analysis.

## Pain points we are targeting

**Ecosystem-level (from the isocpp.org annual surveys, 2023–2026):**
- Third-party library management (top complaint, ~47% "major pain point" in 2023)
- Build times (~43%)
- CMake/project setup and dev-environment setup
- Memory/lifetime safety, dangling references, "wrong defaults"
- Migrating code to newer standards

**IDE-level (recurring across CLion, Qt Creator, VS Code, Eclipse CDT reports):**
- Keystroke lag and long/recurring indexing, worst in template-heavy code
- Missing diagnostics (clangd suppresses some template-in-header diagnostics for performance)
- False errors from wrong include paths/flags, with no way to see what the tool assumed
- Template error walls; opaque macro expansions
- High index memory usage

## Features

### 1. Never block a keystroke; layer semantics asynchronously
- Lexical highlighting stays on the existing incremental CRTP lexer + `HighlightCache` (instant, synchronous).
- libtooling parse runs on a background worker; semantic tokens overlay lexical ones when ready, keyed by document version so stale results are discarded.
- Use Clang `PrecompiledPreamble` for the `#include` prefix so reparses only process the file body.
- **Resolves an open question:** rich semantic token kinds live in this async layer, not in `HighlightKind`.

### 2. Transparency: "Why is this red?"
- Per-file panel showing the exact compile command, include paths, defines, and standard in effect.
- Headers/files without a compile_commands.json entry get a command via `tooling::inferMissingCompileCommands`, clearly labelled *inferred* along with its source file.
- One-click copy of the command to reproduce on the command line.

### 3. Readable diagnostics
- Custom `DiagnosticConsumer` captures diagnostics + notes as a tree, not flat text.
- Root cause first; instantiation stacks folded by default.
- Template type mismatches rendered as a tree diff (à la `-fdiagnostics-show-template-tree`).
- C++20 concepts: highlight the specific unsatisfied constraint.

### 4. See through macros and templates
- `PPCallbacks::MacroExpands` → inline "peek expansion" for any macro use.
- Template instantiation explorer: list instantiations actually present in the TU.
- Inline hints for `auto`/deduced types and CTAD results.

### 5. Build-time insight
- Include graph via `PPCallbacks::InclusionDirective`; per-header cost heatmap (transitive lines/time).
- Import and visualize `-ftime-trace` output.
- Include cleanup via the `clang-include-cleaner` library (unused / missing includes).

### 6. Safety by default
- Enable `-Wdangling`, `lifetimebound`-related warnings and selected clang-tidy `bugprone-*` checks out of the box.
- On-demand Clang Static Analyzer for the current function, with path visualization ending at the point the value dies.

### 7. Safe modernization and refactoring
- clang-tidy `modernize-*` fixes and libtooling `Replacements`/Transformer refactors.
- Every change shown as a diff preview before applying; undoable as a single edit in the piece table.

### 8. Predictable index
- Persistent index sharded per translation unit; incremental updates on change only.
- Hard memory cap with visible status ("indexing N of M TUs") — never silent background churn.

## Additional features

### Navigation and understanding

#### 9. Call and type hierarchies
- Incoming/outgoing call trees; full virtual override chain (what overrides this, what this overrides).
- Built mostly on the existing index plus libclang cursor references.

#### 10. Typed find-references
- Tag every reference as read, write, call, or address-taken; filter by kind ("where is this field written?").

#### 11. Structural search
- Query panel backed by Clang AST matchers (the clang-query engine), e.g. "every `std::string` passed by value", "every `lock()` without a matching `unlock()` in scope".
- Saved queries per project; results as a navigable list.

### Compiler-only insight

#### 12. Class layout view
- Size, alignment, per-field offset, padding holes, vtable pointer, from `ASTRecordLayout`.
- One-click "reorder fields to minimize padding" (as a previewed refactor, feature 7).

#### 13. Code-bloat view
- Use `analysis/coffobj.cpp` to read object-file symbols and map them back to the templates/inline functions that produced them.
- Rank by emitted code size. Complements the header-cost heatmap (feature 5): compile cost vs. binary size.

#### 14. Constant evaluation on hover
- Show values of `constexpr` variables, `sizeof`/`alignof`, and `static_assert` pass/fail via Clang's expression evaluator, without building.

#### 15. Build-configuration switcher
- Gray out inactive `#if` regions for the selected configuration.
- Switch between configurations (Debug/Release, Windows/macOS, etc.) to see what each one compiles; re-highlight and re-diagnose accordingly.
- Important for the cross-platform (Win32 / macOS / Linux) work.

### Editing

#### 16. Declaration/definition sync
- Changing a signature in a header updates the `.cpp` definition and callers (previewed).
- "Generate missing definitions" for a class.
- Builds on the existing `codegen/*` insertion tools (`methodinsertion.cpp` etc.).

#### 17. Unified build + live diagnostics
- Parse MSVC and Clang build output into the same problem list as live diagnostics.
- Mark errors found only by the real build (and vice versa) — that gap reveals false squiggles and wrong compile commands (ties into feature 2).

### Later / research

#### 18. Overload resolution explainer
- "Why was this overload chosen?" — candidate list with the reason each lost.
- Hard: Sema exposes the candidate set mainly on failure; needs investigation.

#### 19. C++20 modules
- LLVM 23 supports them; defer until a target codebase needs them.

## Out of scope (for now)
- **Package/library management** — a build-system/ecosystem problem. At most, show which dependency a header came from.
- Debugger integration — separate track.

## Risks and notes
- Building directly on libtooling means owning what clangd already solves: TU scheduling, preamble invalidation, cancellation, memory. **Study clangd's `TUScheduler` and preamble code before designing ours** (see Decisions: reference, not dependency).
- Async results must be version-stamped against the piece table to avoid painting stale tokens.
- Header files without a primary TU are the hardest case for both features 1 and 2.
- Caching strategy (persisted preambles, build-produced index data, prebuilt shards, per-declaration hashing) is in `claude/storage-and-caching.md`, Part 1.

## Proposed sequencing

| Phase | Features | Why first |
|---|---|---|
| 1 | Async semantic layer + preamble (1), compile-command transparency (2) | Builds directly on the existing editor core; fixes the most-felt complaints |
| 2 | Diagnostics (3), macro/template visibility (4) | Clearest differentiation from existing IDEs |
| 3 | Build-time insight (5), safety defaults (6) | High value, needs include graph + stable parsing |
| 4 | Refactoring (7), persistent index (8) | Needs cross-TU infrastructure |
| — | **Quick wins, can slot in early:** class layout (12), build-configuration switcher (15), structural search (11) | Cheap and/or highly distinctive; mostly independent of the phases above |
| 5 | Hierarchies (9), typed references (10), constant eval (14), decl/def sync (16), unified diagnostics (17), code-bloat view (13) | Builds on index, codegen and diagnostics work from phases 1–4 |
| 6 | Overload explainer (18), modules (19) | Research / demand-driven |

## Decisions

### Index format: our own
- Keep the existing index in `src/projectindex.cpp` (libclang-based, keyed by an FNV-1a hash of compile arguments plus file content). It already matches the "re-index only what changed" requirement below; extend it rather than replace it.
- No clangd index compatibility needed.

### Scale target: professional codebases
- **Primary benchmark: LLVM/Clang itself** (thousands of TUs, millions of lines, heavy templates, generated `.inc` files, ships compile_commands.json). It must feel fast here.
- **Stretch benchmark: Chromium-class** (tens of thousands of TUs) — usable, even if the initial index takes a long time.
- Design consequences:
  - Two-tier index: a small in-memory *dynamic* index for open/recently edited files, and a large on-disk *background* index sharded per TU, loaded lazily or memory-mapped.
  - Shards keyed by a hash of file content + compile command, so only changed TUs are re-indexed and restarts are cheap.
  - Headers are indexed once (deduplicated across TUs), not once per includer.
  - Background indexing runs at low priority with a worker cap and must never compete with the active file's parse.
  - Keep Release builds plus a recorded benchmark (time to first semantic highlight, reparse latency, index RAM) on LLVM in CI.

### Clang integration: keep the existing libclang + libtooling split, clangd as reference only
What the repo does today:
- **libclang (C API)** — `parser.cpp`, `projectindex.cpp`, `compileflags.cpp` (compilation database), `delegatebindings.cpp`. Keep it here; it works and its C ABI is stable.
- **libtooling / Clang C++ APIs** — `analysis/macroanalysis.cpp`, `analysis/templateanalysis.cpp` (`CompilerInstance`, `FrontendAction`, `PPCallbacks`) and the `codegen/*` insertion tools.

Rule going forward: **use libclang where it is enough; use libtooling where libclang can't reach.** libtooling is needed for:
- `PrecompiledPreamble` (fast reparse, feature 1)
- diagnostic notes as a tree (feature 3)
- preprocessor callbacks (features 4 and 5, already in use)
- rewriting via `tooling::Replacements` / Transformer (feature 7)
- linking clang-tidy, include-cleaner and the Static Analyzer as libraries

Don't migrate working libclang code to libtooling unless a feature actually needs it.
- **clangd: do not link it as a dependency.** Its internals are not a supported library API and change each release. Instead:
  - Treat clangd's `TUScheduler`, preamble handling, and background index as the reference design.
  - Small pieces may be adapted directly; the license (Apache 2.0 with LLVM exception) allows this with the notice kept.
- **Libraries we do link** (they are designed as libraries): `clangTidy` + chosen check modules, `clang-include-cleaner`, `clangFormat`, the Static Analyzer.
- **Pinned version: LLVM 23.1.2** (from-source LLVM + Clang + clang-tools-extra build, `/MD`, as configured via `CPPCODETOOLS_LLVM_ROOT` in `CMakeLists.txt`). One LLVM version for the whole project; upgrade deliberately, since the C++ API breaks between releases. Keep Clang C++ calls behind a thin internal layer so upgrades touch one place.

### Default diagnostics and clang-tidy
- **If the project has a `.clang-tidy` file, it wins.** Defaults apply only when none exists.
- On-the-fly default set (fast, high signal):
  - `bugprone-*`, minus noisy ones such as `bugprone-easily-swappable-parameters`
  - `performance-*`
  - selected `modernize-*`: `use-override`, `use-nullptr`, `use-emplace`, `loop-convert`
  - `misc-include-cleaner` (via the include-cleaner library)
  - compiler warnings: `-Wall -Wextra` plus `-Wdangling` family
- **Off by default** (style or too noisy): `readability-*` naming/magic-number checks, `modernize-use-trailing-return-type`, most `cppcoreguidelines-*`, and vendor style sets (`google-*`, `llvm-*`, `fuchsia-*`).
- **Never on-the-fly:** Static Analyzer (`clang-analyzer-*`) — on demand per function/file only.
- Time-budget tidy per file and skip known-slow checks during typing, running them on save instead (clangd has a similar fast-check filter worth borrowing).

## Existing pieces to build on
- Macro analysis (`analysis/macroanalysis.cpp`) and template analysis (`analysis/templateanalysis.cpp`) → starting points for feature 4.
- Include analysis (`includeanalysis.cpp`) → starting point for the include graph / cost heatmap in feature 5.
- Project index (`projectindex.cpp`) → basis for feature 8.

## Open questions
- None outstanding from the initial roadmap. Next step: measure the existing index and parser against the LLVM benchmark to see where they stand.
