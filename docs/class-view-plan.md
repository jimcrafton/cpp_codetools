# codetools++ IDE: class view and class diagrams

Status (2026-12-19): planning only. To start after C-6 (Designer tools for Claude). Decided 2026-12-19 with the user:
- All four parts: **browse and navigate**, **edit code from it**, **class diagrams** (with relationships, including
  "a collection of" a class), and **Claude tools** over the same model.
- **C++ first, on a language-neutral model**, so bob plugs in later through its own provider (after milestone 3's
  B-3, `bobc --serve`).
- bob editing goes ahead separately as B-0 to B-2 (`ide-bob-plan.md`), then B-3.

Phase ids are **CL-n**, to stay clear of the `CV-nn` ids in `c++code-viz-plan.md`.

## 1. Principles

1. **The code is the source of truth.** The class model is rebuilt from the code; nothing about a class is stored
   anywhere else. A diagram file stores only *which* classes it shows and where, never their members.
2. **Every edit is a code edit**, made by the existing codegen planners (`cpptools_codegen`: class, field and method
   insertion, method builder) into the open editors, so it is visible, undoable, and goes through the same MCP edit
   observer as any other edit (turn summary, "Undo this turn").
3. **Relationships are derived from member types**, by a per-language, per-project rule table. Drawing a
   relationship in a diagram is a way of *adding a member*, using the same table backwards.
4. **One model, three views:** the class browser panel, diagram documents, and the Claude tools all read and edit
   the same `classmodel`, so they can't disagree.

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

struct Field  { std::string name; TypeRef type; Access access; bool isStatic = false; SourceRange decl; };
struct Method {
    std::string name, signature;          // "draw(Canvas &) const"
    TypeRef returns;
    Access access;
    bool isStatic = false, isVirtual = false, isPure = false, isOverride = false;
    SourceRange decl;
    std::optional<SourceRange> definition;   // missing: declared, never defined
};

struct Type {
    std::string id;                       // stable across rebuilds (C++: the USR)
    std::string name, qualifiedName;
    TypeKind kind;
    std::string language;                 // "c++", later "bob"
    std::vector<std::string> templateParams;
    std::vector<std::string> baseIds;     // resolved bases; unresolved ones kept as text in baseSpellings
    std::vector<std::string> baseSpellings;
    std::vector<Field> fields;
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

struct Relation {
    std::string fromId, toId;
    RelationKind kind;
    Multiplicity multiplicity;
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
per field, the type spelling, the canonical type and, for each template argument, the USR of the class it names;
per method, its signature, access, `virtual`/pure/`override`/static, and declaration and definition locations.
The index cache format gets a version bump. Template classes show their parameters; members typed by a template
parameter have no `targetId`.

## 3. Views

### 3.1 Class browser (a panel, left dock beside the explorer)
- Tree: namespaces → classes → *Bases*, *Derived* (lazy), *Fields*, *Methods*. Icons show access, static, virtual,
  pure, override; a method without a definition is marked (projectindex already finds these orphans).
- Filter box (name, with the explorer's fuzzy matching), and toggles: show inherited members, show non-public,
  only classes in the open folder (not system or third-party headers).
- Click: go to the declaration; Alt+click (or the context menu): the definition. "Find derived classes",
  "Show in diagram", "Add to diagram".
- Follows the editor: the class at the caret is selected (setting, on by default).

### 3.2 Class diagrams (documents)
- File > New > Class Diagram creates `<name>.classdiagram.json5` in the folder; it opens in a canvas tab (newui
  views, like the Designer's canvas). It holds only the classes shown (by id and qualified name, so a renamed class
  can be found again), their positions and collapsed state, and the view (zoom, scroll). It's an ordinary project
  file, meant to be committed, like a `.newui`.
- Boxes: name and stereotype (`«struct»`, `«interface»`), then fields and methods, each section collapsible; access
  marks (`+ - #`), and types as written, shortened (`vector<unique_ptr<Shape>>`).
- Edges, UML notation: inheritance (hollow triangle), composition (filled diamond at the owner), shared (hollow
  diamond), reference (open arrow), weak (dashed open arrow). Multiplicity at the far end (`1`, `0..1`, `*`, `key → *`),
  and the member name on the edge.
- Adding classes: drag from the class browser, or "Add related" on a box (bases, derived, everything it uses).
  Layout: a layered automatic layout (inheritance flows up), then free dragging; "Re-layout" on demand.
- When the code changes, the diagram updates live. A class that disappeared is shown greyed with "not found" and can
  be removed or re-pointed. A member edit in the code moves nothing on the diagram.

## 4. Relationships: the rule table

One table per language and per project, in `.codetools/classview.json5` (shared: it describes the project's coding
style, not a permission), with built-in defaults. It is read both ways: **classify** a member type into a relation,
and **generate** a member type for a relation the user draws.

Default C++ rules (first match wins, applied to the wrappers from the outside in):

| Member type | Relation | Multiplicity |
|---|---|---|
| `T` (by value), `std::optional<T>` | Composes | One / Optional |
| `std::unique_ptr<T>` | Composes | One (Optional when it may be null) |
| `std::shared_ptr<T>` | Shares | One |
| `std::weak_ptr<T>` | Weak | One |
| `T*`, `T&`, `const T&` | RefersTo | One (pointer: Optional) |
| `std::vector<X>`, `std::list<X>`, `std::deque<X>`, `std::array<X,N>`, `std::set<X>` | as X | Many |
| `std::map<K,X>`, `std::unordered_map<K,X>` | as X | Keyed |

**Project rules on top of the defaults**, so the diagram tells the truth about this code base's conventions
(`CLAUDE.md`, "UI classes are views"; `docs/component-ownership-audit.md`):
- A `newui::Component`-derived `T*` field whose object is created with the holder as its owner (`createOwned`,
  `adopt`) is **Composes**, not RefersTo. Static analysis can't always tell, so: Composes when the class creates it
  with itself as owner in its own code (the planner can see that in the same file); otherwise RefersTo, marked
  "ownership unknown". (The ownership work in `cppowners.py`, bob repo, is the model for doing this properly later.)
- `newui::Delegate<...>` fields are events, shown in their own section, not as relations.

**Drawing a relationship** (drag from one box to another) asks which kind, with the field name pre-filled from the
target's name. The choices and what each writes, with the default table:

| Choice | C++ member written |
|---|---|
| Has one (owned) | `std::unique_ptr<T> name_;` (for a newui component: `T* name_ = nullptr;` plus a `createOwned` line in the constructor, per the project rules) |
| Has one (by value) | `T name_;` |
| Has many (owned) | `std::vector<std::unique_ptr<T>> names_;` (a component: owned children, `std::vector<T*>`) |
| Has many (by value) | `std::vector<T> names_;` |
| Keyed collection | `std::map<Key, std::unique_ptr<T>> names_;` (asks for the key type) |
| Refers to one / many | `T* name_ = nullptr;` / `std::vector<T*> names_;` |
| Shares | `std::shared_ptr<T> name_;` |
| Inherits from | adds a base (asks for access, default public) |

Each choice also adds the needed `#include` (or a forward declaration where a pointer is enough), using
`includeanalysis` to avoid a duplicate. The table can change any of these (for example a project that prefers
`QList`), and a choice can be hidden per project.

## 5. Editing from the browser and the diagram

All through the planners, opening and editing the `.h`/`.cpp` in tabs, never saving on its own:
- **Add class**: name, namespace, base, folder; creates the `.h`/`.cpp` pair (classbuilder/classinsertion) and adds
  the `.cpp` to its CMake target (`cmakemodel/editor.h`'s `cmake_add_source` path, with its refusal rules).
- **Add field** (name, type, access; or by drawing a relationship, §4).
- **Add method** (signature, access, static/virtual/const), with an empty definition in the `.cpp`.
- **Override**: pick from the bases' virtual methods not yet overridden; writes `override` declarations and
  definitions that call the base where it isn't pure.
- **Implement**: for declared-but-undefined methods, write the empty definitions (one, or all of a class).
- **Delete member**: declaration and definition, after showing both.
- **Rename** (class or member) needs find-references (the "code navigation" item under Later in `ide-plan.md`);
  it waits for that.

**Undo across files.** One class edit often changes two files (and a CMakeLists). Each editor gets its own undo
step; also add "Undo last class edit", which reverts all files of the last edit together, with the same
"changed since" check as the panel's "Undo this turn" (reuse that code).

## 6. Claude tools (IDE MCP server)

Same model, same planners; read tools need no card; edits are applied live like `edit_document`, reported to the
edit observer, and listed in the turn summary.
- `class_find` {filter, limit}: matching classes, compact.
- `class_info` {class, inherited?}: one class: bases, derived, fields, methods with locations, relations.
- `class_relations` {class, depth}: the relation graph around a class (for "how does X connect to Y").
- `class_edit` {operations[]}: add_class, add_field, add_method, override, implement, add_base,
  add_relation {from, to, choice, name}; one call = one "Undo last class edit" group; all or nothing.
- `diagram_edit` {path, operations[]}: add/remove classes on a diagram, re-layout. (Positions are layout, not code;
  Claude rarely needs to set them by hand.)
Add each to the path-argument table and McpPolicy (`class_find`/`class_info`/`class_relations` read-only, the
edit tools standard). The panel's tool rows: "Added field shapes_ (has many Shape) to Canvas".

## 7. bob readiness

- The model and views are language-neutral; only the `Provider`, the rule table and the codegen behind the edit
  operations are per language.
- **bob provider** (CL-6): from `bobc --serve` (B-3) outline requests, extended with member types. bob's kinds map
  onto `TypeKind` (class, record, protocol → Interface, enum).
- **bob rules**: `T` field of a record type → Composes; a class reference → Composes by default (ARC owns it);
  `@[weak]`/`@[unowned]` → Weak; `array of: T` → Many; `hashtable` → Keyed; `T?` → Optional;
  `implements` → Implements. Drawing writes the bob forms (`items: array of: Shape;`, `@[weak] parent: View?;`).
- **bob codegen**: needs bob planners (insert a field, a `msg` declaration, a class) on the bobc server's
  outline, the same work the Designer needs for bob (`ide-bob-plan.md` §7). Share it.

## 8. Phases

| Phase | Deliverable | Exit test |
|---|---|---|
| CL-0 Model | `classmodel` library; projectindex extended with members and their types (cache version bump); the C++ provider; the rule table with defaults and the project rules; relations computed. | Unit tests on fixture headers: each row of §4's table, templates, nested classes, forward-declared targets, a newui component owned via `createOwned`; incremental update after one file changes. |
| CL-1 Browser | The class browser panel (§3.1): tree, filter, toggles, go to declaration/definition, derived classes, follow the caret. | GUI test on this repo: find `DesignerView`, see its bases, jump to a method's definition. |
| CL-2 Diagrams | `.classdiagram.json5` documents: boxes, UML edges with multiplicity, add from browser, add related, layered layout, drag, save/restore, live update, missing classes greyed. | GUI test: a diagram of three fixture classes shows the right edge kinds; a field added in the code adds an edge without moving boxes; reopen restores positions. |
| CL-3 Editing | §5 from the browser and diagram boxes: add class (with CMake), field, method, override, implement, delete member; "Undo last class edit". | GUI test: add a method with a definition, then undo the edit in both files at once. |
| CL-4 Relationships | Draw a relationship in a diagram (§4 choices) → member + include; project rule table in `.codetools/classview.json5`. | GUI test: "Has many (owned)" from Canvas to Shape writes `std::vector<std::unique_ptr<Shape>> shapes_;` and the include; the diagram shows a composition edge with `*`. |
| CL-5 Claude tools | §6 tools, policy, path table, edit observer, panel rows. | Fake sidecar: `class_edit` add_relation is one undo group and appears in the turn summary; live: "Give Canvas a list of shapes it owns". |
| CL-6 bob | bob provider, rule table and codegen (after B-3). | A bob fixture's classes in the browser and a diagram, with `array of:` shown as Many. |

## 9. Open questions

1. Whether the browser and diagrams include classes from outside the open folder (system and third-party headers):
   proposed as an off-by-default toggle, shown read-only.
2. The project ownership rule for newui components (§4): how far the planner's same-file check goes before
   `cppowners.py`-style analysis is needed.
3. Diagram layout algorithm: a simple layered (Sugiyama-style) layout first; whether to keep a library for it.
4. Where "Undo last class edit" lives in the UI (Edit menu, the browser's context menu, both).
