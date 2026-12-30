# codetools++ IDE: class view and class diagrams

Status (2026-12-29): built, CL-0 to CL-6 (2026-12-19 to 2026-12-24). How to use it: [guide](guide/explorer-and-diagrams.md).
Decided 2026-12-19 with the user:
- All four parts: **browse and navigate**, **edit code from it**, **class diagrams** (with relationships, including
  "a collection of" a class), and **Claude tools** over the same model.
- **C++ first, on a language-neutral model**, so bob plugs in later through its own provider (after milestone 3's
  B-3, `bobc --serve`).
- bob editing goes ahead separately as B-0 to B-2 (`ide-bob-plan.md`), then B-3.
- **The diagram is a first-class code editor**, as accurate and as rich as the text editor, not a drawing tool that
  generates code on the side (§1, §5.1).
- **No confirmations.** A diagram edit is applied straight away like a text edit; its consequences show as
  diagnostics, and undo is the way back (§1).
- Class boxes have **access sections as labelled bands that fold** (§3.2), and members are moved between them by
  dragging (§5.2).

Mockups: the "Class view mockups" design canvas: Symbols view, class diagram, drawing a relationship, override
dialog, and five interactive access-section variations ("A + C · Bands that fold" is the chosen one).

Phase ids are **CL-n**, to stay clear of the `CV-nn` ids in `c++code-viz-plan.md`.

## 1. Principles

1. **The code is the source of truth.** The class model is rebuilt from the code; nothing about a class is stored
   anywhere else. A diagram file stores only *which* classes it shows and where, never their members. There is no
   separate model to "synchronise" with the code, which is where most UML tools go wrong.
2. **The diagram is an editor, with the text editor's standards.** Anything the diagram shows can be edited where it
   is shown, every edit is exact (it writes the code a careful person would have typed), and the diagram is never
   behind the text. §5.1 is the bar.
3. **Every edit is a code edit**, made by the existing codegen planners (`cpptools_codegen`) into the open editors'
   buffers, so it is visible, undoable, and goes through the same MCP edit observer as any other edit (turn
   summary, "Undo this turn").
4. **No approval step.** Text editing doesn't ask "are you sure?" before a change that breaks a caller, and neither
   does the diagram. The edit applies at once; what it breaks shows up as ordinary diagnostics (on the member's row,
   in the editors, in Problems); undo reverses it. The only dialogs are choosers that ask what an ambiguous gesture
   *means* (§5.4), never whether to go ahead.
5. **Relationships are derived from member types**, by a per-language, per-project rule table. Drawing a
   relationship in a diagram is a way of *adding a member*, using the same table backwards.
6. **One model, three views:** the explorer's Symbols view, diagram documents, and the Claude tools all read and
   edit the same `classmodel`, so they can't disagree.

## 2. The model (`classmodel` library: std only, no views)

```cpp
namespace classmodel {
enum class TypeKind { Class, Struct, Union, Enum, Interface /* bob protocol */, Record /* bob */, Alias };
enum class Access { Public, Protected, Private, None };

struct SourceRange { std::string file; int line = 0, column = 0, endLine = 0, endColumn = 0; };

struct TypeRef {                          // a type as a member uses it
    std::string spelling;                 // "std::vector<std::unique_ptr<Shape>>"
    std::string targetId;                 // the class it leads to, when it leads to one of ours ("" otherwise)
    std::vector<std::string> wrappers;    // outermost first: {"std::vector", "std::unique_ptr"}
};

enum class Origin { Source, Macro, Conditional, Generated };   // §5.1: where a member came from

struct Field  {
    std::string name; TypeRef type; Access access; bool isStatic = false;
    std::optional<std::string> initializer;   // default member initializer, as written
    Origin origin = Origin::Source;
    SourceRange decl;
};
struct Method {
    std::string name, signature;          // "draw(Canvas &) const"
    TypeRef returns;
    Access access;
    bool isStatic = false, isVirtual = false, isPure = false, isOverride = false, isConst = false;
    Origin origin = Origin::Source;
    SourceRange decl;
    std::optional<SourceRange> definition;   // missing: declared, never defined
};

struct Type {
    std::string id;                       // stable across rebuilds (C++: the USR)
    std::string name, qualifiedName;
    TypeKind kind;
    std::string language;                 // "c++", later "bob"
    std::vector<Access> accessLevels;     // the sections a box shows, in order (C++: public, protected, private)
    std::vector<std::string> templateParams;
    std::vector<std::string> baseIds;     // resolved bases; unresolved ones kept as text in baseSpellings
    std::vector<std::string> baseSpellings;
    std::vector<Field> fields;            // in declaration order (= layout order for C++)
    std::vector<Method> methods;
    SourceRange decl;
    std::optional<SourceRange> definition;
};

enum class RelationKind {
    Inherits, Implements,
    Composes,      // holds it by value, or owns it (unique_ptr, newui owned component)
    Shares,        // shared ownership (shared_ptr)
    RefersTo,      // raw pointer or reference, not owning
    Weak,          // weak_ptr, bob @[weak]/@[unowned]
};
enum class Multiplicity { One, Optional, Many, Keyed /* map */ };
enum class Certainty { Declared, Inferred, Unknown };   // §5.3: how sure the ownership is

struct Relation {
    std::string fromId, toId;
    RelationKind kind;
    Multiplicity multiplicity;
    Certainty certainty = Certainty::Declared;
    std::string viaMember;                // the field that makes it ("" for inheritance)
    std::string container;                // "std::vector", "std::map", "array of:" ...
};

class Provider {                          // one per language
public:
    virtual ~Provider() = default;
    virtual std::string language() const = 0;
    virtual std::vector<Type> types(const std::vector<std::string>& files) = 0;   // rebuild from these files
};

class Model {
public:
    void update(Provider& provider, const std::vector<std::string>& changedFiles);
    const Type* find(const std::string& id) const;
    std::vector<const Type*> findByName(const std::string& filter) const;
    std::vector<const Type*> derivedFrom(const std::string& id) const;
    std::vector<Relation> relations(const std::string& id) const;       // from the rule table (§4)
    Delegate<void(const std::vector<std::string>& changedIds)> onChanged;   // or a std-only callback in the library
};
}
```

**What the C++ provider needs that `projectindex` doesn't have yet:** `IndexedSymbol` has classes, bases and
locations, but not members with their types. CL-0 extends the indexer (it already walks each file with libclang):
per field, the type spelling, the canonical type, the default initializer and, for each template argument, the USR
of the class it names; per method, its signature, access, `virtual`/pure/`override`/static/const, and declaration
and definition locations; for every member, whether it came from a macro expansion or sits inside an `#if` branch.
The index cache format gets a version bump. Template classes show their parameters; members typed by a template
parameter have no `targetId`.

**The model follows the editor buffers, not the saved files.** Open, unsaved editors are parsed from their buffers
(the same unsaved-files path the libclang features already use), so typing in the text updates the diagram and a
diagram edit shows in the text at once.

## 3. Views

### 3.1 The class browser is the explorer's Symbols view, extended
Decided 2026-12-19: no new panel. The project explorer's Symbols view (`buildSymbolsTree` in
`ExplorerModel.cpp`) is already a namespace → class → member tree from the same index, with one entry per
symbol, forward-declared classes marked and stand-in parents for members whose class wasn't indexed. A second
tree over the same data would drift from it, so the class browser is that view with these additions:
- Under each class: the access sections, as in the diagram boxes (§3.2), then *Bases* and *Derived* nodes (derived
  loaded when expanded).
- On fields: the relationship badge from §4 (`owns ✱`, `refers 0..1`, `weak`), once the index has member types
  (CL-0). On methods: icons for static, virtual, pure and override, and a "no definition" mark (projectindex
  already finds these orphans). On any member: an error count when it has diagnostics.
- Filter chips: **Classes only** (hides free functions and variables, with one line saying how many are hidden),
  **Non-public**, **Inherited** (shows inherited members, greyed), **Follow caret** (selects the class or member at
  the editor's caret; on by default).
- Context menu, beside the existing go-to actions: Go to Definition, Find Derived Classes, Add to Diagram (with a
  submenu of the folder's diagrams), Show in New Diagram, the §5 edits and Ask Claude about the class.
- Classes drag from it onto a diagram; members drag between its access sections and onto other classes, with the
  same behaviour as the diagram (§5.2, §5.4).

### 3.2 Class diagrams (documents)
- File > New > Class Diagram opens a new, unsaved `<name>.ctdiagram` (json5 inside, like `.newui`; named so it can't
  be mistaken for Visual Studio's `.cd` and `.classdiagram` files) in a canvas tab (newui views, like the Designer's
  canvas); its first save writes it. It holds only the classes shown (by id and qualified name, so a renamed class can
  be found again), their positions (whole diagram units) and folded sections. It's an ordinary project file, meant to
  be committed, like a `.newui`. The view (zoom, scroll) is one user's: it is kept in the private workspace state
  (`%LOCALAPPDATA%\codetools\workspaces\<key>\private.json5`, by the diagram's path relative to the folder), never in
  the file.
- **Boxes** keep the shape people know (a class name, then its members) but not UML's small marks:
  - Header: the class icon and name; `«abstract»`, `«struct»`, `«interface»` above it where they apply.
  - **One labelled band per access level**, in the order public, protected, private, each with its member count and
    a chevron that folds it. Private starts folded on classes other than the one the diagram was opened for. Empty
    sections are hidden, and appear while a member is being dragged so it can be dropped there.
  - Inside a band, fields first, a hairline, then methods. Each row: the Symbols view's icon, the name, the type in a
    smaller monospace face (shortened: `vector<unique_ptr<Shape>>`), then badges: relationship (§4), "no
    definition", and an error count when the member has diagnostics.
  - The language's provider supplies the access levels (`Type::accessLevels`), so bob gets its own bands.
- **Edges** say what they are three ways, never by an end symbol alone: colour, line style and a worded badge
  (`owns ✱`, `shares`, `refers 0..1`, `weak`), with the field's icon and name on the edge. Inheritance keeps UML's
  hollow triangle and ownership the filled diamond, the two marks people reliably recognise; **no hollow
  diamond** (it has no agreed meaning).
- **Focused by default.** "Show in New Diagram" opens the class plus one level of relationships, not a namespace.
  The status bar says when a diagram passes about 50 elements and offers to split it.
- **Layout by meaning:** inheritance flows upward, ownership left to right, namespaces or CMake targets as labelled
  bands. The automatic layout places new boxes; boxes the user moved stay where they are (spatial memory is much of
  the value). "Re-layout" on demand.
- **Semantic zoom:** far out, class names and edges; middle, the bands and rows; close in, the rows plus each
  member's code under it.
- Adding classes: drag from the Symbols view, or "Add related" on a box (bases, derived, everything it uses).
- When the code changes, the diagram updates live. A class that disappeared is shown greyed with "not found" and can
  be removed or re-pointed. A member edit in the code moves nothing on the diagram.

The research behind these choices is in §10.

## 4. Relationships: the rule table

One table per language and per project, in `.codetools/classview.json5` (shared: it describes the project's coding
style, not a permission), with built-in defaults. It is read both ways: **classify** a member type into a relation,
and **generate** a member type for a relation the user draws or picks from the ownership menu (§5.3).

Default C++ rules (first match wins, applied to the wrappers from the outside in):

| Member type | Relation | Multiplicity | Certainty |
|---|---|---|---|
| `T` (by value), `std::optional<T>` | Composes | One / Optional | Declared |
| `std::unique_ptr<T>` | Composes | One (Optional when it may be null) | Declared |
| `std::shared_ptr<T>` | Shares | One | Declared |
| `std::weak_ptr<T>` | Weak | One | Declared |
| `gsl::owner<T*>` | Composes | Optional | Declared |
| `T*` that the class `delete`s (destructor or a method) | Composes, badge "owns (raw)?" | Optional | Inferred |
| `T*`, `T&`, `const T&`, `std::span<T>`, `std::reference_wrapper<T>` | RefersTo | One (pointer: Optional) | Inferred |
| `std::vector<X>`, `std::list<X>`, `std::deque<X>`, `std::array<X,N>`, `std::set<X>` | as X | Many | as X |
| `std::map<K,X>`, `std::unordered_map<K,X>` | as X | Keyed | as X |

A raw pointer can't be proven non-owning, so RefersTo from a `T*` is Inferred, and a `T*` the class deletes is
shown as "owns (raw)?" with a quick fix to make it a `unique_ptr`.

**Project rules on top of the defaults**, so the diagram tells the truth about this code base's conventions
(`CLAUDE.md`, "UI classes are views"; `docs/component-ownership-audit.md`):
- A `newui::Component`-derived `T*` field whose object is created with the holder as its owner (`createOwned`,
  `adopt`) is **Composes**, not RefersTo. Static analysis can't always tell, so: Composes when the class creates it
  with itself as owner in its own code (the planner can see that in the same file); otherwise RefersTo, marked
  "ownership unknown". (The ownership work in `cppowners.py`, bob repo, is the model for doing this properly later.)
- `newui::Delegate<...>` fields are events, shown in their own section, not as relations.

**Drawing a relationship** (drag from one box's edge, or its header, to another box) opens a chooser of kinds, with
the field name pre-filled from the target's name. The choices and what each writes, with the default table:

| Choice | C++ member written |
|---|---|
| Has one (owned) | `std::unique_ptr<T> name_;` (for a newui component: `T* name_ = nullptr;` plus a `createOwned` line in the constructor, per the project rules) |
| Has one (by value) | `T name_;` |
| Has many (owned) | `std::vector<std::unique_ptr<T>> names_;` (a component: owned children, `std::vector<T*>`) |
| Has many (by value) | `std::vector<T> names_;` |
| Keyed collection | `std::map<Key, std::unique_ptr<T>> names_;` (asks for the key type) |
| Refers to one / many | `T* name_ = nullptr;` / `std::vector<T*> names_;` |
| Shares | `std::shared_ptr<T> name_;` |
| Weak | `std::weak_ptr<T> name_;` |
| Inherits from | adds a base (asks for access, default public) |

Each choice also adds the needed `#include` (or a forward declaration where a pointer is enough), using
`includeanalysis` to avoid a duplicate. The table can change any of these (for example a project that prefers
`QList`), and a choice can be hidden per project.

## 5. Editing from the Symbols view and the diagram

### 5.1 The bar: as good as editing the text

**Everything shown is editable in place**, by mouse and by keyboard:

| What | Edit | Code change |
|---|---|---|
| Class or member name | inline, F2 | Rename across the project (needs find-references) |
| Field type | inline, with the text editor's completion | the declaration, plus `.`/`->` at uses when it changes between value and pointer |
| Ownership, multiplicity | the badge's menu (§5.3) | the declaration's type and its uses |
| Access | drag between bands; "Make public/protected/private"; Alt+↑/↓ | §5.2 |
| Order | drag within a band; Alt+Shift+↑/↓ | declarations reordered (fields: layout warning) |
| Method signature | inline on the row | Change Signature: declaration, definition and call sites |
| `virtual`, `const`, `static`, `override`, `= 0` | toggles on the row's menu | declaration and definition |
| Default member initializer | inline after the field's type | `= value` / `{value}` on the declaration |
| Doc comment | the row's hover card, editable | the comment above the declaration |
| Member to another class | drag onto the other box | §5.4 |
| Add / delete member, class, base | `+` on a band; Delete; drawing (§4) | §5.5 |

**Exact, the way a careful person would type it:**
- Edits go into the open buffers (opening a tab when needed), never straight to disk, and never save on their own.
- Comments, attributes and macros attached to a declaration move with it. Only the touched lines are formatted, with
  the project's `.clang-format`; nothing else in the file changes.
- A member that comes from a macro expansion, a conditional `#if` branch or generated code is shown (marked with
  where it came from) but not edited from the diagram; its row says why, and "Go to" opens the macro or the branch.
- Code that doesn't parse cleanly still shows what was understood; the affected class is marked, never hidden.

**Live both ways.** Typing in a header updates its box as the index catches up; a diagram edit appears in the text in
the same frame. The caret and the diagram follow each other: selecting a row puts the caret on its declaration (with
Follow caret on), moving the caret selects the row.

**Diagnostics are the text editor's.** A diagram edit's consequences are reported as diagnostics: on the member's
row (an error count, the messages on hover), in the editors as squiggles, and in Problems. Quick fixes available in
the text (the lightbulb) are available on the row too. The cross-project checks below (uses that lose access, copies
of a pointer) run in the background after the edit is applied, like the compiler, and their results arrive the same
way.

**Undo.** One diagram edit is one undo step, however many files it touched. Ctrl+Z in the diagram undoes the whole
edit in every file; Ctrl+Z in a text editor undoes that file's part. The "Undo last class edit" command (Edit menu
and the Symbols view's context menu) is the same whole-edit undo, with the "changed since" check from the panel's
"Undo this turn" (reuse that code).

**Tests that hold it to this bar** (CL-3 onward): every operation has golden tests (fixture header in, expected
text out); applying an operation and then undoing it gives back the identical bytes; an operation on a buffer with
unsaved changes keeps them.

### 5.2 Access sections

Dropping a member on another band (or "Move here" on a band, or the keyboard commands) changes its access at once:
- **Methods** move to the end of the target section in the class. If there is no such section, one is created. The
  definition in the `.cpp` doesn't change, since it doesn't repeat the access level.
- **Fields** stay where they are in the class, and access labels are put around them (`public:` before, the old
  level after), because declaration order is layout order: moving a field would change the class's size, padding,
  ABI and initialization order. **Shift while dropping** moves the field in the class instead; the edit then carries
  a note that the layout changed. The diagram shows the field in its new band either way.
- **Uses that lose access** (outside the class, or in derived classes when a member becomes private, friends
  excepted) become errors on the member's row and at each use.
- Making a data member public adds a note on the row. Changing an override's access adds a note naming the base
  method.

### 5.3 Ownership and multiplicity

The relationship badge on a field (and on its edge) opens a menu: **owns by value, owns (`unique_ptr`), shares,
weak, refers**, and separately **one, optional, many, keyed**. Each item shows the type it would write (from the
rule table, so project conventions apply). Picking one rewrites the declaration and fixes up the uses it can:

| Change | What changes | Diagnostics after |
|---|---|---|
| owns → shares | type; `make_unique` → `make_shared` | none |
| shares → owns | type; `make_shared` → `make_unique` | errors at every copy of the pointer |
| shares → weak | type; each use gets `.lock()` | a warning if nothing else holds a `shared_ptr` to the object |
| owns → refers | type; the `make_*` at the creation site is left alone and flagged | an error at the creation site: nothing would own the object |
| refers → owns | type | a warning at any other `delete` of the object (double delete) |
| by value ↔ pointer | type; `.` ↔ `->` at uses; `#include` ↔ forward declaration | the layout note, as in §5.2 |
| one ↔ many | type, wrapped or unwrapped in the container from the table | errors at uses that need rewriting by hand |

"owns (raw)?" fields (§4) get a quick fix: make it `unique_ptr` and remove the `delete`s.

### 5.4 Dragging a member to another class

Dropping a field or method on another box opens a small chooser at the drop point, listing only the meanings that
fit those two classes, the most likely first (Enter takes it):
1. **Pull up / push down**, when one class derives from the other.
2. **Move.** The member leaves its class. If the source class already reaches the target (it has a field of that
   type), uses are rewritten through it (`path_` becomes `document_->path_`). If it doesn't, the chooser's second
   step asks what kind of relationship to add (the §5.3 menu) and adds that field too, so moving a member is also how
   a relationship gets created from a member.
3. **Copy**, which duplicates the declaration only.

The chooser asks what the gesture meant, not whether to go ahead (principle 4). The drop target is highlighted
while dragging, and a drop that lands on nothing does nothing. Dragging a class's header onto another box is
"Draw a relationship" (§4).

### 5.5 The other operations

All through the planners, as above:
- **Add class**: name, namespace, base, folder; creates the `.h`/`.cpp` pair (classbuilder/classinsertion) and adds
  the `.cpp` to its CMake target (`cmakemodel/editor.h`'s `cmake_add_source` path, with its refusal rules).
  (CL-3d replaced the dialog with a box named in place on the diagram, see "CL-3d as built".)
- **Add field** (name, type, access; or by drawing a relationship, §4).
- **Add method** (signature, access, static/virtual/const), with an empty definition in the `.cpp`.
- **Override**: pick from the bases' virtual methods not yet overridden; writes `override` declarations and
  definitions that call the base where it isn't pure.
- **Implement**: for declared-but-undefined methods, write the empty definitions (one, or all of a class).
- **Delete member**: declaration and definition, at once; uses become errors; undo restores both.
- **Rename** (class or member) and **Change Signature** need find-references (the "code navigation" item under Later
  in `ide-plan.md`). They are part of the bar in §5.1, so find-references is built in CL-3a, not a later
  extra.

## 6. Claude tools (IDE MCP server)

Same model, same planners; read tools need no card; edits are applied live like `edit_document`, reported to the
edit observer, and listed in the turn summary.
- `class_find` {filter, limit}: matching classes, compact.
- `class_info` {class, inherited?}: one class: bases, derived, fields, methods with locations, relations.
- `class_relations` {class, depth}: the relation graph around a class (for "how does X connect to Y").
- `class_edit` {operations[], waitSeconds?}: every operation the views have. Each operation is an object with "op",
  "class" and, where it applies, "member" (plus "signature" for an overload):
  - add_class, add_field, add_method, delete, set_access, move (within its band);
  - toggle, initializer, doc_comment, implement, override, rename;
  - change_type, change_return_type, change_signature, rename_parameter;
  - add_template_parameter / make_template, rename_template_parameter, not_template / remove_template_parameter,
    member_template, move_namespace;
  - add_relationship {to, choice, name?, key?}, set_ownership {ownership?, count?}, add_base {base, access?},
    transfer_member {to, kind pull|push|move|copy, throughField?}.

  One call = one undo group; all or nothing (a refusal names the operation and why). Each operation plans on the
  ones before it. It waits for the edit's checks and returns their diagnostics, so Claude sees what it broke.
- `diagram_edit` {path, operations[]}: add, add_related, remove, fold, move, relayout on a diagram. (Positions are
  layout, not code; Claude rarely needs to set them by hand.)
Add each to the path-argument table and McpPolicy (`class_find`/`class_info`/`class_relations` read-only, the
edit tools standard). The panel's tool rows use the call's answer once it is done: "Added field shapes_ (has many
Shape, owned) to Canvas", "Renamed Shape::area to surfaceArea (5 files)". Built in CL-5: see "CL-5 as built".

## 7. bob readiness

- The model and views are language-neutral; only the `Provider`, the rule table, the access levels and the codegen
  behind the edit operations are per language.
- **bob provider** (CL-6): from `bobc --serve` (B-3) outline requests, extended with member types. bob's kinds map
  onto `TypeKind` (class, record, protocol → Interface, enum).
- **bob rules**: `T` field of a record type → Composes; a class reference → Composes by default (ARC owns it);
  `@[weak]`/`@[unowned]` → Weak; `array of: T` → Many; `hashtable` → Keyed; `T?` → Optional;
  `implements` → Implements. Ownership in bob is declared, so every bob relation is Certainty::Declared. Drawing
  writes the bob forms (`items: array of: Shape;`, `@[weak] parent: View?;`).
- **bob codegen**: needs bob planners (insert a field, a `msg` declaration, a class) on the bobc server's
  outline, the same work the Designer needs for bob (`ide-bob-plan.md` §7). Share it.
- **bob checks come from bobc.** The checks after an edit (uses that lose access, layout, overrides) are the
  compiler's knowledge: bob's back end asks bobc for them rather than writing them again in the IDE.
- **The seams (built in CL-3b).** Checks read a language-neutral `classmodel::CodeIndex` (references to an id,
  declarations of an id, members of a class, declarations in a file, extents, the innermost declaration around an
  offset); `cpptools::IndexSnapshot` is the C++ one. `classmodel::RuleTables` holds one rule table per language,
  chosen by `Type::language`; `.codetools/classview.json5` gives a section per language (`"c++"` or `cpp`, `bob`),
  and rule keys at its top level are read as C++'s (the old format). Edit planning and checks sit behind a
  `ClassEditBackend` per language (plan a request into a `ClassEdit`, list its checks, say why a member can't be
  edited, list what can be overridden, read a member's comment); `ClassEdits::request` picks it by the type's
  language. The views never call a language's planners. C++ is `CppClassEditBackend`; bob's plugs in at CL-6.

## 8. Phases

| Phase | Deliverable | Exit test |
|---|---|---|
| CL-0 Model (**built 2026-12-19**, see below the table) | `classmodel` library; projectindex extended with members, their types, initializers and origins (cache version bump); parsing from unsaved buffers; the C++ provider; the rule table with defaults, certainty and the project rules; relations computed. | Unit tests on fixture headers: each row of §4's table, a raw pointer the class deletes, templates, nested classes, forward-declared targets, a macro-generated member, a newui component owned via `createOwned`; incremental update after one buffer changes. |
| CL-1 Symbols view (**built 2026-12-20**, see below the table) | The Symbols view extended (§3.1): access sections, Bases/Derived nodes, member icons and badges, "no definition" marks, the filter chips, follow caret, the context menu's go-to and diagram items. | GUI test on this repo: with Classes only, find `DesignerView`, see its bases, jump to a method's definition; a field shows its relationship badge. |
| CL-2 Diagrams (**built 2026-12-20**, see below the table) | `.ctdiagram` documents: boxes with folding access bands, edges (colour, style, badge), focused "Show in New Diagram", layout by meaning, semantic zoom, add from the Symbols view, add related, drag, save/restore, live update both ways, missing classes greyed. | GUI test: a diagram of three fixture classes shows the right edge kinds; typing a field in the header adds a row and an edge without moving boxes; reopen restores positions and folded bands. |
| CL-3a Editing foundations (**built 2026-12-20**, see below the table) | Nothing new to click yet; what every edit needs. (1) **Every open buffer**: `WorkspaceInfo` holds the unsaved text of every modified editor (path → text), not only the active one; the index and the model take each. (2) **Declaration extents**: the index keeps where each declaration and definition ends as well as starts (Follow caret uses it too). (3) **Find-references**: the index keeps each reference's location (file, range, and whether it reads, writes, calls or names a type), not only a count per file; `referencesTo(usr)`; unsaved buffers included. (4) **The class edit**: one edit spanning several files, applied to the open buffers (opening a tab in the background where a file isn't open, never saving), one undo step across all of them, reported to the MCP edit observer; "Undo last class edit" with the "changed since" check from "Undo this turn". (5) **Edit diagnostics**: checks that run in the background after an edit and publish diagnostics to the editors, Problems, and the member's row (error count, messages on hover). | Unit tests: references to a method from three files, one an unsaved buffer, with the right ranges and kinds; extents of declarations and out-of-line definitions; a class edit over two buffers and a closed file applies, undoes to identical bytes, and refuses its undo after a later hand edit; two edited tabs both reach the model. |
| CL-3b Member edits (**built 2026-12-20**, see below the table) | The §5.1 edits that change one member's declaration (and its definition): access by dragging between bands, the band menu and Alt+↑/↓ (§5.2, fields keep their place with labels around them, Shift moves them); order within a band; the virtual / const / static / override / `= 0` toggles; default initializer; doc comment; add field / method (with an empty definition) from a band's `+`; delete member (declaration and definition); Implement and Override. In the diagram and the Symbols view alike. Diagnostics: uses that lose access (from CL-3a's references), the layout note, the override note. | Golden tests for every operation (fixture in, expected text out) and apply + undo = identical bytes; GUI test: drag `shapeAt` to private in a diagram, its row shows its errors and the editors and Problems list them, Ctrl+Z, errors gone; the same drag in the Symbols view. |
| CL-3c Project-wide edits (**built 2026-12-20**, committed 818ce0f; follow-ups built 2026-12-20, see "CL-3c follow-ups") | Rename a class or member (F2 inline in the diagram and the Symbols view) through find-references; a field's type inline with the text editor's completion, rewriting `.` / `->` at uses when it changes between value and pointer; Change Signature (declaration, definition and call sites: add a parameter with a default, remove one, reorder). Anything references can't reach (macro bodies, files outside the index) is listed as diagnostics rather than skipped silently. | GUI test: rename a member used in three files from the diagram; every use changes, one undo restores all three; a value field made a pointer rewrites its uses; a rename touching a macro body reports it. |
| CL-3d Classes, templates and inline types (**built 2026-12-20**, see "CL-3d as built") | Template definitions placed in the header (the `sourceFileOf` bug); template parameters shown in the Symbols view and the diagram (`Box<T>`, types using them, `visit<U>` with a "template" badge); Add Class in place (a dashed box, a name typed, Enter writes the `.h`/`.cpp` and the CMake line; a template is header only), its namespace click-to-edit (Move to Namespace), file names following the class until first saved; the header's `<>` menu (add a type or value parameter, Not a template, moving definitions between the `.cpp` and the header and the `.cpp` in or out of the build); a method's `<>` (member template); a field's or return type's inline editor with the template parameters and "New template parameter X" first; the selected method's parameter chips (retype, rename, remove, add). | Golden tests for the template placement and each operation (apply and undo = identical bytes); GUI test on the diagram: Add Class, a name, Enter (files and CMake line written), `<>` makes it a template (header only, the `.cpp` out of the build), a method from the band's `+`, a parameter's type to the template parameter from the list, a parameter renamed, one added with a default, one removed, the method made a member template; the header matches a golden file and Ctrl+Z steps back through each edit. |
| CL-4 Relationships (**built 2026-12-20**, see "CL-4 as built") | Draw a relationship (§4); the ownership and multiplicity menu (§5.3); cross-class drag (§5.4); project rule table in `.codetools/classview.json5`. | GUI tests: "Has many (owned)" from Canvas to Shape writes `std::vector<std::unique_ptr<Shape>> shapes_;` and the include; owns → shares rewrites `make_unique`; moving `path_` from Canvas to Document adds the relationship and rewrites its uses. |
| CL-5 Claude tools (**built 2026-12-20**, see "CL-5 as built") | §6 tools, policy, path table, edit observer, panel rows. | Fake sidecar: `class_edit` add_relation is one undo group, returns its diagnostics and appears in the turn summary; live: "Give Canvas a list of shapes it owns". |
| CL-6 bob (**built 2026-12-24**, see "CL-6 as built") | bob provider, access levels, rule table and codegen (after B-3). | A bob fixture's classes in the Symbols view and a diagram, with `array of:` shown as Many; an access drag on a bob class writes bob code. |

**Why CL-3 is three phases.** Each one rests on the one before and ends with something you can use. CL-3a is the
machinery no edit can do without and nothing in the UI shows: references with locations, declaration ends, every
buffer, the multi-file edit with one undo step, and diagnostics that arrive after an edit. CL-3b uses it for edits
that stay inside one member, where the planners already know what to write and the only cross-file part is checking
uses. CL-3c is the edits whose correctness depends on finding every use (rename, type, signature), which is where
find-references has to be right, so it comes last and is tested hardest. CL-4 builds on CL-3c (moving a member
between classes rewrites its uses; changing ownership rewrites `make_unique`).

**CL-3c proposal (built in CL-3c, see "CL-3c as built"): edits that touch many files that aren't open.** CL-3a opens a background tab for each
file an edit changes that isn't open. That's fine for a few files; a rename used in 60 files would bury the user's own
tabs. Instead:
- Past a threshold (say 5 files not open), an edit changes those files in hidden buffers: the same text model and undo
  as an editor, no tab, no window. (As built, a hidden editor per file was too heavy at 200 files; a hidden buffer is
  now the text and its edits, see "CL-3c follow-ups".) They count as unsaved everywhere a buffer does (`WorkspaceInfo`, the index, the class
  model, Problems, the "changed since" check), so nothing downstream changes.
- A strip above the editors says "Rename shapeAt: 58 files changed, unsaved" with **Save all**, **Review** and
  **Undo**. Review opens a list of the files with their diffs (the Claude panel's diff rows); opening one makes its
  hidden buffer that tab's document, unsaved edits and undo history kept.
- Save all writes the hidden buffers (and the open tabs it changed) and drops the strip; Undo is Undo Last Class Edit.
  Closing the window or the folder asks about them like unsaved tabs, naming the edit rather than 58 files.
- A file changed on disk under a hidden buffer gets the open tab's rule (reload if untouched since the edit, else ask),
  but asked once for the edit.
- Open question: whether a hidden buffer outlives the edit's undo history (kMaxUndo), or the strip forces a choice
  first. **Decided (CL-3c):** it outlives it. The buffer stays hidden and unsaved under the strip, the strip adds
  "; too old to undo" and its Undo is disabled (Undo is only for the newest edit). Save all and Review still work. A
  choice forced at the moment the edit leaves the history would interrupt an unrelated edit.

CL-0 as built: `classmodel` (std + lex: `include/classmodel/classmodel.h`, `rules.h`), `onChanged` a std-only
`classmodel::Signal` (the library doesn't link newui; CL-1's view-side model re-fires it as a Delegate).
`TypeRef` is a tree (Named / pointer / reference / array / template parameter, with arguments) rather than a flat
wrapper list, since the rules need to know which argument is the element (`std::map<K, X>`); `wrappers` and `targetId`
are what the rules followed. `projectindex` format 10 adds, per member, the type tree (format 11: with the USR of each class of ours), spelling and canonical type, initializer as written, method flags, origin (Macro: the declaration is
spelled in a macro expansion; Conditional: inside an `#if` span, found by lexing the file's directives, include guards
left out), base USRs, template parameters, and per file the member facts (`delete field_`, `field_ = createOwned<T>()`,
`addComponent`/`addChild(field_)` in the class's own methods; function bodies are already parsed, nothing skips them).
A macro-made member is now indexed (it used to be dropped: its name is spelled in clang's scratch buffer). The C++
provider is `cpptools::CppClassProvider`. The rule table: `RuleTable::cppDefaults()` (newui rules included) or
`.codetools/classview.json5`, whose `cpp` keys replace the defaults' one by one.

Follow-ups (format 11): a member's type keeps only the USR of a project class, not a copy of its bases; the rules
read bases from the class's own record when they classify (`Model::allBaseNames`, and `Provider::basesOf` for
classes the model doesn't hold), the result is kept on the field, and when an update changes a class's bases the
types whose fields lead to it (or to a class derived from it) are classified again and reported in `onChanged` if
that changed them. The defaults gained `unordered_set`, `multiset`, `unordered_multiset`, `forward_list`, `flat_set`
(many) and `multimap`, `unordered_multimap`, `flat_map` (keyed on argument 1).

Format 12, split by whether a class can change while the user edits. Project classes keep the live lookup above.
Classes outside the roots (newui in `3rdparty/`, which isn't indexed) can't change, so their bases are recorded from
libclang at index time: a project class's `outsideBases` (everything reached through a non-project base: `Form :
newui::View` gives `newui::View, newui::Component`), a member type's chain when the class is outside, and per file the
outside classes its code names with their definition visible (`IndexedFile::outsideClasses`). The last one matters on
real code: the IDE's headers forward-declare `namespace newui { class Button; }`, so the header's own parse can't see
Button's bases (and the forward declaration sits inside the project); the provider takes a class with no project
definition but an outside record as outside, with that record's chain. A framework class is a relation target only
when a project rule picks it out (the component rules); other outside classes (`std::string`, a library's `Foo*`)
still lead to no relation.

Cost on this repo (2026-12-19; 498 files under src, include, ide, extension, unittests, tools; a from-scratch index
on all but one of 24 logical cores; Debug libraries with `projectindex.cpp` built /O2; two runs each, alternating):

| | format 9 (before CL-0) | format 11 | format 12 (now) |
|---|---|---|---|
| full index | 32.4 to 34.3 s (4 runs) | 34.9 to 36.0 s | 33.5 to 34.1 s (about +3%) |
| cache file | 8.60 MB | 11.41 MB (+33%) | 11.73 MB (+36%) |

CL-1 as built. **Update cost.** `CppClassProvider` no longer copies the whole index (`snapshotOf`) on each update:
`ProjectIndex` keeps reverse maps (by USR, by parent, by fact field, by outside class) and answers targeted queries
(`declarationsOf`, `membersOf(parentUsr)`, `memberFactsFor(fieldUsr)`, `outsideClass(usr)`), and the provider memoizes
them for one call. One buffer update of `DesignerView.h` (10 classes) on this repo, Debug libraries: building its types
from the index went from about 166 ms to 13 ms; the libclang parse of the buffer (about 1.1 to 1.3 s) is now all of it.

**Threading.** The `classmodel::Model` lives on the explorer's Symbols worker (one job at a time, a `ClassWork` held by
`shared_ptr`) and is never touched by the UI thread. A job applies the edited buffers (`ProjectIndex::updateFile` with
the text), updates the model (every file after a load, else the files re-read and the buffers), copies the changed
types into a copy-on-write `ClassSnapshot` (`id -> shared_ptr<const Type>`), builds the Symbols tree from the index and
the snapshot, and posts both. On the UI thread `ClassViewModel` (a `newui::Model`, owned by the explorer's view)
swaps in the snapshot and re-fires the changed ids as `onTypesChanged`, the Delegate form of `classmodel::Signal`.
Nothing parses on the UI thread. A buffer is taken 400 ms after typing stops (`WorkspaceInfo`'s unsaved text,
published by the editor after its own parse); a closed or saved buffer sends the file back to disk. The tree keeps its
open rows and selection by row names, so a row's name never carries counts or types (those are in its detail).

**Changed from the plan.**
- static / virtual / pure / override are text badges: the icon set has no overlays for them.
- Many is `*` (`owns *`), ASCII, not a glyph.
- Follow caret selects the row declared (or, for a method, defined) on the nearest line at or above the caret in the
  caret's file: the index keeps where declarations start, not where they end.
- Inherited members come from project bases only; outside bases (newui) are listed under Bases as one muted row each,
  with the rest of their recorded chain under them, not as members.
- Unsaved buffers come from `WorkspaceInfo`, which holds one at a time (the active C++ editor's); a second edited tab
  is picked up when it becomes active or is saved.
- The Classes only note counts the free functions and variables the filter would have shown.
- Opening a class opens its public and protected sections once (by row names); private stays folded. A section the
  user closes stays closed through rebuilds.
- The context menu has Go to Declaration, Go to Definition (methods with a definition, and class rows) and Find
  Derived Classes; no diagram or edit items yet.

**Found on the real IDE (format 13).** The explorer gave the index one root, the open folder, so `3rdparty/newui`
counted as the project although the explorer never indexes it: newui classes were project classes with no record, and
every newui field fell back to a plain "refers". `ProjectIndex::setRoots` now takes a folder-name test, and the
explorer passes the one it skips folders with (`3rdparty`, build output, dot folders), so those classes are outside
ones with their bases recorded. Also: the explorer indexes the sources of the build tree it reads (plus every header);
a `.cpp` that tree doesn't list (a stale `build/`) is not indexed, and its methods show "no definition".

CL-2 as built. **Pieces.** The document and its layout are standard-library code in `classmodel`
(`include/classmodel/diagram.h`): `DiagramDocument` (focus, view, and per class its id, qualified name, `outside`,
position when placed, folded bands), `parseDiagram` / `writeDiagram` (lex json5; a save rewrites the file's previous
text with `rewriteAs`, so comments and layout stay), and `DiagramLayout::placeNew` / `relayout`. `relationsOf(Type)`
moved out of `Model::relations` so a diagram computes edges from a published snapshot. The tab is a
`ClassDiagramEditor` (a `NativeEditor`, `DocumentType::ClassDiagram`) whose root holds a `ClassDiagramView`
(classdiagram.newui: the canvas host and a status strip), which adds a `ClassDiagramCanvas` (custom painted) that owns
the `ClassDiagramModel` (the document plus boxes, bands, rows and edges in diagram units). Rows are the Symbols view's
own (`memberRow`), so icon, shortened type and badges match it. Nothing in the file is a permission.

**Live updates.** The view subscribes to `ClassViewModel::onTypesChanged` and rebuilds from the snapshot; ids not in
the snapshot are looked up by qualified name and the box moves to the class found (written on the next save). While a
diagram is open it counts as a user of the `ClassViewModel` (`addUser` / `removeUser`), and the explorer then runs the
same Symbols job outside the Symbols view (after a load, after a buffer pause, and when the first diagram opens), so a
diagram follows typing with the explorer on Files.

**Changed from the plan.**
- Layout is greedy, not Sugiyama: each never-placed box, in document order with the focus and roots first, goes
  below a placed base, else right of a placed owner, else above a placed derived class / left of what it owns, else
  right of everything; then it moves along until it overlaps nothing. Placed boxes never move; Re-layout (canvas
  background menu) forgets every position.
- Edges are drawn only between boxes in the diagram. Outside classes join a diagram as external boxes only through
  Show in New Diagram / Add Related (the field targets of one level); bases outside the project get no box.
- Edge styles: inherits (solid, hollow triangle at the base), owns (filled diamond at the owner, accent), shares
  (accent), refers (muted), weak (dashed), ownership unknown (dashed, warning colour); every non-inheritance edge
  carries its badge and the field's icon and name. Straight lines; labels of edges between the same two boxes stack.
- «interface»: `TypeKind::Interface`, or only pure methods (constructors and destructors aside) and no data;
  «abstract»: any pure method; «struct» for structs.
- Semantic zoom has two levels: below 60% a box shows its name only.
- The status line is in the tab (count, plus a note for missing classes or past 50 elements), not the IDE's bar.
- Follow caret (the Symbols chip, shared through `ClassViewModel`): selecting a row moves the caret of an editor tab
  already open on its file, without switching tabs; double-click and Enter open it.
- Keyboard: Up/Down walk the selected box's header and open rows and continue into the next box that way;
  Left/Right go to the nearest box that way; Enter opens.
- Show in New Diagram and File > New > Class Diagram open an unsaved tab (marked modified) named `<Class>.ctdiagram`
  / `Untitled.ctdiagram` (numbered past files and open tabs with that name); nothing is written until it is saved: at
  that name, or through Save As for Untitled. Closed with no change beyond what the command made (automatic layout
  and moves to a class found by name aren't changes), it asks nothing and leaves nothing; Save All and a folder's
  saved tabs skip such tabs. Add to Diagram lists only the folder's `.ctdiagram` files on disk (skipping the
  explorer's skipped folders, up to 40). Dragging a class row onto a canvas uses an OLE text drag carrying the
  qualified name.
- Zoom and scroll are not in the file: the workspace's private state keeps them per diagram (the newest 200), read
  when the diagram is loaded and updated as they change. A file from before this still has a `view` key: it is used
  when the workspace has none for that diagram, and the next save drops it.
- A dragged box lands on whole diagram units (rounded, no grid snapping: a grid would make small nudges jump), so the
  file never carries fractions.
- newui: an `items` automation request and `View::automationItems` (what a custom-painted view draws), so GUI tests
  find boxes, bands, rows and edges.

CL-3a as built.
- **Buffers.** `WorkspaceInfo` keeps every modified editor's text (`unsavedTexts()`, path -> text); the Symbols job
  diffs it against what it last saw, so each buffer reaches the index and the model, and a saved or closed one goes
  back to the disk file.
- **Index (format 15).** Each symbol keeps its extent (`extentStart`/`extentEnd`, from the cursor's extent in the main
  file). Each file keeps its reference sites per usr: line, column, start and end offset, kind (read, write, call,
  type, other) and whether it is inside a macro. `ProjectIndex::referencesTo(usr)` lists them, buffers included.
  Writes are the left side of `=` and compound assignments, `++`/`--` operands, member initializers, and argument 0
  of an overloaded assignment or increment; an address taken (`&x`, `&C::f`) is "other". A reference written as a
  macro argument is placed where it is written; one inside a macro body is marked as in a macro. Found while
  building it: references inside macro expansions were never counted before (the main-file check said no to macro
  locations); they are now.
- **Snapshots.** The index keeps each file as an immutable shared version (an update replaces it), so
  `ProjectIndex::snapshot()` only copies the map of pointers.
- **Cost on this repo** (Debug build, 510 files with `ide/`, format 14 -> 15): cold index 23.2 s -> 24.0 s; warm
  1.04 s -> 1.05 s; cache 9.7 MB -> 13.2 MB (+35%); cache load 542 ms -> 644 ms.
- **Follow caret** picks the innermost row whose span (declaration or definition, in the caret's file) holds the
  caret line; a line inside no member's span leaves the selection alone. The diagram's caret-follow is unchanged.
- **Class edits** (`ClassEdits`, a `newui::Model` owned by `DocumentsController`). An edit is a label, the files
  with their ordered byte edits (UTF-8, as the planners count), the subjects (member ids) and the checks to run.
  Every file is planned before any changes, so an edit that doesn't fit one file changes none. It asks its owner for
  each file's editor (a query): the open tab, or one opened in the background (not selected, never saved). Each
  editor applies its part as one undo group, so Ctrl+Z in one editor takes back that file's part. "Undo Last Class
  Edit" (Edit menu, Ctrl+Z in a diagram or the Symbols view, the Symbols context menu) undoes every file. It uses
  the same "changed since" check as "Undo this turn" (now shared): a file back to its text before the edit (undone in
  its own editor) counts as undone and the rest are undone; a file changed any other way refuses the whole undo and is
  named in the status bar. An undone edit closes the background tabs it opened if they are back to the disk text.
  Up to 50 edits are kept. Each applied or undone file goes to the MCP edit observer: as the calling client's edit
  while an MCP tool runs, otherwise as the user's.
- **Edit diagnostics.** A check is a function from `EditCheckInput` to diagnostics (file, line, column, error or
  warning, message, member id). The input is fixed when the check starts: the text of the edited files and of the
  files its last diagnostics were in, a read-only `cpptools::IndexSnapshot` (`referencesTo`, symbols and extents,
  `declarationsOf`, `membersOf`) and the class model's `ClassSnapshot`, both views that don't change while it runs,
  and a cancel flag to poll. Checks run on one worker thread for the window's life, in order; a new edit's checks go
  first, and a check still running for an older edit is cancelled and queued again after it (the UI thread never
  waits on a check). Each applied edit's diagnostics stay until its checks come back empty or it is undone; several
  edits' coexist. They run again, after a 250 ms pause, when what they read changed: a buffer (any typing, a save), the
  index (each Symbols update, which follows disk changes too). An edit's re-run replaces only its own. They show as squiggles in the editors, first in Problems ("class edit"), and on the
  member's row in Symbols and diagrams (Error badge, "N errors", messages on hover). The only check is a test one:
  `test-marker` reports each `CLASS_EDIT_TEST_ERROR` in the edited text.
- **Test trigger.** Nothing in the UI makes a class edit before CL-3b: `--test-class-edit <json5>` (tests only)
  adds Edit > Apply Test Class Edit, which applies the edit the file describes with the test check registered.
- The document tabs expose their tabs to GUI tests (`items` on `documentTabs`: title, path, shown).

CL-3b as built.
- **Requests and back ends.** A view asks for an edit by ids (`MemberEditRequest`: access, move, toggle,
  initializer, comment, add field, add method, delete, implement, override). `ClassEdits::request` finds the type,
  picks the back end for its language (a type in a language with none: "classes in X can't be edited here yet"),
  has it plan the edit and applies it: one undo step, the edit observer, its checks. The seams are in §7.
- **C++ planners** (`cpptools_codegen`: `classbody.h`, `memberedits.h`). A token scanner over the class body (no
  clang parse: an isolated header loses members whose types it can't resolve) finds the labels, the members with
  the comments, attributes and macro lines above them, and trailing comments; out-of-line definitions are found by
  their qualified name. The planners return the files' new text; the back end makes one byte edit per changed file
  (common prefix and suffix dropped). Only the touched lines are formatted, with the file's `.clang-format`
  (`clang::format::reformat`, nothing when there is none or it says `DisableFormat`).
  - Access: a method moves to the end of the last section with that access, or a new one before `}`; its definition
    doesn't change. A field keeps its place with labels around it, as few as it needs (a label above it is reused, a
    label left with nothing under it goes, with its blank line); with Shift it moves like a method. Refused: "already
    public", a field declared with others (`int a, b;`).
  - Order: before or after a member of the same kind and access.
  - Toggles on the declaration and the definition (const on both; static drops const and `override`; virtual can't
    be static; `= 0` adds `virtual` when there is neither it nor `override`, and taken off it adds an empty
    definition). Refusals say why ("'draw' is pure (= 0): turn that off first").
  - Initializer: `0` is written ` = 0`, `{..}` and `= ..` as given, empty removes it. Comment: `// ` lines above the
    declaration (empty removes them).
  - Add field / method: in the band's access; a method gets an empty definition after the class's last one, in its
    style (or at the end of the file), `return {};` when it returns something; no source file: an inline body.
  - Delete: the declaration and the definition. Implement: one method, or every declared, undefined, non-pure
    one. Override: `override` declarations in the base method's access, definitions that call the base unless pure
    (unnamed parameters get names).
  - The source file is the one most of the class's methods are defined in, else a `.cpp`/`.cc`/`.cxx` beside the
    header.
- **Checks** (on the worker). Uses that lose access: each reference outside the class, its nested classes and its
  friends (in derived classes too when it went private), one error at the use and on the member's row: "'shapeAt'
  is private in Shape: used in useIt". Notes (warnings): a data member made public, the layout changed (a field
  moved or reordered: only when the field order really changed), an override's access now differs from the base
  method's, `virtual` removed while derived classes declare the method. A note lasts while it is true (or until the
  undo), like the errors.
- **Diagram.** Drag a member row onto another band (access; Shift: the field moves), or onto a row of its band
  (order, before or after by the half of the row it lands on). While dragging, the class's empty access levels show
  as bands at the end of the box (at the end, so nothing under the pointer moves). The row menu: Make public /
  protected / private, the five toggles (checked when on), Implement, Initializer..., Comment..., Delete; the band
  menu and its `+`: Add Field... / Add Method...; the class menu adds Implement All and Override (each base virtual
  method not yet overridden, or all of them). Keys: Alt+Up/Down (access, through public, protected, private, adding
  a section when needed), Alt+Shift+Up/Down (order), Delete. A member from a macro or an `#if` branch shows why in
  place of the menu ("Not editable here: it comes from a macro expansion: edit the macro").
- **Symbols view.** The same menu items (one shared builder, `MemberEditMenu`) and keys. A member row drags onto a
  section row (access; Shift moves a field) or a member row (order). Inherited rows aren't edited.
- **Fixed on the way.** Problems showed the class edits' diagnostics only after a build (its poll skipped them when
  the build hadn't changed); an editor's edit squiggles never showed when the index wrote the path with `/` and the
  tab with `\`; a diagram row's problems tip stayed up after the pointer left the canvas; the document tabs' test
  items had no position (a test clicking a tab always clicked the first). The GUI driver's drags take a Shift flag.

CL-3b follow-ups as built.
- **Delete check.** The uses of the deleted member outside its own declaration and definition (from `CodeIndex`,
  read when the edit is planned, with each use's line text) are errors at the use and on the class's row: "'shapeAt'
  was deleted from Shape: used in useIt". A use is found again by its line text (nearest its old line), so lines
  added above it move the error; a use whose line changed is gone. They last until the uses are gone, the class
  declares the member again, or the undo. `ClassEdit::reads` names the files the checks read besides the edited ones.
- **Compile check (C++).** For delete and the toggles that break callers (const off, static on, `= 0` on): libclang
  parses, with function bodies and the buffers as unsaved files (`Parser::diagnose`), the source file, the files that
  use the member (for `= 0`, those that name the class), nearest the header first, and the header; at most 20
  (`kMaxCompileFiles`), with a note when capped ("the compile check read 20 of 24 files (those nearest geo.h)"). The
  errors before the edit (the same files, the edited ones' old text, parsed once on the first run) are the baseline;
  an error is new when its file, message and line text weren't there before (counted, so a second copy counts). New
  ones are errors at their place and on the member's row (the class's for a delete, where a line the delete check
  already reports is left to it). Flags: `compileFlagsFor`, or the back end's flags provider (tests). CL-3c uses it
  for rename, type and signature.
- **Scanner vs index.** Before planning, when the index read exactly the header's current text
  (`CodeIndex::readText`: the index keeps a hash of the text it parsed, buffer or file), each of the class's fields,
  methods and nested types the index places in the body must lie inside one scanner item of the same kind and
  name (members from a macro or an `#if` branch are skipped). Otherwise: "can't edit Canvas safely: the class body
  didn't read as the index says, near line N", and nothing changes. A nested class with its own labels, a lambda in a
  default initializer, an enum class in the body and `#if` lines between members all edit correctly (tests).

CL-3c as built.
- **Index refresh before the scanner check (CL-3b follow-up).** When the index hasn't read the header's current text,
  `EditContext::reindex` asks the Symbols job to read that file now (`ProjectExplorer::indexNow`, on its own thread)
  and waits up to 250 ms (`ExplorerController::kIndexWait`). The check is skipped only when that times out. Project-wide
  edits do the same for every file that declares or uses what they change.
- **Hidden buffers.** Past 5 files not open (`ClassEdits::kHiddenAfter`), an edit changes them in hidden buffers. A
  hidden buffer (`HiddenBuffer`, follow-up below) is the file's text and the edits made to it, with no window or
  editor. It publishes its unsaved text like any editor, so the index, the class model, Problems and the "changed since" check see
  it unchanged. The strip above the editors reads "<label>: N files changed, unsaved", plus "(and M from K earlier
  edits)" and "; too old to undo" when those apply, and has Save all, Review... and Undo. Review is a modal dialog
  (`classeditreview.newui`) listing the files with a +/- line diff (TextDiff hunks). Opening a file makes its buffer
  that tab's document with its undo kept, which is what opening it any other way (explorer, MCP, Claude) does too.
  Save all also saves the open tabs those edits changed. A buffer whose text matches the disk again (after an undo or
  a save) closes itself. Closing the window, or opening another folder, asks once (Yes/No/Cancel), naming the edits. A
  file changed on disk under a hidden buffer is reloaded when untouched since the edit (and dropped from that edit's
  undo); otherwise the user is asked, once per edit.
- **Rename** (F2 in the diagram and the Symbols view, or "Rename (F2)" / "Rename Class (F2)" on the menu; an
  `InlineEditField` over the row, where Enter or clicking away commits and Escape cancels). It renames every
  declaration and reference `CodeIndex` has for the member. For a virtual method that includes its whole override
  family (the topmost base's slot and every override below it). For a class it also renames its constructors and
  destructor (`~` kept). Constructors and destructors can't be renamed on their own ("rename the class..."). File names
  are not renamed (the order's "only if asked" option isn't built). Refused, with the reason: a name that isn't an
  identifier or is a keyword; the same name; a member of that name in the class, a base or a derived class ("Circle
  already has a member named 'draw' (derived from Shape)"); a class of that name in the same scope. Listed as warnings
  and never changed: references inside a macro body ("not renamed: inside macro DRAW_ALL, geo.h:40"); a reference
  whose text no longer says the old name; whole-word uses in the folder's C/C++ files the index doesn't read ("not
  renamed: tool.cpp:2 isn't in the index (it may use 'shapeAt')"; at most 20 listed, scanning at most 2000 files);
  and (follow-up) whole-word uses in indexed files that no reference covers, such as a call through a template
  parameter ("may use 'shapeAt' (in a template?): geo.cpp:88"). A
  warning lasts while its line still holds the old name.
- **A field's type** ("Change Type" on a field, edited in place). Completion offers the project's classes and a fixed
  list of built-in and std types, matching the word being typed. This is not the text editor's libclang completion
  (see "Changed from the plan"). The declaration keeps `static`/`mutable`/attributes and the initializer. Between
  value and pointer, `.` becomes `->` (or back) at every use, with uses in macros listed. A class the new type names
  that the header can't see gets a forward declaration when a pointer or reference is all it needs, else an
  `#include` (`CodeIndex::reaches` walks the index's include graph; written after `#pragma once` / the includes).
- **Change Signature** (`changesignature.newui`: add, remove, move up/down; per parameter its declaration, default
  value and, for a new one, a value every call passes). It rewrites the declaration (defaults there only), the
  definition and every override's declaration and definition. At each call site a removed argument is dropped,
  arguments are reordered, and a new parameter's call value is inserted. A call that leaves out a defaulted argument
  an earlier kept one now comes after is listed, not changed. Refused: a new parameter with neither a default nor a
  call value; a parameter without a default after one with a default; a definition whose parameter count differs
  from the declaration's.
- **Compile check.** All three run CL-3b's compile check over the files they changed and the files with uses
  (sources nearest the header first). A rename reads up to 60 (`kMaxRenameCompileFiles`), type and signature up to
  20, with the capped note as before. Errors go on the class's row (the renamed class's new id for a class rename).
  Anything the edit couldn't reach shows as an error. For example, a body that still uses a removed parameter gives
  "use of undeclared identifier 'dy'", and a macro body that still says the old name gives "no member named
  'shapeAt'", placed in the macro where clang places it.
- **The planners** are `cpptools_codegen/projectedits.h` (rename sites, member access, call sites, includes and
  forward declarations) and `planFieldType` / `planSignature` in `memberedits.h`. The back end's `memberText` (which
  replaced `commentOf`) gives the views a member's comment, a field's type or a method's parameters as written.
- **Tests** (as committed; the follow-ups add more, listed there). Golden tests: `ProjectEdits.*` (12). Through the back end on a real index:
  `MemberEditBackend.*` (14 new): rename across files with one undo; macro report and compile check; collisions;
  override family; class rename with constructors and destructor; unindexed files; hidden buffers for 10 closed files
  (promote on open, undo closes them); background tabs at 4; value made pointer, with forward declaration or include;
  `.` to `->`; signature add/remove/reorder; and the index refresh. GUI: `ProjectEditGui.*` (4), the exit test: F2
  rename across three files from the diagram and one Ctrl+Z; Change Type to a pointer rewriting uses; the macro
  report in Problems; and a rename touching 11 files that aren't open, with the strip, its Undo, then Save all
  writing them.
- **Changed from the plan.**
  - Type completion is a class-name list, not the text editor's libclang completion. The editor's completion needs
    a translation unit and a caret in a file, and a type typed over a diagram row has neither.
  - "Rename the files too" isn't built.
  - Review shows a text diff, not the Claude panel's diff rows.
  - The exit test's Undo runs from the strip before Save all, not after it.
  - Not GUI-tested: Review, the close prompt and the disk-change rule. The last two are unit-tested instead:
    the rule is `ClassEdits::reloadHidden` (its question is the `onReloadAsked` query), and the close flow is
    `DocumentTabs::settleHidden` (`onHiddenSettleAsked`). `DocumentsController` answers both queries with message
    boxes. Tests: `HiddenBufferDiskRule.*` (5) and `HiddenBufferClosePrompt.*` (6).

CL-3c follow-ups (after 818ce0f).
- **Uses a reference can't see (renames).** libclang gives no reference for a call through a template parameter
  (`t.shapeAt()` with `t` a `T&`). After planning a rename, the back end scans files for whole-word occurrences of the
  old name that no planned site covers (`cg::uncoveredUses`, which tokenizes and skips comments and strings). Each is a
  warning, never changed: "may use 'shapeAt' (in a template?): geo.cpp:88". Inside a `#define` it says
  "(in macro M)", unless a site already reported that macro. Files scanned: for a member rename, those the index says
  declare or use the class or any of its bases, plus the files with sites; for a class rename, every indexed file
  (`CodeIndex::files()`). At most 2000 (`CppClassEditBackend::kMaxScannedFiles`). The warning lasts as the other
  rename warnings do. Side effect: a macro body that says the name but is never expanded is now listed too. Limit: a
  template in a file that never names the class or a base (it only sees `T`) isn't scanned for a member rename.
- **Change Signature, uses that aren't calls.** `&Shape::move` stored in a member pointer, or passed to `std::bind`,
  can't have its arguments rewritten. Each is listed at the use: "not changed: user.cpp:6 uses 'move' without
  calling it: its arguments can't be rewritten".
- **Hidden buffers at scale.** Measured by `ProjectEditGui.ARenameTouching200ClosedFilesAndWhatItCosts`: a member
  rename over 3 base files plus 200 generated use files, none open, in the Debug IDE.

  | | before the edit | 203 hidden | per hidden file | F2 + Enter to the strip |
  |---|---|---|---|---|
  | an editor per file (CL-3c) | 115 MB private, 685 handles, 31 USER | 3446 MB private, 28463 handles, 647 USER | 16.8 MB, 137 handles, 3 USER | 91 s (the UI thread stalled; the strip came up with no text) |
  | text + edits (now) | 115 MB, 685, 31 | 131 MB, 696, 36 | 78 KB (mostly the index and check reading the files, not the buffer) | 3.7 s |

  Before measuring, a quadratic path compare on the UI thread hung the IDE past 30 s at 203 buffers, with or without
  editors: each recheck looked up every file, and each lookup ran `lexically_normal` on every hidden path. `samePath`
  (DocumentTabs.cpp) now compares in place and normalizes only a path with a `.` segment or a doubled separator.
  A hidden buffer is now `HiddenBuffer` (a `NativeEditor` with no window): its text as loaded or saved, each
  edit in order, and the marks it was given. Opening the file (a tab from Review, the explorer, MCP or Claude: all go
  through `DocumentTabs::open`) makes the real editor, loads the file, replays the edits as its undo steps (or, if
  the disk text differs from what the buffer started from, sets the whole text as one step), then gives it the
  marks. If that fails, the file stays a hidden buffer. Undo from the strip works on the buffer's text as before.
  The order's condition held (a hidden editor per file is heavy), so this is the order's fallback as written; nothing
  else changed from it.
- **Tests.** Golden: `ProjectEdits.UncoveredUsesListWhatNoSiteCoversSkippingCommentsAndStrings`,
  `ProjectEdits.AMacroAlreadyReportedThroughASiteIsNotListedAgain` (14 in all). Back end:
  `MemberEditBackend.ARenameListsAUseThroughATemplateParameterAndKeepsItWhileItsLineDoes` (warned, then gone once the
  line is fixed by hand), `MemberEditBackend.ChangeSignatureListsUsesThatArentCallsAtTheUse` (member pointer and
  `std::bind`); the unindexed-files test now also expects the DRAW_ALL macro-body warning. `HiddenBufferText.*`
  (publish, replay into the editor with its marks, unpublish when discarded). GUI:
  `ProjectEditGui.ARenameTouching200ClosedFilesAndWhatItCosts` (prints the numbers above; checks the USER objects come
  back after Undo), using the driver's new `App::processUse()` (memory, handles, USER/GDI objects; links psapi).
  `ProjectEditGui.EightFiles...` now waits for the diagram row after Undo: the faster strip closes before the index
  re-reads the restored files. All unit suites pass (nativeeditcontrols 1231 + 2 skipped, cpptools_codegen 119); full GUI
  suites pass (codetools_guitests 89/89, guitest_tests 30 + 2 skipped).


CL-3d as built.
Everything below is a `ClassEdit` through `CppClassEditBackend`: applied at once, one undo step, the compile check
afterwards. It works the same in the diagram and in the Symbols view wherever that view has the element.
- **Template definitions in the header (bug fix).** `sourceFileOf` ignored templates, so Add Method, Implement, Override
  and "= 0 off" wrote a class template's (or a member template's) definition into the `.cpp`. The planners now decide
  placement themselves (`definedInHeader` / `definedInClass` in memberedits.cpp):
  - A class template, or a member template in any class, gets its definitions in the header: after the class, where
    its existing out-of-line definitions are (the `template <...>` lines, both of them for a member template in a class
    template, and the `Box<T>::` qualifier).
  - If the class has no out-of-line definitions yet, the body goes inside the class.
  - `MemberTarget::headerDefinitionLine` marks a definition after the class, so Change Signature, the toggles and
    Delete edit it in the header.
  - Override in a class template that derives from a template base names the base as written (`Base<T>::`).
- **Template parameters shown.**
  - `Box<T>` / `Grid<T, N>` appear in the Symbols view's class rows and the diagram's box header, the parameters in the
    template colour (`explorerTemplateColor`: #7b3fbf light / #BC8CFF dark, from the mockup; no theme role fits).
  - A field or return type that uses a parameter takes that colour too (`usesTemplateParameter`).
  - A member template reads `visit<U>()` with a "template" badge.
  - `classmodel::Method::templateParams` comes from the index (cache format 16).
- **Add Class in place** (replaces Â§5.5's dialog). Started from four places:
  - the diagram's **Add Class** button;
  - **Add Class** (N) on the diagram's background menu;
  - a double-click on empty space, or N;
  - **Add Class** on the Symbols view's namespace and folder rows (a name field over the row; a folder row puts the
    files in that folder).

  What happens:
  - The diagram shows a dashed box with `NewClass` selected and the namespace small above it: that of the nearest
    class, and clicking it changes it.
  - Enter or clicking away writes it. An ordinary class gets a `.h`/`.cpp` pair, as unsaved background tabs written
    on save, named after the neighbour's files (snake_case otherwise). Its `.cpp` is added to the CMake target through
    `cmakemodel::planAddSource`, and a refusal comes back as "CMake: <reason>". A class template gets the header only.
  - Escape on a box never named removes it and writes nothing.
  - A name that isn't an identifier, or is already taken in the namespace, keeps the field open with the reason under
    it ("'2d' isn't a C++ name.", "geo already has a class named Box.").
  - Until the index reads the new header, the box says "being added...".
  - **Move to Namespace.** The namespace of an existing box is edited by clicking the `geo::` prefix of its name.
    `cg::planMoveNamespace` renames the class's namespace block when the class is alone in it. In a shared block, the
    class gets a block of its own, with the old one closed and reopened around it. `old::Name` is rewritten to
    `new::Name` at the class's references. Unqualified uses outside the old namespace are left for the compile check
    to report.
  - **File names follow the class name until the files are first saved.** Renaming the class then moves each unsaved
    file named after it: the old buffer is removed and the new one created, in the same undo step, together with the
    `.cpp`'s include of the header and its CMake line. Once saved, the files keep their names (CL-3c's rename).
- **Template parameters from the box.** A `<>` at the top right of the header opens a menu: Add type parameter
  (`typename T`, the next free letter), Add value parameter (`int N`), Not a template.
  - A new parameter's name field opens over it. Clicking a parameter renames it, with its uses in the class.
  - Making a class a template moves its out-of-line definitions from the `.cpp` into the header. If that leaves the
    `.cpp` with nothing but scaffolding, the same edit takes it out of the build and deletes it.
  - Not a template does the reverse: the definitions go to a new `.cpp` beside the header, which is added to CMake.
    It is refused while the members use the parameters.
- **Member templates.** A `<>` on each method row toggles `template <typename U>`, on the declaration and the
  definition, placed as above. It is refused while the method uses U. U is then offered in that member's type lists.
- **Inline type editing.** Clicking a field's type, or a method's return type, edits it in place. The list offers, in
  order:
  1. the class's parameters;
  2. the member template's own;
  3. "New template parameter X", which adds X to the class (making it a template under the rules above) and uses it,
     all in one edit;
  4. the project's classes and common types.

  The list narrows to what is typed. A field's type goes through CL-3c's Change Type, a return type through the new
  `ReturnType` op. The type is part of the row, so a press on it still selects, drags and F2s the row. It opens for
  editing on a slow second click on the selected row, as Explorer's rename does: a key, another click or a
  double-click within the double-click time cancels it. The first full GUI run caught this, when five existing
  tests' row presses opened the type editor.
- **Inline parameter editing.** The selected method shows its parameters as chips, `( type name = default x ... + )`:
  - click a type to change it (the same list; Change Signature with the parameter retyped and its default kept);
  - click a name to rename it (declaration, definition and uses in the body; a name already taken is refused);
  - x removes a parameter (its argument is dropped at every call);
  - + adds one, typed as `double scale = 1.0`. After a parameter with a default, a default is required. Adding one
    without a default applies at once, and each call that doesn't pass it is left for the compile check to report.
  - The Change Signature dialog stays, for reordering and for giving a value to pass at every call.
- **Changed from the mockups.**
  - The chips show only under the **selected** method row, as a strip over the rows below it. Rows keep `name()` and
    the signature detail.
  - The diagram had no toolbar, so **Add Class** is a button in the diagram's status strip.
  - The namespace of an existing box is its name's `geo::` prefix, not a separate label.
  - "binds T = Shape" edge labels aren't built.
  - Changing a return type doesn't update overrides; the compile check lists them. A parameter type change does
    update overrides.
  - A class with no members shows an empty public band, so its `+` can add the first one.
  - Undoing Add Class after its files were saved deletes them (they must be unchanged since).
- **Also fixed on the way.**
  - Up/Down never reached an `InlineEditField`'s completion list: arrow keys go to the focused view through
    `syncCallFirst`, and the TextField's own handler took them first. newui's `TextField` gained `onKeyPreview`,
    which runs before the field's own handling, and the field's Up/Down/Tab/Escape use it.
  - `ProjectExplorer` now indexes an unsaved C++ buffer for a file that isn't on disk yet, and drops the file when it
    is closed unsaved.
- **New plumbing.**
  - `ClassEditFile::Kind` {Edit, Create, Remove}, applied in the order creations, edits, removals. Undo closes created
    tabs, and recreates a removed file on disk (or as an unsaved buffer if it was never saved).
  - `ClassEdits::onNewEditorWanted` (`DocumentTabs::openNew`, unselected) and `onProjectWanted` (the CMake model and
    the root, from the explorer).
  - `onMemberEditNow` on the canvas, the diagram view and the explorer: a query that applies the edit and returns the
    refusal, so in-place fields can stay open with the reason.
  - `MemberEditRequest` gained `scope`, `folder`, `nearClassId`, `text2`, `index`, `addTemplateParameter` and
    `callsMayFail`.
- **Tests.**
  - Golden (cpptools_codegen):
    - `TemplateDefinitions.*`
    - `TemplateEdits.*`: make a template, add or rename a parameter, Not a template and its refusal, member template
      on/off and its refusal, return type, parameter rename, retype keeping the default, Move to Namespace (alone,
      global and back, shared block, qualified definitions)
    - `NewClass.*`
  - Back end, apply and undo = identical bytes (nativeeditcontrols): `ClassEditsCl3d.*` (13). They cover Add Class,
    its refusals, a template, a folder, the CMake line, the emptied `.cpp` deleted and out of the build, Not a
    template, parameters added and renamed, member template plus return type to a new parameter, parameter rename
    and add without a default, parameter retyped to a new template parameter, Move to Namespace with a qualified use
    elsewhere, and renaming a new class before it is saved.
  - Also: `ClassEditFiles.*` (created and removed files), `ExplorerClassTemplates.*` and the classprovider asserts.
  - GUI: `Cl3dGui.AddClassTemplatesAndParametersFromTheDiagramAndCtrlZStepsBack`, on a real configured CMake project.
    Add Class, Widget, Enter (files and CMake line written and saved); `<>` Add type parameter (header only, the
    `.cpp` gone from disk and CMake); Add Method from the band's `+`; the first parameter's type set to T from the list
    (Down, Enter); a parameter renamed; `double scale = 1.0` added; one removed; the method made a member template.
    Then a slow click on the selected row's type opens it with `void`, and Escape writes nothing. The header matches
    the golden text, and each Ctrl+Z steps back to the previous header, the last one removing the class and its
    files.
  - All unit suites pass: nativeeditcontrols 1247 + 2 skipped, cpptools_codegen 148, cpptools 120, newui 2153.
    Full GUI suites pass: codetools_guitests 90/90, guitest_tests 30 + 2 skipped.

CL-3d follow-ups (after 9cf1f47).
- **A return type changes in every override.** ReturnType goes through the virtual family, as a parameter type change
  does: the slot above and each override, in their own classes' files, in the one edit. An override that returns
  something else now (a covariant `Circle* clone()`) refuses the edit with the reason ("Circle::clone returns Circle*
  (covariant): it wouldn't follow 'const Shape*'").
- **Move to Namespace follows usings** (`moveUsesInFile`, memberedits.h):
  - `using old::Name;` becomes `using new::Name;` (`using ::Name;` to the global namespace). The index gives a
    using-declaration no reference site, so these are found in the text.
  - A bare use that the file itself makes visible becomes `new::Name`: inside `namespace old { }`, or after the file's
    own `using old::Name;` or `using namespace old;`.
  - A bare use that depends on a `using namespace old;` the file doesn't hold (one in a header it includes) is left
    for the compile check. It is listed as a warning at the edit: "not changed: unseen.cpp:2 names Box through a
    'using namespace geo' it doesn't hold: it needs shapes::Box".
  - The `using namespace old;` line itself stays.
- Tests: `TemplateEdits.MovedUsesFollowUsingDeclarationsAndDirectivesTheFileHolds`;
  `ClassEditsCl3d.AReturnTypeChangesInEveryOverride`, `AReturnTypeIsRefusedWhereAnOverrideIsCovariant`,
  `MoveToNamespaceFollowsUsingsAndListsWhatAHeadersDirectiveHides`.

CL-4 as built.
Everything is a `ClassEdit` through `CppClassEditBackend` (applied at once, one undo step, the compile check after),
from the diagram and, where it has the element, the Symbols view.
- **Code generation** (std only, cpptools_codegen):
  - `RelationShape` (ownership Value / Unique / Shared / Weak / Refers; count One / Optional / Many / Keyed; target;
    key; container; component). `relationType` writes a shape, `relationShapeOf` reads a type back (changing one part
    keeps the others: a `std::list` stays a list), and `relationFieldName` gives `shape_` / `shapes_` / `boxes_` /
    `entries_`.
  - `shapeForChoice` maps the §4 choices to shapes. A newui component owned is `T*`, many of them `std::vector<T*>`.
  - `planOwnershipUses` is §5.3's table at the uses:
    - `.` <-> `->` between value and pointer;
    - make_unique <-> make_shared where it is created (`=`, a constructor's `(` / `{`, `.push_back(`,
      `.emplace_back(`, `.reset(`, `[key] =`);
    - `new T(args)` becomes `std::make_unique<T>(args)` when a raw pointer becomes owning;
    - `.lock()` added for shares -> weak (not on assignment, construction or a weak_ptr member call) and dropped for
      weak -> shares;
    - an error at a creation that owns -> refers leaves unowned;
    - a warning at a `delete` of what the field now owns, or, with `removeDeletes` (the "owns (raw)?" fix), the
      `delete` statement goes.
  - `planUsesThrough` rewrites a moved member's uses through a field: `path_` -> `document_->path_`,
    `c.path_` -> `c.document_->path_`. A use qualified through the old class, or one in a macro, is listed.
  - `planAddBase`; `copyOfMember` + `planPutMember` (the declaration lines with their comment, reindented; the
    definition requalified at the target's place in its `.cpp`).
- **Back end**, three new ops:
  - `AddRelationship` writes the field (private), plus the include, or a forward declaration where a pointer is
    enough (`withHeadersFor`, factored out of Change Type). A component gets `T* name_` plus
    `name_ = createOwned<T>();` at the top of the class's constructor, or `= createOwned<T>()` on the declaration when
    the class defines no constructor in its `.cpp`.
  - `AddBase` adds the base and its include. It is refused when the base derives from the class.
  - `TransferMember` does `pull`, `push`, `move` or `copy`. Pull and push are refused without the inheritance. A move
    reaches the target through a field of the source that holds one of it (the rule table's reading, else the field's
    type), or adds the field named in `text2` first.
  - Change Type now runs the ownership rewrite, so every ownership or multiplicity change is a Change Type: the menu
    is only the way to pick the type. Shares -> weak warns when no other field holds a `shared_ptr` to the target.
- **The diagram:**
  - Pressing within 7 units outside a box's outline and dragging draws a relationship. A dashed arrow follows the
    pointer, and the box under it is outlined in the selection colour.
  - A header dragged onto another box does the same: the box goes back where it was and the chooser opens.
  - To empty space, Add Class in place opens there first, and the chooser follows once the new class is indexed.
  - The chooser (opened with its first item highlighted, so Enter takes it) lists each kind with the member it
    writes. The name field then opens with the name offered; Keyed asks for the key type (`std::string` offered)
    first.
  - A field row's relationship badge and an edge's label open the §5.3 menu.
  - A member row dragged onto another box outlines that box. The drop opens a chooser with only what fits: Pull up or
    Push down (when related by inheritance), Move, Copy.
  - Move with no field to go through is "Move to X...". Its second menu asks how to reach X (owns by value,
    owns (unique_ptr), shares, refers), each showing the field it adds.
- **Add Class "+" (asked for after CL-4):** a round "+" at the canvas's top-right corner, fixed while the diagram
  scrolls and zooms (tooltip "Add Class (N)"), starts Add Class in place like the status-strip button. GUI test
  `Cl4Gui.ThePlusAtTheCanvasCornerStartsAddClass`.
- **The Symbols view:** a field's row menu has an Ownership submenu (the same items), and a click on the badge cell
  opens it.
- **Changed from the plan:**
  - Inherits from doesn't ask for the access (public).
  - The §5.3 menu's Keyed writes `std::map<std::string, ...>`; the type can be edited afterwards.
  - Move's second step leaves out weak (nothing can be reached through a `weak_ptr` without `.lock()`), and its field
    name isn't editable.
  - No standard headers are added (`<memory>`, `<vector>`, `<map>`), only the project's.
  - The generating side uses the built-in rules: `.codetools/classview.json5` still only changes classification, so
    a project that prefers `QList` can't change what is written yet.
  - Value <-> pointer doesn't add §5.2's layout note.
  - Shares -> owns (copies of a `unique_ptr`) and one <-> many (uses to rewrite by hand) rely on the compile check
    rather than checks of their own.
  - Moving a member doesn't carry the includes its type needs, and a section left empty keeps its blank line
    (Delete's behaviour).
  - A member defined after a class template's body, or a method moved to a class with no `.cpp`, is refused.
- **Fixes along the way:**
  - Change Type reads the class's own `.cpp` again and counts whole-word uses there that the index hasn't linked yet.
    A field drawn a moment ago had no uses in the index, so its `make_unique` wasn't rewritten.
  - newui `ContextMenu::setFirstHighlighted` (posts a Down before the menu's loop starts).
  - guitest: `drag(..., settle)` for a drop that opens a menu, and `chooseContextSubmenuItem`.
- **Tests:**
  - cpptools_codegen: `Relationships.*` (7: every choice's type, types read back, owns <-> shares, shares <-> weak,
    owns -> refers, refers -> owns and the raw fix, value <-> pointer) and `RelationEdits.*` (3: add base, a field
    moved with its comment, a method moved with its definition and copied as a declaration).
  - nativeeditcontrols, apply and undo = identical bytes: `ClassEditsCl4.*` (8: has many owned with its include,
    every other kind, inherits and its refusal, owns -> shares through Change Type, the raw fix, a move adding a
    relationship, a move through an existing field rewriting calls, pull up / push down / copy).
  - GUI: `Cl4Gui.DrawARelationshipChangeItsOwnershipMoveAMemberAndUndoEach`, on a real configured CMake project:
    - Has many (owned) drawn from Canvas's edge to Shape writes `std::vector<std::unique_ptr<Shape>> shapes_;`,
      `#include "shape.h"`, and the edge appears;
    - Shares from the field's badge rewrites `make_unique` in `canvas.cpp`;
    - `path_` dropped on Document, "Move to Document...", Owns (unique_ptr) adds `std::unique_ptr<Document> document_;`
      and rewrites the use as `document_->path_`;
    - each Ctrl+Z undoes one edit.
  - All unit suites pass: nativeeditcontrols 1258 + 2 skipped, cpptools_codegen 159, cpptools 120, newui 2153, and
    the rest unchanged.
  - Full GUI suites: codetools_guitests 90 of 91, guitest_tests 30 + 2 skipped. The one failure,
    `CodetoolsClaudeGui.ATurnThatChangedFilesSaysWhichAndCanBeUndone` (Claude panel, fake sidecar), passed run on its
    own.
  - Not GUI-tested: the Symbols badge click, a drop to empty space, a header dropped on a box, Keyed's key field,
    pull up / push down from the diagram.

CL-4 follow-ups (after 438bd8d).
- **Standard headers.** Relationship edits, Change Type and the ownership changes add the standard headers their types
  need (`cg::standardHeadersFor`: `<memory>` for unique_ptr/shared_ptr/weak_ptr, `<vector>`, `<map>`, `<list>`,
  `<optional>`, `<string>`, `<unordered_map>`, `<set>`, `<array>`, `<functional>`, `<variant>`, `<cstdint>`...) when
  the file doesn't include them itself. `cg::withSystemInclude` sorts each into the file's first block of
  `#include <...>` lines. With no such block, a new one goes right under `#pragma once` (else after the last
  `#include`, else at the top), with a blank line before the project includes.
- **A moved or copied member brings what its type needs** to the target's header: the project include, a forward
  declaration where a pointer or reference is enough, or the standard header (`withHeadersFor` on the declaration).
- **The flaky Claude-panel test** (`CodetoolsClaudeGui.ATurnThatChangedFilesSaysWhichAndCanBeUndone`). The cause:
  - The panel's context chips were refreshed by a 700 ms poll.
  - When a turn's edit opened a file, its chip turned up at the next tick, which could come after the turn row. The
    input area grew and the Undo button moved.
  - In the failing runs the click landed on `claudeChip.document`. A temporary log of root-view presses showed it; it
    happened about 2 times in 15, also with the test run alone.
  - The fix: the chips refresh when the active tab changes (`onActiveSourceChanged`) and when a turn ends, so the
    layout settles with the turn row. The test passed 20 out of 20 alone, and two full runs follow below.
- Tests: `StandardHeaders.*` (3, cpptools_codegen); `ClassEditsCl4.AMovedMemberBringsWhatItsTypeNeeds`,
  `ChangeTypeAddsTheStandardHeaderItNeeds`; the CL-4 goldens updated for the headers.

CL-5 as built.
The tools are on the IDE's MCP server and go through the same `ClassEdits` and back end as the views. A call's edits
are exact, applied at once (not saved), one undo step a call, reported to the edit observer (so they are in the turn
summary and Undo this turn reverts them) and named on the panel's row.
- **`ClassTools.h/.cpp`** (nativeeditcontrols_core, which now links `mcp`). These are plain functions over a
  `ClassSnapshot`, unit-tested with the real back end and index.
  - `findClasses`, `describeClass` and `describeRelations` are the read tools.
  - `runClassEdit` turns each operation into a `MemberEditRequest`, applies it, and reads the model again before the
    next operation. A class is found by its qualified name, or by its plain name when only one class has it. A member
    is found by name, plus `signature` for an overload.
- **One undo step a call.** `ClassEdits::beginGroup` / `endGroup(label)` / `cancelGroup`:
  - Each operation is applied as usual, so the next one plans on its result, but nothing is reported.
  - `endGroup` merges them into one history entry (each file keeps its first `before` and last `after`), runs their
    checks together on the result, and reports once (`onApplied`).
  - `cancelGroup` undoes them, unreported.
  - The undo label is "Claude: " followed by each operation in words.
- **Reading the model between operations.** `ProjectExplorer::classesNow(buffers)` brings the class model up to date
  on the UI thread, with the operation's changed files read from the edit itself. The unsaved texts would come later:
  the editor publishes them after its background highlight pass.
- **The tools** (`ide/McpClassTools.cpp`):
  - `class_find {filter, limit}`, `class_info {class, inherited?}`, `class_relations {class, depth}` as the order
    describes; class_info also lists the problems the last edit's checks found.
  - `class_edit {operations[], waitSeconds?}` has every operation the UI has, with the names in its tool description.
    It is applied on the UI thread; the pipe thread then waits (default 30 s, at most 120) for the edit's checks.
  - The answer: `summary`, `undo`, the operations in words, the files, and `diagnostics` (file, line, column,
    severity, message). When the checks are still running it adds `checksRunning: true` and says so.
  - A refusal: "operation 2 (rename): Shape has no member perimeter; the operations before it were taken back;
    nothing was changed".
  - `diagram_edit {path, operations[]}`: add, add_related, remove, fold, move, relayout. All are checked before any is
    applied. The diagram change goes to the edit observer, and `ClassDiagramEditor::replaceDocumentText` (new) lets
    Undo this turn restore it.
- **Policy, path table, approvals:**
  - class_find, class_info and class_relations are read-only; class_edit and diagram_edit are standard.
  - diagram_edit has a `path` (in `mcp::pathArguments` and `fileToChange`, so the outside-folder question applies).
    class_edit names no file: it changes only the folder's classes.
  - The panel allows all five without a card, like designer_edit.
- **Panel rows.** While a call runs, the row says what its input asks for. Once it is done, the answer's `summary`
  ("Added field shapes_ (has many Shape, owned) to Canvas; Made Shape::area virtual", "Renamed Canvas::count_ to
  items_ (2 files)"). It is read from the content blocks the sidecar passes on, and still found when the sidecar cut
  the answer short.
- **The bob seam.** Each operation goes to the back end for its type's language (`ClassEdits::request`). A language
  with none gets "classes in bob can't be edited here yet", named as that operation's refusal.
- **Changed from the plan:**
  - The tool rows' words come from the answer, so the row shows the field's real name and "(N files)".
  - `remove_template_parameter` removes only a class's only parameter (as Not a template). Removing one of several is
    refused with that reason: the back end has no such edit yet.
  - add_relationship writes a private field, as the diagram does.
  - class_edit asks no question: its files are the open folder's classes, and the path gate has no path to check.
  - The class model is brought up to date on the UI thread for each operation. That is quick for a folder whose
    classes are already read, but the first read of a large folder blocks for a moment.
  - `fieldShape` / `withOwnership` were moved out of the Ownership menu, so set_ownership writes exactly what the menu
    writes. A field whose target is written unqualified now counts as holding a class too.
- **Fixes along the way:**
  - add_relationship through a request with no access wrote a public field. The tools set private; the views always
    did.
- **Tests:**
  - nativeeditcontrols, the real back end and index: `ClassTools.*` (5):
    - two operations make one undo step, reported once, and one undo restores the bytes;
    - a refused operation (missing member, then a planner's cycle refusal) changes nothing and is named;
    - an operation plans on the ones before it (add a field, rename it, rename another across 2 files);
    - set_ownership;
    - the read tools' JSON.
  - claudepanel: the class rows' words, and a class_edit row taking its answer's words (whole, and cut short).
  - cppdebug_tests: `McpPolicy.ClassToolsReadOrEditLikeDocuments`; the path table test covers diagram_edit.
  - GUI, fake sidecar (`classes` scenario), real IDE: `CodetoolsClaudeGui.AClassEditIsOneUndoStepInTheTurnAndUndoThisTurnRevertsIt`:
    - class_find and class_info return the model once the folder is indexed;
    - a call adding "has many Shape, owned" to Canvas and making Shape::area virtual changes 2 files (turn summary),
      writes the field with `<memory>` and `<vector>`, and its row says it in words;
    - the answer on the row carries one undo label for both operations and its diagnostics;
    - Undo this turn restores both files;
    - the same call again is taken back whole by one Edit > Undo Last Class Edit;
    - a call whose second operation is refused changes nothing and its row names operation 2 and why.
  - All unit suites pass: nativeeditcontrols 1265 + 2 skipped, cpptools_codegen 162, cpptools 120, newui 2153,
    claudepanel 116, cppdebug 77 + 1 skipped, the rest unchanged; checkViewOwnership clean.
  - Full GUI suites, run twice as asked: codetools_guitests 93/93 both times (the formerly flaky test included);
    guitest_tests 29 + 3 skipped. The third skip is the two-monitor DPI test, which needs two monitors at 100%.
  - Live with the real Claude: not run here, because a real turn uses the user's Claude subscription (never billed by
    accident). The prompt to try is "Give Canvas a list of shapes it owns, then make Shape::area virtual".

CL-6 as built (2026-12-24).
- **Where the classes come from** (since 2026-12-25 from `BobService`, the analysis the tabs use too: "bobTooling as built" in
  ide-bob-plan.md; what follows is how it was). `BobClassesController` (ide) ran a `bobc --serve` of its own with every `.bob` file
  of the folder open, the tabs' unsaved text over the disk's, so modules see each other's types without a build. It
  starts when Symbols or a diagram first wants classes, and only if the folder has `.bob` files. The tabs' server
  (`BobLanguageController`) is unchanged; both find bobc through `bobServeSetup` (ide/BobServe).
- **Request.** `BobServer::classes`, asked for a file whenever its diagnostics arrive (bobc pushes them again for the
  importers of a module that changed). While a file has a syntax error (`parse.*`, `lex.*`) its last clean answer stays.
- **Into the model.** `bobclasses::toModel` makes the `Type`s, `ProjectExplorer::provideTypes(language, byFile)` hands
  them to the class job. Symbols shows them under module and namespace. Three bands, public, readable (fields anyone reads and
  only the class changes; since 2026-12-27) and private (one for a record or protocol). A message without a body shows as abstract. Ids are module + namespace + name: two programs with the same unit name and class name collide.
- **Rules.** `RuleTable::bobDefaults()`; a section `bob` in `.codetools/classview.json5` overrides it. A type is spelled
  for the table as its containers (`array`, `fixedArray`, `set`, `dictionary`, `hashtable`, `pointer`, `slice`, `port`,
  `task`), `?`, then the kind of the name (`class`, `protocol`, `record`, `enum`) or `weak` / `unowned`. `lookThrough`
  lets a holder reach the class inside a container (`pointer to: (array of: Shape)`). An unresolved type draws no edge.
- **Edits.** `BobClassEditBackend`: make public / readable (fields) / private, delete, add field, add message, planned on bobc's answers for
  exactly the file's text (refused while it has a syntax error). A comment above a member goes with it; an emptied
  section goes. `ClassEditBackend::supports(op)` lets the views leave out what a back end can't do. A message in an
  `extends` block can't be made private (bob allows no sections there).
- **Checks** are bobc's: the errors of the edited file, its importers and what they import, after minus before.
- **Unsaved text.** `CppEditor` publishes a bob tab's text to `WorkspaceInfo` after the colors pass (C++ does it after the
  libclang pass, which bob has none of): that is how typing and class edits reach the class view.
- **Rename** (2026-12-27): types, fields and messages, by bob's own rename (`BobService::renameNow`), the one the editor's F2 uses.
- **Not built for bob:** change type or signature, ownership menu, drawing a relationship, transfer, reorder,
  comments, Add Class.

## 9. Open questions

1. Whether the Symbols view and diagrams include classes from outside the open folder (system and third-party headers):
   proposed as an off-by-default toggle, shown read-only.
2. The project ownership rule for newui components (§4): how far the planner's same-file check goes before
   `cppowners.py`-style analysis is needed.
3. Diagram layout algorithm: a simple layered (Sugiyama-style) layout first; whether to keep a library for it.
4. How fast the background checks after an edit (uses that lose access, copies of a pointer) are on this repo, and
   whether they need the index's reference data (find-references) to be warm first.
5. Whether "owns (raw)?" inference should look beyond the class's own `delete`s (helpers that delete, custom
   deleters) before CL-4.

## 10. Research behind the notation

- UML's visual symbols were chosen by expert consensus rather than evidence, and an analysis against
  evidence-based notation principles found serious flaws, mainly symbols that differ too little to tell apart
  (Moody and van Hillegersberg, 2009). Hence edges coded three ways (§3.2).
- UML's hollow diamond (aggregation) has no semantics beyond a plain association; Rumbaugh called it a "modeling
  placebo" (Fowler). Hence no hollow diamond.
- Diagram size hurts comprehension more than layout quality does, and layout matters more as diagrams grow; about
  20 to 60 elements is a practical limit (Störrle, 2014). Hence focused diagrams and the 50-element warning.
- Layouts based on design meaning beat layouts based only on graph aesthetics (Andriyevska et al., 2005; Yusuf et
  al., 2007). Hence layout by meaning.
- Developers mostly draw informal boxes and arrows, rarely UML; Microsoft's Code Canvas work found developers formed
  a reliable spatial memory of a code map, and used semantic zoom (DeLine et al., CACM). Hence stable positions and
  semantic zoom.
- Drag-and-drop refactoring was about 3× faster to configure than menus and dialogs, up to 9× for Move Method, and
  preferred by participants; wrong drop targets and gestures with several meanings were its problems (Lee, Chen and
  Johnson, ICSE 2013). Hence the cross-class drag, the drop highlighting, and the chooser for ambiguous drops.
- Refactoring tools are seldom used (11% by Eclipse developers, 9% by Mylyn developers), and fear of breaking code is a
  main reason (Murphy-Hill, Parnin and Black; Kim et al.). Hence edits that apply at once, show their consequences
  as diagnostics and undo cleanly, rather than dialogs.
