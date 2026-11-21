# C++ code generation — design sketch

Written 2026-09-27, at the user's request, prompted by CCE-06 ("code editor complete enough to
attach Designer delegates to") gating DE-01 ("wire a control event to a C++ handler from the
Designer"). Scoped deliberately wider than just delegate wiring - the user's own framing: "we need
C++ code generation anyways for all sorts of uses." Delegate wiring is the first concrete consumer,
not the whole point.

Nothing here is committed to - it's the plan to react to, same framing `designer-plan.md` itself
uses, not a spec to implement blindly.

**Research incorporated**: the user had already independently researched this (an AI-assisted
design conversation, `c++ code gen.docx` at the repo root) before this doc's first draft even
mentioned LibTooling by name - its findings are folded directly into the sections below (marked
where relevant) rather than kept as a separate document, since they answer several questions this
doc originally left open. Read `c++ code gen.docx` itself for the full worked examples
(`MethodBuilder`/`ClassBuilder`/`ConnectionFactoryMethodBuilder`) if the summaries here aren't
enough detail to work from directly.

## Backend decision (resolved 2026-09-27): Clang LibTooling, in-process - not libclang, not a server

This also resolves CCE-18 ("decide libtooling / clangd for the deeper features"), left open since
it was first written. Two alternatives were on the table and both are now explicitly rejected:

- **A separate analysis server process** (clangd's own architecture - a long-running process
  talking JSON-RPC/LSP, the editor reading/sending data back and forth) - rejected by the user as
  more moving parts than it's worth for a personal tool ("that... sounds annoying").
- **Staying on libclang's stable C ABI alone** - not viable for generation at all (see below), and
  the user's own reasoning extends past just codegen: the more advanced features wanted eventually
  (real semantic analysis, matchers, whatever `bluesky.md`'s own struct-layout/CFG work needs)
  aren't possible through libclang's deliberately narrow C ABI either.

Decision: link Clang's **LibTooling** (`clang::tooling::*`, `clang::Rewriter`,
`clang::tooling::Replacements`/`AtomicChange`) directly, in-process, the same way clang-tidy's own
fixits and clang-rename work under the hood - real C++ libraries (`clangTooling`, `clangRewrite`,
`clangAST`, `clangBasic`, `clangFrontend`, `clangLex`, `clangSema`, ...), not the small, ABI-stable
`libclang.dll` this project has used exclusively so far.

**This is a real, proven-viable path on this machine already** - see
[[reference_scratch_lang_llvm_linking]]: `D:\code\scratch-lang` already links LLVM's own C++
libraries directly (JIT backend), from a from-source LLVM build at
`D:\code\llvm-project-llvmorg-19.1.6`, confirmed built `/MD` (matching a normal CMake/VS project's
own default CRT - the official prebuilt LLVM/Clang binaries are `/MT` and would CRT-mismatch this
project's own build, so reusing this from-source recipe rather than a prebuilt archive matters).

**Concrete, unstarted prerequisite, checked live 2026-09-27**: that tree's own
`built/LLVM/include` currently has only `llvm`/`llvm-c` - **no `clang` at all yet** (confirmed by
listing it directly), and the install path the earlier reference recorded
(`C:\Program Files (x86)\LLVM`) doesn't currently exist either. Getting Clang's Tooling/AST/Rewrite
libraries needs reconfiguring that same tree with `-DLLVM_ENABLE_PROJECTS=clang;clang-tools-extra`
(the latter also pulls in clangd's own `clangDaemon.lib`/`clangdMain.lib`, free, if that's ever
wanted for something else) and rebuilding - same generator/target-scoping, no new CRT flag needed.
A full LLVM+Clang build is a real, non-trivial time cost (easily 30-90+ minutes even scoped to one
target architecture) - worth doing deliberately, not as a surprise side effect of some other task.

Once that exists, `cpp_codetools`'s own build gains a real new question: should the LibTooling-
based generation work live in the *existing* `cpptools` library (which would then force every
consumer - the outline, diagnostics, Rename, occurrence highlighting, all of which are perfectly
happy with libclang alone today - to also link the much heavier Clang/LLVM C++ libraries), or as a
**separate new library** (`cpptools` stays libclang-only and light; something like a new
`cpptools_codegen` target depends on both `cpptools` and the new Clang C++ libs)? Leaning toward
separate - matches this repo's own existing "small, focused library" convention (CLAUDE.md's own
description of `cpptools` itself), and means the day-to-day editing path (which most people/uses
will exercise far more often than code generation) never pays for a dependency it doesn't need.

## Why this is a new category of work, not an extension of what exists

Every real `cpptools` capability built so far - the outline, diagnostics squiggles, Rename
(CCE-19), symbol-occurrence highlighting (CCE-26) - is **read-only**: parse (or reparse) a
translation unit via libclang, then report or replace text at byte ranges libclang's own AST
already located for you. Even Rename, which *edits* the buffer, only ever replaces existing spans
libclang pointed at (`Session::findOccurrences()`) - it never invents new syntax or decides where
something that doesn't exist yet should go.

Generating a method that doesn't exist - synthesizing a signature, choosing where in a class it
belongs, inserting a wiring call - is genuinely different. **libclang's own stable C ABI has no
write API at all** (`clang-c/Index.h` is read-only) - which is exactly why the backend decision
above matters: LibTooling's `Rewriter`/`Replacements` genuinely can do AST-aware, formatting-
correct source rewriting, unlike libclang. Even so, this project's own generation logic still needs
to *choose* where new code goes - LibTooling gives a much better rewriting primitive, not a
mind-reader for "where should this method live." Practically, this still means: use the AST to find
*positions* (now via LibTooling's richer traversal, not just libclang's cursor walk), then apply
the edit - either through `HistoryTextModel` if the target file happens to be open in a live buffer
already, or through LibTooling's own `Rewriter`/`Replacements` if it isn't (see the multi-file
section below).

## What already exists to build on

- **Byte↔UTF-16 offset mapping** (`wideToUtf8`/`utf8ToWideOffsets`, used by `renameOccurrencesAt`/
  `symbolOccurrencesAt`, `CppEditor.cpp`) - libclang always speaks UTF-8 byte offsets; this DLL's
  own text APIs are always UTF-16 (`std::wstring`). Any generated-code insertion needs the same
  translation before touching `HistoryTextModel`.
- **One-undo-step multi-edit pattern** - Rename's `renameCurrent()` (`FindReplaceController.cpp`)
  already does "several edits, one undo step" via `HistoryTextModel::beginGroup()`/`endGroup()`.
  Inserting a declaration *and* a definition *and* a wiring call in one generation action is the
  same shape.
- **`cpptools::Session`** (`parser.h`) already keeps a live, incrementally-reparsed translation
  unit per open file (`update()`/`findOccurrences()`) - the natural place to add new AST *query*
  methods this needs (see the concrete gap below), not a new parallel parsing path.
- **Reflection already knows the exact signature a handler needs.** `newui::Delegate<SenderT,
  Args...>`'s template arguments are exactly the C++ signature a connected handler must have, and
  the reflection system already exposes a `Class`'s registered delegates with their type info
  (`designer-plan.md`'s Foundation section, §2) - this is the source of truth for what to
  *generate*, not something to guess or hand-configure per event.
- **`Delegate::add(descriptor, instance, &Class::method)` connections already round-trip** through
  `Bundle::writeFrame()`'s "delegates" block (`describedListeners()`) - the `.newui` file already
  has a place to record "this event is wired to this method name." The gap is entirely on the
  *C++ source* side: nothing generates the method, or the `.add()` call that would make that
  descriptor true.
- **GotoLine (CCE-02) already exists** - DE-02 ("double-click a delegate row to jump to code") is
  mostly just "resolve a method name to a location, then GotoLine" once generation exists;
  `designer-plan.md` §4.2 already describes the *jump* mechanism as a `ComponentEditor::edit()`
  override, the same pattern already used elsewhere (double-click a control's default property).

## A concrete gap, found by reading the current code, not guessed

`cpptools::Symbol` (`include/cpptools/symbol.h`) carries only a single `SourceLocation location` -
the *declaration's start point* (e.g. where `class Foo` begins). It does **not** carry the class
body's full extent, so there is currently no way to answer "where is this class's closing brace,
so a new method can be inserted just before it." This is the first real new `cpptools`-level API
this work needs - either:

- extend `Symbol` with an `extent` (`SourceRange{start, end}`, both `SourceLocation`s, mirroring
  how `Occurrence` already pairs `{offset, length}` for Rename), populated from libclang's own
  `clang_getCursorExtent()`; or
- a narrower, purpose-built query, e.g. `Session::classBodyRange(offsetOrName) -> SourceRange`,
  if a general `extent` on every `Symbol` turns out to be more than the outline itself needs.

Leaning toward the general `extent` field - `bluesky.md`'s own struct-layout/CFG work (a separate,
already-planned thread) will want real extents for other symbols too (a function's body range for
CFG extraction, in particular), so this isn't a special case worth inventing twice.

## Two separate concerns: finding WHERE, building WHAT

Research the user did separately (a real AI-assisted design conversation, folded in here 2026-09-27
- see "Research incorporated" below) confirms and sharpens the split this doc already assumed:
generation is genuinely two independent problems, not one.

### 1. Finding where - AST Matchers, not hand-rolled cursor walking

Locate insertion points with **`clang::ast_matchers::MatchFinder`** and declarative matchers
(`cxxRecordDecl(hasName(...))` for a class, `functionDecl(...)` for a function) - not a hand-rolled
walk over `clang::CXXRecordDecl`'s children. **`clang-query`** is the interactive tool for building
and verifying a matcher expression before writing any C++ matcher code against it - use it first,
not as an afterthought. Once matched, `CXXRecordDecl::getBraceRange()` gives the exact
`SourceLocation`s for the opening/closing braces - directly answers this doc's own
`classInsertionPoint()` sketch below without needing a new `cpptools::Symbol::extent` field at all
for *this* purpose (extent on `Symbol` may still be worth it for `bluesky.md`'s own CFG work
separately - that's a different consumer with a different need).

```cpp
// Sketch only - naming/shape not settled. A new library, not cpptools itself (see the backend
// decision above on why) - built on LibTooling's ASTMatchers/Rewriter, not cpptools::Session.
namespace cpptools_codegen {

    // Where a new member could be inserted into an existing class - the *position*, not the text;
    // callers still own deciding what text to put there and actually applying it (via
    // HistoryTextModel if the file is open in a live buffer, via LibTooling's own Rewriter/
    // Replacements directly against disk otherwise - see the multi-file section below).
    struct ClassInsertionPoint {
        std::size_t offset = 0;      // byte offset, just before the closing brace
        std::string accessSpecifier; // "public"/"private"/"protected" already in effect there
    };

    // Runs a cxxRecordDecl(hasName(classOrStructName)) matcher and reports where a new member
    // could go - by default, just inside the closing brace (CXXRecordDecl::getBraceRange().getEnd()),
    // keeping whatever access section is already in effect there (so a run of handler methods
    // added over time lands together, not scattered by access specifier).
    std::optional<ClassInsertionPoint> classInsertionPoint(const std::string& classOrStructName) const;
}
```

### 2. Building the text - a Fluent Builder (decided, not just proposed)

**LibTooling has no semantic C++ generator API at all** - confirmed directly, not assumed: it
"treats generation as a source-level text manipulation problem rather than a structural building
problem." Manually constructing real AST nodes (`clang::ASTContext`/`CXXRecordDecl::Create`) to
generate code *is* technically possible but explicitly discouraged by the LLVM team itself - high
complexity (manual arena allocation, template instantiation, source-location bookkeeping) and a
fragile, frequently-changing internal API across LLVM versions. So generation is unavoidably a text
problem - the real design question is only *how disciplined* that text-building is.

Two real patterns exist; **the user already chose the first one** ("option 1"):

- **A Fluent Builder / semantic domain model** (`MethodBuilder`, `ClassBuilder`, `Argument` value
  types) - a small in-process C++ object model that mirrors C++'s own grammar (a class contains
  methods and fields; a method has template params, arguments, cv/ref-qualifiers, a body) and
  enforces the language's own rigid modifier ordering (`template <...>` → `static`/`virtual` →
  return type → name → `(args)` → `const`/`noexcept`/`override` → body) as the single source of
  truth in one `toString()`, rather than scattered string concatenation across the matcher-handler
  code that discovers what to generate. **Chosen** over the alternative (below) specifically
  because the generation rules here are expected to be "highly dynamic ... depend[ing] on complex
  combinations of types ... discover[ed] step-by-step in the Clang AST" (delegate signatures being
  exactly that - see the worked `ConnectionFactoryMethodBuilder` example below).
- *(Not chosen)* An external template engine (Inja - a single-header Jinja2-for-C++ - or Mustache),
  mapping AST-discovered metadata into a JSON/dict and rendering a `.tmpl` text file. Better suited
  to generation that should be editable without recompiling the tool; rejected here in favor of the
  Fluent Builder's stronger structural guarantees for this project's actual first use case.

**A worked proof already exists against this exact codebase's own signature** - the research
session fed it `newui::Delegate<SenderT,Args...>::add(std::string descriptor, T* instance,
SyncReturn (T::*method)(SenderRefT, Args...))` (the template-args + pointer-to-member-function +
parameter-pack-heavy connection method `FindReplaceController`/`CppEditor` already call constantly)
and produced a working `ConnectionFactoryMethodBuilder` sketch that correctly handles the nested
templates, the pointer-to-member-function fragment, and the parameter pack - real evidence the
Fluent Builder approach scales to this project's own actual signatures, not just toy examples.

**Formatting is solved for free, not built**: run `clang::format::reformat` programmatically over
the generated `Replacements`/edit buffer against this repo's own `.clang-format` (if any - `CLAUDE.
md`'s own Conventions section is the closer thing to one right now) before writing the result out -
raw builder-produced text doesn't need to already be pretty.

**Don't build a keyword lookup table.** Considered and explicitly rejected: C++'s modifier
*ordering* rules are rigid and language-defined, so hardcoding literal strings like `"template <"`/
`"const"` directly in `MethodBuilder::toString()` *is* the correct, idiomatic approach - externalizing
them to a lookup table adds indirection with no real flexibility benefit (the ordering itself can't
change). A lookup/dictionary *is* worth having, but only for this project's own domain type-name
mappings (e.g. this codebase's own `Connection`/`SenderRefT`/`SyncReturn` names, or any
target-environment type substitution), never for C++'s own grammar.

**A real, named tension worth flagging, not glossed over**: `clang::PrintingPolicy` +
`Decl::print()` (get Clang's own internal pretty-printer to serialize a `Decl` with guaranteed
standard-compliant formatting) was also raised as an alternative to hand-writing `toString()` logic
- but it requires first *constructing* a real `FunctionDecl`/`CXXMethodDecl` AST node to print, which
is exactly the "manual AST construction" this section opens by saying LLVM's own team discourages.
Not pursued for that reason; recorded here so it isn't quietly rediscovered and tried again without
remembering why it was set aside.

**Development methodology tip, not architecture, but worth keeping**: when actually writing a new
`MethodBuilder`/`ClassBuilder` capability for a signature shape not yet handled, don't feed a
language model the raw C++ standard - write the *target* signature as a small scratch file, run
`clang -Xclang -ast-dump=json -fsyntax-only` (or `clang-query`) on it, and hand the *concrete AST
shape* to whoever's writing the builder code (Claude included). Grounds the generator in exactly
what Clang itself considers the structure to be, instead of a natural-language description of it.

Delegate-wiring, and anything else "generate C++" turns out to need later, would be built as
callers of a small set of primitives like this - `classInsertionPoint()`, maybe eventually
`functionBodyInsertionPoint()` (append a statement to an existing method) - rather than a single
`generateDelegateHandler()` entry point that only knows about delegates.

## Delegate wiring specifically, as the first consumer

Given a chosen `Delegate<SenderT, Args...>` on some control, and a target class to wire it to:

1. **Resolve the signature** from the delegate's own reflected type info (already exists - see
   Foundation section above) - e.g. `newui::SyncReturn(newui::Control&, std::uint32_t)`.
2. **Pick a name.** Needs a convention - `on<ControlName><EventName>` (WinForms/VCL style) is the
   obvious default, but the control might not have a stable name yet, and a user should presumably
   be able to override it. Open question, not resolved here.
3. **Find where to insert the declaration** - `classInsertionPoint()` above.
4. **Generate the declaration** (and, if this codebase's own convention for the target class
   prefers it - CppEditor.cpp itself mixes both - a separate out-of-line `.cpp` definition stub).
5. **Insert the wiring call** (`control.eventName.add(this, &Class::handlerName);`) - **the
   hardest open question, deliberately not resolved here.** Two real options:
   - A **marker-comment convention** (e.g. a `// @generated-handlers` line the Designer/generator
     always inserts once, then always appends after) - simple, predictable, but a new convention
     to establish and keep sacred (a user manually deleting the marker breaks future generation).
   - **Real analysis** of the existing constructor/`setupUI()`-style method to find (or create) an
     appropropriate insertion point there - more "does the right thing automatically," much more
     code, and this codebase's own `setupUI()` (`CppEditor.cpp`) is a good, real example of exactly
     how varied and unstructured that kind of method can look in practice.
6. **One undo step** for all of the above (declaration + definition + wiring call), via
   `HistoryTextModel::beginGroup()`/`endGroup()`, matching Rename's own convention.
7. **Update the `.newui` file's own delegate descriptor** so the Designer and the generated code
   agree - this direction already works (Foundation section); this is just making sure a
   *generation* action also produces it, not only a hand-written `.add(descriptor, ...)` call.

## A real, current architecture limitation this runs into

`CppEditor` today is scoped to **one open file** - one `Session`, one `TextControl`, one buffer.
Delegate wiring frequently needs to touch **two files** (a `.h` for the declaration, a `.cpp` for
the out-of-line definition and the wiring call) - and the file that needs editing may not be the
one currently open in the active tab at all (the Designer canvas isn't even a text editor). This
needs either:

- a new, more limited "edit this other file's text on disk directly" capability - and this is
  where LibTooling actually helps concretely, not just abstractly: `clang::tooling::ClangTool` +
  `Rewriter`/`Replacements` are *built* to operate directly against files on disk via a
  `CompilationDatabase`, independent of any live editor buffer - this is the normal way LibTooling-
  based tools already work (clang-tidy's own fixits included), not something to build custom. The
  real cost is narrower than it first looks: not participating in an already-open tab's own undo
  history if that file also happens to be open right now (a live `HistoryTextModel` and a
  disk-level `Rewriter` edit of the same file at the same time is its own real hazard worth naming,
  not solving here); or
- teaching `NativeEditManager`/the VSIX host to open (or reuse an already-open) editor for the
  target file first, then run the same in-buffer splice CppEditor already knows how to do.

Not resolved here - worth its own decision once the single-file generation mechanics are proven,
since it's really a separate, orthogonal problem (multi-file editing) that would also matter for
other future generation use cases beyond delegates.

## Testing approach

Same conviction as everything else built this way this session: verify by actually reparsing the
generated result, not by trusting the generator's own string-building logic. A generation test
should: start from real source text, run the generator, then feed the *result* back through
`cpptools::Parser`/`Session` and assert the new method genuinely exists with the right signature -
the same "prove it with a fresh, real parse" discipline `test_parser.cpp`'s own `Session` tests
already use for Rename (declares+uses, renames via the real libclang pipeline, checks the result).

## Resolved by the research folded in above, no longer open

- ~~How the generated text itself gets built~~ - a Fluent Builder (`MethodBuilder`/`ClassBuilder`),
  chosen over a template engine, proven against this project's own `Delegate::add()` signature.
- ~~Whether to build a C++ keyword lookup table~~ - no; hardcode ordering in the builder, Clang
  already owns keyword spelling if ever needed (`clang::tok::getKeywordSpelling`).
- ~~How to avoid ugly generated formatting~~ - `clang::format::reformat` over the edit buffer before
  writing it out; not something to hand-build.
- ~~Where to find insertion points~~ - `MatchFinder`/AST Matchers (`cxxRecordDecl(hasName(...))`),
  `clang-query` for interactively developing the matcher first, `getBraceRange()` for the exact
  `SourceLocation`s. Confirms this doc's own `classInsertionPoint()` sketch rather than replacing it.

## Decided 2026-09-27 (discussed directly, not just researched)

1. **Handler naming**: `on<ControlName><EventName>` (WinForms/VCL convention) as the generated
   default - always editable afterward the same way any other method name is, via Rename (CCE-19),
   which already does that generically. No separate "rename the handler" UI path needed.
3. **Inline-header vs. header+cpp split**: infer from the target class's *existing* style, not a
   fixed project-wide setting - if the class already has out-of-line definitions in a matching
   `.cpp`, match that; if everything's inline (common in this codebase for small classes), stay
   inline. No new global setting to remember exists.
2. **Where the wiring `.add()` call goes**: `newui::View::initialize()` - a real, already-existing
   virtual lifecycle hook (`view.h`, base body just `return true;`; `RootView::initialize()` is the
   one real override today, creating the actual HWND) - not an invented marker-comment convention or
   a `setupUI()`-analysis pass. Three parts, all confirmed against the current code
   (`view.cpp`/`subview.cpp`), none implemented yet:
   1. `View::initialize()` gains a guard flag (e.g. `initialized_`, private, defaults `false`) -
      returns immediately (no-op) if already set, otherwise does its work and sets it. Makes the
      hook idempotent/one-time-per-instance regardless of how many paths end up calling it.
   2. `SubView` calls `initialize()` on every child once it has one (`SubView::addChild()`,
      `subview.cpp:49`, is the natural hook - it already does the equivalent cascade for
      `propagateRootView()` right next to where a child attaches). Net effect: attaching a subtree
      anywhere cascades `initialize()` down through every descendant exactly once, not just
      `RootView`'s own single override as today.
   3. **Reflection-driven auto-binding, folded into the same `initialize()` call**: for the owning
      class's registered `Class` (`classinfo(typeid(*this))`), walk its `Field`s
      (`reflection.h`'s `TypedMemberField`); for each one whose declared type is a pointer to a
      registered `View`-derived class, look up a same-named child via the already-existing
      `View::findView(name)` (`view.cpp:267` - exact-string match against `name_`, no wildcard/path
      syntax) and assign it directly (`Field::set()`/`address()`). Example: a generated (or
      hand-written) `SubView* myProgBar_;` member gets auto-populated from the child named
      `"myProgBar"` in the loaded `.newui` tree, the same shape WinForms' `InitializeComponent()`
      field assignments have, but done once at runtime via reflection instead of by emitting an
      explicit assignment statement per field.

   **A real gap this surfaces, found by reading `reflection.h`, not guessed**: `Field::type()`
   returns `typeid(ValueT)` exactly as declared - for `SubView* myProgBar_;`, `ValueT` is `SubView*`
   itself (`TypedMemberField<SourceT, SubView*>`), not `SubView`. `classinfo()` is keyed by the
   *pointee's* type (`typeid(SubView)`), so there is currently no way to ask "what `View`-derived
   class does this pointer field point to" from a `Field` alone at runtime - unlike a `PtrGetter`-
   backed `Property` (e.g. `Frame* Application::getFrame()`), where `ValueT` is already unwrapped to
   the pointee at the `ClassBuilder::property()` call site. Making step 3 work generically (not just
   for a hand-special-cased field) needs `reflectgen.py` to recognize a pointer-to-registered-View
   member field and register enough metadata for this to query at runtime (e.g. a `pointeeClass()`
   accessor on `Field`, populated only for that case) - a small, targeted reflection addition, not
   yet built. **Also needs a naming-convention decision, not yet made**: this project's own
   convention is a trailing underscore on private members (`myProgBar_`), while a `.newui`-authored
   child's own `name` almost certainly won't include one (`"myProgBar"`) - matching needs an
   explicit trailing-underscore strip at the lookup site (not a reflectgen/`Field::name()` change,
   which would alter every `.newui` file's own serialization keys).

   Net: this resolves the "where does the call go" question directly - no marker comment, no
   `setupUI()` text analysis - but isn't buildable yet without the small `Field`/reflectgen addition
   above. Not yet implemented; needs confirmation before starting.

## Still open
4. **The multi-file editing gap** - user has mockups that already address this (more detail coming
   soon - not yet folded in here). Discussed lean, not yet committed: don't solve this as part of
   the *first* slice - scope the first working version to the inline-header case (item 3 above)
   specifically because it sidesteps needing a second file at all; force the real decision once
   header+cpp split is actually needed, not before.
5. **Whether `Symbol` gains a general `extent` field** - no longer blocking this work at all
   (`classInsertionPoint()` doesn't need it - LibTooling's own `getBraceRange()` already answers
   that directly). Purely a question for `bluesky.md`'s own struct-layout/CFG work now - user
   flagged needing more context on that work before saying anything here; revisit once that thread
   is looked at again, don't resolve it in the abstract.
6. **A domain type-name lookup table** (this project's own `Connection`/`SenderRefT`/`SyncReturn`
   and similar names) - deferred entirely until the Fluent Builder is actually being written and a
   real need for it shows up, not designed ahead of that.

## Suggested first slice, if/when this is picked up

Smallest real, provable step: a minimal LibTooling `MatchFinder` + `cxxRecordDecl(hasName(...))`
matcher that reports `getBraceRange()` for a real class in a real file (`classInsertionPoint()`
above) + one hand-driven test proving "given this class's current source, here is exactly where a
new member would go" - before any `MethodBuilder`/`ClassBuilder` text generation, UI, or
delegate-specific logic at all. Matches how `Occurrence`/`findOccurrences()` were built and proven
before Rename's own UI ever touched them (CCE-19's own build log) - and, concretely, before any of
this can even compile, the LLVM+Clang rebuild from the Backend Decision section above.

## First slice: DONE 2026-09-28

LLVM 23.1.2 + Clang/clang-tools-extra built from source on a separate machine (proven `/MD`,
no-CRT-override recipe from the Backend Decision section), `cmake --install`'d into a clean
`include`/`lib`/`bin` package, transferred to `D:\code\LLVM-23.1.2` on this machine.
`CPPCODETOOLS_LLVM_ROOT` (root `CMakeLists.txt`) now points at this tree for *both* libclang
(upgrading `cpptools`/`cppoutline`/everything else from 19.1.0 - all 43 existing `cpptools_tests`
still pass) and the new `cpptools_codegen` target, resolved via `find_package(Clang CONFIG)`
against Clang's own exported `ClangConfig.cmake` (pulls in the whole transitive `LLVM*.lib`
dependency graph automatically - not hand-listed).

`cpptools_codegen::classInsertionPoint()` (`include/cpptools_codegen/classinsertion.h`,
`src/codegen/classinsertion.cpp`) does exactly the proposed slice - `MatchFinder` +
`cxxRecordDecl(hasName(...))`, reports `getBraceRange()` as byte offsets via
`clang::tooling::runToolOnCode()` against an in-memory buffer (same testability shape as
`cpptools::Parser::parseBuffer()` - no file needed). 5 tests (`unittests/test_codegen.cpp`,
`cpptools_codegen_tests` target) pass: finds a class's and a struct's brace range, returns
`nullopt` for a missing name and for a forward-declaration-only, and correctly picks the real
definition over a forward declaration when both exist in the same buffer.

**Two real gotchas hit getting this to build, both fixed, worth knowing before touching this
again:**
- LLVM's own exported CMake targets (`ClangTargets.cmake`) set no
  `INTERFACE_INCLUDE_DIRECTORIES`/`INTERFACE_COMPILE_DEFINITIONS` at all (confirmed by reading the
  file - a known LLVM CMake quirk, unlike a "modern" CMake package) - `target_include_directories`/
  `target_compile_definitions` against `LLVM_INCLUDE_DIRS`/`LLVM_DEFINITIONS` (set by
  `LLVMConfig.cmake`, pulled in transitively through `find_package(Clang)`) had to be added by hand
  on `cpptools_codegen` itself (`PRIVATE` - the public `classinsertion.h` stays Clang-opaque).
- **`cpptools_codegen` currently only links in `--config Release`, not the project's usual
  `--config Debug`** - the transferred tree is a Release-only build (`/MD`,
  `_ITERATOR_DEBUG_LEVEL=0`), and since this links Clang's static `.lib`s directly (not through a
  DLL boundary the way `libclang.dll` is), every object file in the chain must agree - a Debug
  build fails with `LNK2038` CRT-mismatch errors. **Not yet resolved, and it blocks the next real
  step**: `NativeEditControls`/`testharness` (where delegate-wiring UI would actually call into
  this) both build Debug. Either the LLVM tree needs a Debug build added on the build machine too,
  or those targets move to Release - a real decision needed before `cpptools_codegen` can be
  consumed from anywhere in this repo except its own standalone test binary.
