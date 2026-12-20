# Source storage and IDE caching — C++ (cpp_codetools) and bob

*Drafted 2026-12-19. Companion to `claude/feature-roadmap.md`.*

## Conclusion (both languages)

- **Plain text stays the source of truth.** Git, diff, review, grep, compilers and outside tools all depend on it. Projectional editors (JetBrains MPS) and code databases (Unison) buy structure by giving that up.
- **The IDE shouldn't work from text alone.** Keep derived, structured caches next to the text. They're disposable (delete and rebuild at any time), keyed by content hashes, and only the tools read them.
- Lesson from Unison: what makes it fast is that the compile cache is a first-class, content-addressed part of the codebase, not hidden IDE state that drifts out of sync. The database isn't the important part. We can get most of the benefit with sidecar caches over text.

### Why a C++ file can't be stored as a tree
A C++ file has no single syntax tree. What a header means depends on the compile command, the `#define`s in effect and what was included before it. Text is the only form that holds every configuration. So for C++ the question is only about caching, never about storage format.

---

## Part 1 — C++ (cpp_codetools)

Fits into the existing roadmap decisions (own index format, two-tier index, shards keyed by content + compile command, LLVM as the benchmark).

### C1. Persist preambles to disk *(highest value; roadmap feature 1)*
- Save `PrecompiledPreamble` output to disk, not just memory, keyed by hash of (preamble text + compile command + hashes of the headers it includes + LLVM version).
- Restarts and reopened files then reuse them. Reference point: an LLVM 2023 talk reported preamble caching cut opening a 2M-line file from 120+ s to ~3 s, and median document open time by more than 3x.
- Build the dynamic index for a preamble asynchronously, off the critical path (clangd made this change in 2023, after it was found to be a large share of first-diagnostic latency).

### C2. Take index data from the real build when it exists
- Apple's index-while-building: Clang's `-index-store-path` writes index records during a normal compile, so nothing is parsed a second time just to index it.
- **Verify** whether this is in upstream LLVM 23.1.2. Much of it lived in Apple's llvm-project fork.
- Design: index shards can be filled from build output when it exists, with our own background parse as the fallback. A build-based record only counts as valid if its compile command hash matches the shard key.

### C3. Prebuilt / shared index shards
- CI builds shards for the benchmark tree (LLVM) and the IDE downloads them, then re-indexes only files whose content hash changed.
- Precedent: in Jan 2026 clangd-indexer gained a `--format=background` mode that writes per-file shards offline. Chromium uses a remote index for the same reason.
- Shard format must not depend on the machine: no absolute paths inside shards, or paths rewritten relative to a project root.

### C4. C++20 modules where a project has them
- A compiled module interface file (BMI) is a structured, lazily loaded form of the code that the compiler already produces. Reuse BMIs from the build when the compile flags match.
- Don't index the preamble eagerly: forcing every module to load wipes out the gain (reported >10x speedup with lazy loading vs ~20% with eager loading).
- Stays tied to roadmap feature 19; defer until a target codebase uses modules.

### C5. Finer-grained hashing
- Today: FNV-1a over compile args + whole-file content (`projectindex.cpp`).
- Add: a hash per top-level declaration over its token stream, ignoring whitespace and comments. Edits to comments or to one function body then don't invalidate symbols in the rest of the file. Watch macro expansions: hash the tokens as written, but invalidate if a macro definition the declaration uses changes.

### C6. Optional: SCIP export
- Our internal index format doesn't change (decided). Offer a SCIP (Protobuf) export for code-search tools. `scip-clang` exists as a reference.

### C++ cache layout (proposal)
```
<project>/.cppcodetools/
  preamble/<hash>.pch        C1
  index/shards/<hash>.idx    existing per-TU shards (+ C2 imports, C3 downloads)
  index/headers/<hash>.idx   headers indexed once, deduplicated
  meta.json                  LLVM version, format version, project root
```
Everything here is disposable. A format or LLVM version mismatch throws away the whole directory, never parts of it.

---

## Part 2 — bob (github.com/jimcrafton/bob)

### Already in place (from docs/design.md §8, §11.4–11.5a; docs/tooling.md; docs/grammar.md)
- No preprocessor. Pascal-style units with `interface {}` / `implementation {}`. `import` loads a module; `use` only shortens names.
- `bobSyntax` (no LLVM): lossless (`reconstructSource` reproduces the file byte for byte), never gives up (`Error` nodes), byte ranges, parent links, stable diagnostic codes, fix-its.
- `bobSemantic` (no LLVM) plus `query.h` (`Session`), the single query API the Python bindings use.
- `.bobi` text interfaces: every inferred type written out, escape summaries, a fingerprint of the interface itself and of every interface it was compiled against. Implementation-only edits don't change the fingerprint.
- Compile-time code is sandboxed; `compiler readFile:` is recorded as a build dependency. Type-returning compile-time messages are cached per argument set.

**Storage decision: keep `.bob` and `.bobi` as text.** The fingerprinted `.bobi` files are already a module-level version of Unison's hashing, and git can handle them. No database.

### B1. Per-declaration incremental analysis *(start here)*
- Problem: `Session` analyzes a whole unit, and a unit is a file, so every keystroke re-analyzes the whole module.
- Re-parse only top-level items whose token range changed (items begin with recognizable words: `class`, `record`, `enum`, `type`, `msg`, `namespace`, `extends`, `@[constant]`).
- Hash each item, record which items each one depends on, and re-check only what depends on items whose hash changed. Model: salsa / rust-analyzer.
- Do this before a language server gets built on the current `Session` API.

### B2. Stable declaration keys
- **Check:** are arena node ids (`arena->byId`) numbered sequentially per parse? If so, they renumber after every edit.
- Add a stable key for each declaration: qualified name + selector (e.g. `io.net.Socket>>connect:port:`; setters `count:=`; extensions keyed by extended type + selector). Use it for the index, the caches and rename. Keep arena ids for lookups within one parse.

### B3. Per-declaration fingerprints in `.bobi`
- Today any interface change invalidates every importer.
- Write one hash per exported declaration in the `.bobi`, and record in each importer which of those it actually used. An importer re-checks only when a declaration it used changes.
- The existing whole-interface fingerprint stays for the link-time consistency check ("compiled against a different interface").
- Includes inferred facts that are already exported: escape summaries, inferred failures, `noalloc`. A change to any of them changes that declaration's hash.

### B4. Cache compile-time execution results
- Analysis is interleaved with the ORC JIT: fine for `bobc`, too slow for every keystroke.
- Disk cache key: hash of (the `@[compiletime]` code and everything it depends on + arguments + contents of files read through `compiler readFile:` + target + compiler version).
- IDE: show the last results (marked as possibly out of date) while a new run happens in the background, the same layered-async approach as C++ roadmap feature 1.

### B5. Conditional compilation stays in the syntax tree
- `--profile=freestanding|uefi` already changes what's valid (e.g. `Platform`). When in-source conditional code is added, make it attributes on declarations that the analyzer understands, never text removed before parsing.
- Then one tree covers every profile, and the IDE can show and check all profiles. This avoids C++'s "which compile command applies?" problem by design.

### B6. Canonical formatter
- Extend `--lint=fix` into a full gofmt-style formatter, so every tree prints to exactly one text form.
- Makes hash-based caching reliable and keeps formatting-only commits from invalidating anything. Ship it with `bobc` and run it in CI.

### bob cache layout (proposal)
```
<project>/.bob/cache/
  <module>.<srcHash>.sem      analyzed semantic model (binary, mmap-able)
  <module>.<srcHash>.decls    per-declaration hashes + dependency edges (B1–B3)
  ct/<hash>.val               compile-time results (B4)
  meta.json                   compiler version, format version
```
Keyed by source hash + imported fingerprints + compiler version. Disposable.

### Suggested order
B1 + B2 → B3 → B4 → B6 → B5 (when conditional compilation is designed).

---

## What carries over between the two
The editor core (piece table, incremental lexer, `HighlightCache`, async semantic layer with version stamps) is the same for both. For bob the Clang-specific parts (preambles, compile-command inference, header deduplication) simply don't exist, and the language server can be a thin layer over `bobSemantic`'s query engine.

## Sources
- Martin Fowler, *ProjectionalEditing* — martinfowler.com/bliki/ProjectionalEditing.html
- LWN, Unison overview; unison-lang.org/docs/the-big-idea; github.com/unisonweb/unison
- LLVM Dev Meeting 2023, "Improving clangd document open time with preamble caching"; clangd review D148088
- "Adding Index-While-Building support to Clang" (Apple, 2017); Lorenz & Hawes, LLVM Dev Meeting 2017
- cfe-commits, clangd-indexer background format, PR #175209 (Jan 2026)
- Sourcegraph, "SCIP – a better code indexing format than LSIF"; github.com/scip-code/scip
- jimcrafton/bob: docs/design.md, docs/tooling.md, docs/grammar.md
