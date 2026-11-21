# codetools++ Visual Designer — Implementation Plan

Formal write-up of the "Designer Surface Concepts" work — a separate thread from `bluesky.md`
(that document is about visualizing the *C++ code being edited*: struct layout, CFGs, memory
ownership; this one is about the *designer tool's own UI* for building `newui`-based screens).
Synthesized from a published design canvas covering 11 windows, all grounded in real `newui`
source rather than invented, plus two rounds of prior-art research (Unreal/MATLAB/.NET for the
Dependencies window; Delphi's VCL for Property/Component Editors).

- **Live mockup**: <https://claude.ai/code/artifact/b5331c8e-ba42-430b-b4a7-87c4f83b3cfb> — a
  multi-artboard canvas, one artboard per window below, still editable there.
- **Working source**: `bluesky/designer-surface/*.dc.html` + `canvas.json` (untracked by git as
  of this writing).
- **Where the real code lives today**: `extension/NativeEditControls/DesignerEditor.cpp`/`.h` — a
  placeholder (empty `RootView`, `load()` no-ops, `save()` always fails, `execCommand()` is a
  stub). This document is what fills that in.

Nothing here is committed to — it's the plan to react to, not a spec to implement blindly.

## 1. Vision

A visual designer for `.newui` layout files, hosted the same way `CppEditor` already hosts the
text editor: a `newui::RootView` inside the VSIX's `NativeEditControls.dll`, reachable via
`NativeEditManager::createEditor(..., DocumentType::Designer)`. Drag controls from a Toolbox onto
a canvas, edit their properties in an Object-Inspector-style panel, wire up event handlers and
data bindings, and save back out through `Bundle::writeFrame()`/`writeView()` — the same
mechanism that already round-trips `cppEditorRoot.newui` and friends.

Explicitly a personal tool (see `bluesky.md`'s own framing) — the bar is "pleasant and correct
to use daily," not "adoptable by a wider audience."

## 2. Foundation — real `newui` this already stands on

Every window below was designed by first reading the actual header, not guessing. None of this
needed inventing:

- **`newui::Bundle`** (`bundle.h`) — resolves `Resources\Fonts\`/`Images\`/(a `Templates\`
  extension of the same convention) relative to the `.exe`, and loads/saves `.newui` layout files
  (`loadFrame`/`writeFrame`, `loadView`/`writeView`) as JSON5. Deliberately has *no*
  dependency-tracking concept of its own — that's by design (uniform resource access is its whole
  job), not a gap.
- **`FontManager`** (`fontmanager.h`) — enumerates system fonts, resolves a name-or-path,
  caches `BLFont` by name+size. Fully separate from Bundle; Bundle has no font API at all.
- **`Model`/`Controller`/`ViewController`/`Document`/`DocumentController`** (`models.h`/
  `controllers.h`) — a real, already-built MVC layer. `Model::onChanged`/`onKeyValueChanged` take
  `std::any`, so non-POD data was never actually blocked; `addView()`/`updateAllViews()` already
  push a Model's changes to one or more Views with zero new plumbing.
- **The layout system** (`layout.h`) — `Anchor` (Left/Top/Right/Bottom/CenterX/CenterY,
  WinForms-style, opposing pairs stretch), `AnchorLayout`/`AnchorLayoutParams` (per-edge
  margins), `FlexLayout` (orientation/weight/wrap/spacing — real flexbox), `GridLayout`
  (row/column tracks, Fixed/Star/Auto), `CardLayout`.
- **`newui::reflection::Property`/`Class`** (`reflection.h`) — already fully generic: `std::any
  get()`/`set()` work for *any* registered type, not just POD, via `@reflect`/`reflectgen`
  codegen; `Class::allProperties()`/`allFields()` already enumerate every field of any registered
  class. This is the *right* foundation for property editing — not `ObservableProperty`, which is
  POD-only (see §4.5).
- **`Delegate<SenderT, Args...>`** (`delegate.h`) — lock-free multicast, `add(descriptor,
  instance, &Class::method)` connections are describable and already round-trip through
  `Bundle::writeFrame()`'s "delegates" block via `describedListeners()`. A capturing-lambda
  connection is deliberately *not* describable — "connect, but don't serialize."
- **The animation system** (`animation.h`/`property.h`) — `Animation`/`Key`/`KeyValue`,
  `ObservableProperty<SourceT,ValueT>` (POD-only, real `onValueChanged` notification), the four
  real `InterpolationKind` curves (`Linear`, `EaseIn = t²`, `EaseOut = t·(2−t)`, `EaseInOut`).
  `TypedKeyValue::setInterpolationFunction()` already accepts an arbitrary callable — the
  extension point a future custom-curve editor would sit on.

## 3. The eleven design surfaces

All published on the canvas's "Designer windows" page, cross-linked rather than standalone.

| # | Window | Built on | Status |
|---|--------|----------|--------|
| 1 | **View Designer** | Toolbox/canvas/Outline+Properties; now also a Data Flow mode and an Animations preview dock | Real interactive prototype (not static) |
| 2 | **Frame Map** | `Application` → `Frame`/`newui::Frame` nodes, `Delegate` "wired" indicators | Static mockup |
| 3 | **Resource Editor** | `Bundle::resourcesDir()`'s real layout — `Fonts\`/`Images\`/loose `*.newui` per Frame | Static mockup |
| 4 | **Fonts** | `FontManager` (system + `Resources\Fonts\` fallback) + the separate live `getSystemFont()` | Static mockup |
| 5 | **Animations** | Real timeline/key/curve math from `animation.h`/`property.h` | Static mockup |
| 6 | **Templates** | `Bundle::loadView()`/`writeView()` fragments under `Resources\Templates\` | Static mockup |
| 7 | **Dependencies** | Root-and-expand graph, `Application` → `Info.json`/Frames → resources | Static mockup |
| 8 | **Data Flow** | Real `Model`/`Controller`/`View` wiring (`addView()`, `setModel()`, `Delegate::add()`) | Static mockup |
| 9 | **Layout Demo** | `AnchorLayout`/`FlexLayout` on a real second example (`preferencesWindow.newui`) | Real interactive prototype |
| 10 | **Property & Component Editors** | Delphi-researched architecture, mapped onto `reflection::Property`/`Class` | Static mockup |
| 11 | *(4 earlier layout-option sketches, superseded by #1/#2)* | — | Parked, not deleted |

Detail on each, and how they connect:

**View Designer** (`Main.dc.html`) is the per-screen editor: Toolbox (draggable controls, plus
per-category Templates popups — not one flat list, since that didn't scale), a live artboard
(`cppEditorRoot`), Document Outline + Properties panel, and a bottom **Animations preview dock**
scoped to the current selection (full curve editing stays in the separate Animations window — the
dock is the in-context slice, same split the segmented toggle's **Data Flow** mode has with the
standalone Data Flow window). The toolbar's Design/Source/Data Flow segmented control is real
state, not decoration.

**Frame Map** (`OptionD.dc.html`) is the whole-app map: an `Application` root node (leftmost,
"owns" arrow into Main Window — matches real `Application`/`Frame` ownership), real `Frame` nodes
for each Window/Dialog (window-chrome dots, `main`/`dialog`/`window`/`tool` badges), and an
explicitly-unwired `Symbol Outline` node showing what "not yet wired to a command" looks like.

**Resource Editor** mirrors `bundle.h`'s own documented layout exactly — not an invented
category scheme. `Templates\` is a labeled extension of that convention, not something Bundle
itself defines.

**Fonts** splits into the three real, unrelated mechanisms: system fonts, the
`Resources\Fonts\` manual fallback, and the live uncached `getSystemFont()` snapshot. Flags a
real, honest gap: a bundled font is never auto-registered by name today (an "add support"
open idea, not built).

**Animations** timeline/curve math is plotted from the actual formulas, not decorative. One
track deliberately *steps* rather than blends (`backgroundFill` is a `BLVar`, no built-in
interpolation without a custom function) — a real limitation surfaced by the mockup, not
smoothed over. Only a View or its `style()` round-trips through `writeFrame()`'s animation
block — a `LayoutParams` value (flex weight) can animate live but won't survive save/load, which
is why View Designer's keyframe button only sits on `Background`, not `Layout weight`.

**Templates**: a template is *not* a new file format — same `Bundle` mechanism as fonts/images.
Editing one is literally the View Designer canvas with no owning `Frame`, saved via `writeView()`
instead of `writeFrame()`.

**Dependencies**: researched first (forked agent — Unreal's Reference Viewer for the
root-and-expand-with-depth-control layout, MATLAB's Dependency Analyzer for
per-node-properties-plus-reverse-lookup, .NET's DependencyVisualizer for plain node-color
staleness). No surveyed tool supports in-place editing from the graph — this window's "Edit in
Templates…" action is a real differentiator, not a copy. Bundle's lack of dependency tracking is
called out as by-design; a real graph would need its own analysis layer (static `.newui` JSON5
scan, or instrumented `Bundle` load calls).

**Data Flow**: first draft wrongly reached for POD-only `ObservableProperty`; corrected mid-build
when the user pointed at the real `Model`/`Controller` classes, which already solve "non-POD,
live-notified data" via `std::any`. Every wire in the final version calls something real —
`addView()`, `setModel()`, `Delegate::add()`. The one genuine gap: nowhere to *save* a
hand-drawn wire, since Bundle only serializes the View tree as data — "editing" this graph would
mean generating C++, not writing a resource file, unlike every other window here.

**Layout Demo**: built specifically because `cppEditorRoot`'s own 2-control layout never
exercised anything but a plain vertical stack. Uses a second real example
(`preferencesWindow.newui`) with a corner-pinned button row (`Anchor::Right|Bottom`) and two
`FlexLayoutParams::weight` cases (0.0 vs 1.0) side by side. Property editors for the anchor/weight
rows were reworked twice on feedback: first to fold a large standalone graphical panel *into* the
same 2-column grid every other window uses (mouse and keyboard both work, no second UI language),
then to give just those two rows extra height so the picker/meter aren't cramped, without
inflating the uniform height of every plain row.

**Property & Component Editors**: researched Delphi's `TPropertyEditor`/`TComponentEditor`
(see §4.1–4.2) plus a document the user had already written exploring the same problem
independently (`D:\code\newui\component editing.docx` — a generic raw-Win32 sketch, useful as a
cross-check but not reused as-is, since it invents its own `Component` hierarchy instead of using
`newui::View`/`reflection`). The mockup's center panel is literally View Designer's real
Properties panel, annotated to show which editor already backs each row today, even unnamed.

## 4. Prerequisite framework work

Stated plainly by the user: this is what needs to exist in real C++ *before* `DesignerEditor.cpp`
can move past its current stub — not further mockup polish.

### 4.1 `PropertyEditor` (belongs in `cpp_codetools`, not `newui` — placement revisited 2026-09-03)

Design-time-only, single consumer (`codetools++`'s own Designer) — no reason to pay the
cross-repo `newui` push/fetch cycle for a mechanism nothing else in `newui` needs. Lives in
`extension/NativeEditControls/` (namespace `CodeToolsVsix`, same as `DesignerEditor`), built
against `newui::reflection::Property`/`Class` and `View::isDesignTime()`, both already real in
`newui`.

Wraps one `reflection::Property` + an instance. Shape, informed by both Delphi's real API and
WinForms' cleaner successor:

```cpp
class PropertyEditor {
public:
    enum class EditStyle { None, Dropdown, Dialog, SubProperties };

    virtual ~PropertyEditor() = default;
    virtual EditStyle editStyle() const { return EditStyle::None; }
    virtual std::string valueAsString() const;                 // Property::get() -> text
    virtual void setValueFromString(const std::string&);       // text -> Property::set()
    virtual std::vector<std::string> dropdownValues() const { return {}; }  // EditStyle::Dropdown
    virtual void edit(View* owner) {}                           // EditStyle::Dialog
};
```

A `PropertyEditorRegistry` keyed by `(std::type_index propertyType, const reflection::Class*
owningClass = nullptr, std::string propertyName = "")` — the same 3-key match-with-wildcards
shape as Delphi's `RegisterPropertyEditor`, narrowest match wins. `EditStyle::SubProperties` is
nearly free: a property whose `type()` resolves to a registered `Class` already *is* the
nested-object case (`Class::allProperties()` walks it); the editor UI just needs to know "expand
inline."

**Built (2026-09-03)**: `PropertyEditor.{h,cpp}`, base + registry, wired through `UndoStack`
(§4.4). Generic wildcard editors so far: `Bool`/`Int`/`Float`/`String`/`ColorPropertyEditor` (the
last reuses `newui::Color::toString()`/`fromString()` directly, no new format invented) — 19 tests
passing (`nativeeditcontrols_tests`).

**`std::string`-collision problem resolved (2026-09-03), via a new `newui::reflection` tagging
mechanism** — the user's own proposed fix: reuse the existing `@reflect key=value` annotation
comment syntax (already fully generic in `reflectgen.py`'s `reflect_annotations()`, zero new
parsing needed for a new key) to add `@reflect tags=filepath,pathlike` above a `Property`,
`Class`, or `Delegate` declaration. Built across all three layers, each independently verified:

- `newui::reflection::Property`/`Class`/`Delegate` all gained `tags()`/`setTags()`
  (`reflection.h`) - a plain `std::vector<std::string>`, non-virtual, same "no call site needs
  polymorphism" reasoning as `Component`. `ClassBuilder<T>::property(...)`/`delegate(...)` take a
  trailing optional `tags` parameter; `ClassBuilder<T>::tags(...)` is a class-level fluent call.
  Verified via 2 new hand-registered `newui_tests.exe` tests (971/971 total).
- `reflectgen.py`: `REFLECT_ANNOTATION_PAIR_RE`'s value group now also allows `,` (comma-split
  list); `PropertyAccessor`/`DelegateField`/`ClassInfo` all gained a `.tags` field, populated from
  each declaration's own `@reflect tags=...`; `emit_register_function()` emits the matching
  `.tags(...)` call at all three levels. Verified via 7 new real-clang-snippet tests in
  `tools/reflectgen/unittests/test_reflectgen.py` (76/76 total) — regex parsing, `collect_class()`
  extraction at all three levels, and the actual emitted C++ string content.
- **`PropertyEditorRegistry`** (`cpp_codetools`): a new `registerEditor(tag, factory)` overload
  plus a `tagEntries_` map, checked in `property->tags()` order *before* the type-index wildcard
  match — so `@reflect tags=filepath` on a plain `std::string` property now resolves to a distinct
  registered editor without ever touching/shadowing `StringPropertyEditor`. 2 new tests (tag wins
  over the wildcard; an untagged property still falls through to it normally) — 21/21 total in
  `nativeeditcontrols_tests`.

`File`/`Url`/`DirectoryPropertyEditor` themselves are still **not built** — the mechanism that lets
them exist without colliding now is. `edit(View*)`/`EditStyle::Dialog` for these would be real,
not invented, whenever they are built — `newui::dialogs.h` already has a working
`IFileDialog`-backed Common Item Dialog (`Dialog`/`FileDialogFilter`/`FileDialogOptions`, confirmed
reflectgen-registered).

### 4.2 `ComponentEditor` (belongs in `cpp_codetools`, not `newui` — same reasoning as §4.1)

Wraps one `View*`. Governs the design surface's context menu and double-click default action —
which, in this codebase, is *already* the "click a delegate row, jump to code" behavior built
into Frame Map and View Designer. This class formalizes that mechanism as a per-`Class`
registered override instead of hand-wiring it per window.

```cpp
class ComponentEditor {
public:
    virtual ~ComponentEditor() = default;
    virtual std::size_t verbCount() const { return 0; }
    virtual std::string verb(std::size_t index) const { return {}; }
    virtual void executeVerb(std::size_t index) {}
    virtual void edit() {}   // double-click default
};
```

`ComponentEditorRegistry` keyed on `const reflection::Class*` alone (no property involved).

**No newui-vs-app split anymore**: base classes, generic editors (bool/int/float/enum/color), and
`codetools++`-specific ones all live together in `extension/NativeEditControls/` — there's no
second `newui` app in the picture to split against.

### 4.3 Design-time flag — built (2026-09-03), via a new `newui::Component` base

Built as a **bool**, not a Delphi-style `TComponentState` bitset — same reasoning as before
(WinForms collapsed `csDesigning` et al. down to one bool, `Component.DesignMode`, since nothing
ever asks more than the one binary question). Revisited mid-build and kept as a bool for now, but
flagged as a real possible future need — worth a bitmask if a second real state (e.g. Delphi's
`csLoading`/`csUpdating`) ever actually shows up.

While building this, realized the flag (and `name`) belong lower than `View` — `newui::Component`
(new, `component.h`) is now the common base for anything nameable/design-time-aware, visual or
not: `name()`/`setName()`/`isDesignTime()`/`setDesignTime()`, two fields, non-virtual (no call
site needs polymorphic dispatch — see the class comment). `View` derives from it; `Model` and
`Controller` (`models.h`/`controllers.h`) now do too, so non-visual objects get real name/
design-time identity for free — directly enables a future Data Flow non-visual component tray
(§6.8) with zero new plumbing there.

`View::isDesignTime()` overrides to defer to `rootView()`'s own flag (via the concretely-typed
`rootView_` member, not a virtual base-pointer dispatch — confirmed no call site needs virtual
here, unlike `setBounds()`/`canPerformCommand()`); `RootView::isDesignTime()` overrides again to
read its own flag directly, breaking the self-reference. Both `isDesignTime()` and `name()` are
redeclared directly on `View` (not just inherited) so reflectgen's getter/setter pairing (which
scans one class at a time) sees a complete pair there — `isDesignTime()` is `@reflect
ignore=true`'d (transient runtime state, same as `hoveredSubView()` etc.), `name()` isn't (already
persisted, unchanged behavior). Verified via `newui_tests.exe`: 959/959 passing, including 5 new
`ViewIsDesignTime` tests and one updated reflection-hierarchy test (`View`'s `parentClass()` is
now `Component`, not null).

### 4.4 Undo/redo — integrate with VS's shell `IOleUndoManager`, not a private stack

This was already an open, explicitly-flagged question in the codebase before tonight — a prior
session's own comment in `CodeToolsEditorPane.cs` states it verbatim: *"integrate with VS's
shared IOleUndoManager (participates in VS's own Undo stack/toolbar) vs. a private undo stack
owned entirely by the native control (simpler, but invisible to VS's Undo menu). Not decided
yet."* `IOleCommandTarget.QueryStatus`/`Exec` already recognizes `Undo`/`Redo` (both
`VSStd97CmdID` and `VSStd2K`) and routes them to a stubbed `EditorCommand::Undo`/`Redo`; `newui`'s
own `CommandTable` already has named `commands::undo`/`commands::redo` slots. Researched properly
(forked, real findings) before deciding:

- **`IOleUndoManager`/`IOleUndoUnit`** (`Microsoft.VisualStudio.OLE.Interop`) remain the current
  (2026), Microsoft-documented mechanism for exactly this — no newer replacement exists. Each
  open document gets its **own** manager instance (not one global manager); a custom editor pushes
  one `IOleUndoUnit` per completed action via `manager.Add(unit)`, and VS's real Edit ▸ Undo/Redo
  menu, toolbar, and Ctrl+Z/Ctrl+Y reach it automatically from there — `IOleCommandTarget` no
  longer needs to handle `Undo`/`Redo` itself once this is wired; it becomes a thin relay
  (`QueryInterface` the document's own undo manager for `IOleCommandTarget`, forward
  `QueryStatus`/`Exec` into it).
- **`IVsLinkedUndoTransactionManager`** groups undo stacks **across multiple open documents**
  into one Ctrl+Z step (`OpenLinkedUndo`/`CloseLinkedUndo`) — not needed here, since nothing in
  `codetools++` edits two open documents atomically today. `IOleUndoManager`'s own
  `OpenParentAction`/`CloseParentAction` is the single-document counterpart, and *is* needed — a
  `DesignerEditor` drag that changes both position and size should undo as one step, not two.
- The generic "Walkthrough: Adding Features to a Custom Editor" (current `vs-2022` docs) covers
  exactly this editor shape (in-place-activation/ActiveX-style host, not WinForms-`Control`-based)
  and lists `IOleUndoManager` as the recommended optional feature — no text-buffer assumption baked
  in, though no concrete public sample of a non-WinForms custom editor doing this end-to-end
  surfaced. `DesignSurface`/`IComponentChangeService`-based undo (WinForms Designer's own scheme)
  is a different, inapplicable path — `DesignerEditor` isn't `DesignSurface`-hosted.

**Resulting split** (mirrors §4.2's newui-vs-cpptools reasoning — the generic mechanism belongs in
`newui`, the VS-specific bridge belongs in the extension):

*In `newui` (generic, reusable by any app — including `testharness.exe`, which gets real
undo/redo for free with no VS involved at all):*

```cpp
struct UndoableAction {
    std::string description;
    std::function<void()> doIt;
    std::function<void()> undoIt;
};

class UndoStack {
public:
    void push(UndoableAction action);   // performs doIt(), then records it
    bool canUndo() const;
    bool canRedo() const;
    void undo();                        // calls undoIt() on the top action
    void redo();                        // calls doIt() again
    // A delegate/observer hook (onActionPushed) is what the VS bridge below listens to.
};
```

`PropertyEditor::setValueFromString()` (§4.1) and canvas drag/resize code both push through this
— `Property::set()`'s type erasure means a `PropertyChangeCommand`-shaped `UndoableAction`
(capturing old/new `std::any` + the `reflection::Property*`) needs no per-type code at all, the
same insight the user's own earlier `component editing.docx` exploration already had.

*In `extension/NativeEditControls`/`extension/CodeToolsVsix` (VS-specific bridge, not part of
`newui`):*

- One `IOleUndoManager` acquired per open document (`CppEditor`/`DesignerEditor` instance) —
  likely via the standard `CreateOleUndoManager()` ready-made implementation rather than hand-
  rolling one; confirm the exact acquisition call when this is actually built.
- A small `NativeUndoUnit : IOleUndoUnit` C# wrapper around one native `UndoableAction` — `Do()`
  toggles between calling the native `doIt`/`undoIt` (the real OLE contract: `Do()` is called for
  *both* Undo and Redo, alternating), marshaled onto the edit thread the same way
  `NativeEditHost.ExecCommand` already marshals every other native call.
- `UndoStack::onActionPushed` on the native side feeds the C# wrapper, which constructs the
  `NativeUndoUnit` and calls `manager.Add()` — this is the one new cross-thread hop, alongside
  the ones `EditThreadHost` already handles.
- `CodeToolsEditorPane.cs`'s existing `StubCommands` table entry for Undo/Redo is replaced by the
  relay described above, not left routing through `NativeEditHost.ExecCommand` directly.
- `OpenParentAction`/`CloseParentAction` wraps any multi-step native gesture (drag+resize) so it
  collapses to one undo step.
- `IVsLinkedUndoTransactionManager` stays unbuilt — nothing needs it yet (see above).

### 4.5 Longer-term, explicitly deferred: unify `ObservableProperty` and `reflection::Property`

Raised by the user at the end of the Data Flow work, not scoped for this pass. `ObservableProperty`
gives live `onValueChanged` notification but is POD-only (`static_assert(IsPodLike<ValueT>)`);
`reflection::Property` is fully generic (any type, via `std::any`) but has no notification concept
at all. One `Property` type with both — generic value type *and* live notification — would close
the same non-POD gap `Model` already solves at a higher level, but at the lower Property level
too. Belongs in `newui` itself when picked up.

## 5. Open ideas explicitly deferred (not gaps in what exists — new work, named honestly)

- **Bundled-font auto-registration** — a font dropped in `Resources\Fonts\` never appears in
  `FontManager::listFonts()` today; using one means hand-resolving the path every time.
- **Custom animation curve editor** — a real bezier-handle UI sitting on
  `TypedKeyValue::setInterpolationFunction()`, which already exists.
- **Dependency-tracking analysis layer** — static `.newui` JSON5 scan, or instrumented
  `Bundle::loadImage()`/`createFont()`/`loadView()` calls; Bundle itself deliberately won't grow
  this.
- **Data Flow wire authoring + persistence** — drawing a *new* `Model`↔`View` wire and generating
  the C++ that creates it, since Bundle has no resource-file shape for this kind of wiring.
- **DLL/link-time dependencies** in the Dependencies window — a different kind of dependency
  (link-time, not resource-load-time) than everything else there; explicitly parked pending its
  own research pass.
- **ObservableProperty/Property unification** (§4.5). (Undo/redo, §4.4, now has a researched,
  recommended architecture — `IOleUndoManager` integration — and moves out of this "still open"
  list; it's designed, just not yet built.)

## 6. Per-viewer implementation plans

A real architectural call falls out of trying to implement these, not just mock them up: **View
Designer stays a document editor** (same hosting model `CppEditor` already proves out —
`NativeEditManager::createEditor(..., DocumentType::Designer)`, one `newui::RootView` per open
`.newui` file). Every other window is naturally a VS **tool window** instead — dockable,
single-instance, no "document" of its own. That's not a new hosting problem: a tool window's
content can reuse the exact same native-child-window trick `EditThreadHost`/`NativeEditHost.cs`
already solved for the editor (a `newui::RootView` embedded inside whatever WPF/HWND
`ToolWindowPane` provides), not a second architecture to invent.

Two pieces of infrastructure are shared across several viewers below and worth building once,
not per-window:

- **A reusable node-graph `View`** — pannable/zoomable canvas, typed nodes with pins, bezier
  edges with arrowheads, click-to-select-and-inspect. Frame Map, Dependencies, and Data Flow all
  need exactly this, differing only in what populates the nodes/edges.
- **A `Bundle` resource scanner** — walks `resourcesDir()` (`std::filesystem`, since Bundle
  itself only ever resolves one path at a time, never lists a directory), classifying entries
  into `Fonts\`/`Images\`/`Templates\`/loose `*.newui`. Resource Editor, Fonts, and Templates all
  read from this same scan.

### 6.1 View Designer (`DesignerEditor.cpp`, `newui`) — build first

1. Toolbox: a static registry of designable control types (the categories already mocked —
   Containers/Basic/Text & Input/Data/Menu & Toolbar), each entry an icon + display name +
   `reflection::Class*` to `createInstance()` from. Drag-and-drop onto the canvas calls
   `View::addChild()` with the freshly-created instance.
2. ~~Canvas: real load/save~~ — **done 2026-09-04**. `DesignerEditor::load()`/`save()`
   (`CodeToolsVsix`, not shared code with `CppEditor` — a sibling `NativeEditor` subclass, same
   base only) now really work, against `Bundle::loadRootView()`/`writeRootView()`. Two real gaps
   found and fixed in `newui` along the way, not just cpp_codetools plumbing:
   - `Bundle` had `loadRootView()` but **no write-side counterpart at all** — added
     `Bundle::writeRootView()`, which (unlike `writeFrame()`) preserves an existing file's other
     top-level keys (title/bounds/animations), replacing only `rootView`. Building this
     surfaced and fixed a real bug in how `json5`'s builder handles values: nested
     objects/arrays use document-relative indices during construction that only become real
     pointers once finalized (`document::assign_root()`) — borrowing an already-finalized value
     from a *different* parsed document mid-build corrupts that scheme and crashes in
     `to_string()`. Fixed by recursively rebuilding every borrowed value through the
     destination's own builder instead of attaching it by reference.
   - `Bundle::instance()` is a process-wide singleton whose `resourcesDir()` resolves off the
     *current process's* exe directory — meaningless once `NativeEditControls.dll` is hosted
     inside `devenv.exe`. Added `Bundle::setExecutableDirOverride()` (mutates the shared
     singleton). Safe here specifically because every `NativeEditor` call (`load`/`save`/
     `execCommand`, any document) already marshals onto one shared background thread
     (`EditThreadHost`) and runs to completion before the next one starts — no two calls ever
     overlap, so setting the override at the top of `load()`/`save()` from that call's own path
     is correct by construction, no VS "active document changed" notification needed.
   - `DesignerEditor` derives the override root + bundle name from VS's real absolute path,
     requiring the file be at `<root>\Resources\<bundleName>.newui` (the same convention
     `bundle.h` documents and Frame Map already uses) — fails cleanly, not silently, for a path
     that isn't shaped that way.
   - 4 new integration tests (`nativeeditcontrols_tests`) drive `DesignerEditor::load()`/`save()`
     directly against real on-disk fixtures - proves the whole chain (path → root/bundleName →
     override → `Bundle` → `RootView` tree) end to end, not just the pieces individually.
3. Selection + handles: a design-mode-only overlay `View` painted on top of the real tree (only
   active when `isDesignTime()` — §4.3) drawing the selection outline/corner handles already
   sketched in the mockup; click-hit-testing walks the real `View` tree, no HWND subclassing
   needed (unlike the Delphi-era Win32 sketch in §4) since `newui` controls aren't individually
   backed by their own HWND.
4. Document Outline: a `TreeView` populated from `View::childViews()` directly — no new data
   model, it's the live tree.
5. Properties panel: depends on §4.1's `PropertyEditor`/registry existing first. Until then, a
   read-only property dump is enough to validate the rest.
6. Templates popup, Animations dock, Data Flow mode: later increments once 1–5 are solid: each
   is additive to the same canvas, not a prerequisite for it.

### 6.2 Resource Editor (tool window)

Scanner (above) → a `TreeView` (Fonts\/Images\/Templates\/loose `*.newui`, matching
`bundle.h`'s real layout) + a grid for the selected folder's contents. No new `newui` primitives
needed beyond controls the Toolbox already lists.

### 6.3 Fonts (tool window)

`FontManager::listFonts()` (already real) + the scanner's `Fonts\` results + a live
`getSystemFont()` read for the "Live System UI" section. Specimen rendering is genuinely new
paint code (draw sample text at a given `Font`), otherwise thin.

### 6.4 Templates (tool window)

Scanner's `Templates\` results, gallery cards. The preview thumbnail doesn't need faking: since
`Bundle::loadView()` already constructs a real `View` from the file, render an actual (scaled,
non-interactive) live paint of that tree into the card — a real feature the mockup only sketched
as a static drawing. "Insert" is exactly `loadView()` + `addChild()` on the selected canvas
container in View Designer.

### 6.5 Frame Map (tool window, needs the node-graph control)

Needs a **project-level Frame list**, which nothing currently provides — today a `Frame`'s name
is only known once something constructs and names one. Realistic first cut: enumerate the
scanner's loose `*.newui` files directly (each *is* one Frame, by `bundle.h`'s own convention) and
render one node per file, wired via the `Delegate` descriptors `Bundle::writeFrame()`'s own
"delegates" block already records — no new persisted metadata needed, just parsing what's already
written. Live per-control delegate detail (the `cmd-strip` in the mockup) requires actually
loading each Frame, which can be deferred to a later pass; the file-level map is useful on its
own first.

### 6.6 Animations (tool window)

`AnimationManager::animations()` enumeration (already real) feeds the node list; the timeline
ruler/key-diamond/curve rendering is new Blend2D paint code with no existing analog to reuse —
budget real design time here, it's the least "just wire up existing data" of the batch.

### 6.7 Dependencies (tool window, needs the node-graph control)

Gated on §5's dependency-tracking analysis layer existing at all — build the static `.newui`
JSON5 scan first (cheaper and deterministic vs. instrumenting `Bundle`'s load calls), feed it into
the shared node-graph control. Last of the "read existing files" group to build, since it's the
only one with a real prerequisite still unbuilt.

### 6.8 Data Flow (tool window, needs the node-graph control) — hardest, do last

Everything else in this list reads files that already exist on disk. Data Flow instead needs a
**live registry of `Model`/`Controller`/`View` instances** at runtime, which nothing in `newui`
currently provides (those are ordinary C++ objects an app constructs in code — there's no
enumeration hook). Realistic path: a small opt-in registration call
(`ModelRegistry::track(Model*, name)`, mirroring how `Model::addView()` already tracks its own
Views) that an app calls once per Model it wants visible here — not automatic, not retrofitted
onto every Model. Pair with §5's "generate C++" idea for actually authoring new wires; until both
exist, this stays the furthest from real of the eleven.

### 6.9 Layout Demo and Property & Component Editors — not separate viewers

Layout Demo doesn't get its own implementation slot: it's View Designer's Properties panel
correctly handling `Anchor`/`Flex` property types once §4.1's registry has real `AnchorLayoutParams`/
`FlexLayoutParams` editors registered. Property & Component Editors is the framework from §4
itself, not a user-facing tool — the only thing worth building *as* a window is an optional,
low-priority debug tool window listing what's currently registered, useful only once there's
enough registered to be worth browsing.

## 7. Suggested sequencing

1. ~~`View::isDesignTime()` on the real `View`/`RootView` classes (`newui`)~~ — **done
   2026-09-03**, via a new `newui::Component` base (`name`/`isDesignTime`, extended to `Model`/
   `Controller` too) — see §4.3.
2. ~~`PropertyEditor` base + generic editors (bool/int/float/string) + registry~~ — **done
   2026-09-03**, `extension/NativeEditControls/PropertyEditor.{h,cpp}`, `CodeToolsVsix` namespace,
   7 tests passing (`nativeeditcontrols_tests`). `DesignerEditor.cpp`'s Properties panel can move
   off a read-only dump onto this whenever step 5 gets there.
3. ~~`ComponentEditor` base + registry~~ — **done 2026-09-03**,
   `extension/NativeEditControls/ComponentEditor.{h,cpp}`, keyed on `Class*` alone (walks
   `parentClass()` for a fallback), 5 tests passing. Scope note: the plan's original "port the
   double-click-jumps-to-code behavior" turned out to only be real in the `bluesky` mockup's JS —
   in actual code, `EditorCommand::GotoLine` is wired end-to-end (VS command routing →
   `NativeEditHost` → `CppEditor::execCommand()`) but every command's body there is still a pure
   stub. `ComponentEditor::edit()`'s default stays a documented no-op hook until `GotoLine` is
   implemented for real — a separate, sizable piece of work, deliberately not bundled into this
   step.
4. ~~`UndoStack`/`UndoableAction` (§4.4)~~ — **primitive done 2026-09-03**,
   `include/newui/undostack.h`/`src/undostack.cpp` (`newui`, confirmed the right placement this
   time — genuinely reusable at runtime by any `newui` app, not design-time-only, unlike steps
   2-3). `push()` runs `doIt()` immediately and records it; `undo()`/`redo()` walk two stacks;
   pushing after an undo discards the redo history; `onActionPushed` is the hook the future
   `IOleUndoManager` bridge listens on. 10 tests passing (`newui_tests.exe`, 969/969 total).
   **`PropertyEditor`↔`UndoStack` wiring done 2026-09-03 too**: `PropertyEditor` gained an optional
   `UndoStack*` (`setUndoStack()`/`undoStack()`, `nullptr` by default) and its per-type
   `setValueFromString()` overrides were refactored into a single non-virtual base
   implementation + a per-type `parseValue(text) -> std::optional<std::any>` each subclass
   implements instead - `Property::set()`'s type erasure meant the commit-and-push logic really
   did need no per-type code, exactly as this section originally predicted. With no `UndoStack`
   attached, behavior is unchanged (direct commit, same as before - all 12 pre-existing tests still
   pass untouched). With one attached, `setValueFromString()` captures the old value, builds a
   `description`-tagged `UndoableAction` (closures over the `Property*`/instance/old/new value, no
   per-type code), and pushes it. 4 new tests (16/16 total in `nativeeditcontrols_tests`).
   **Real bug caught while adding these tests, not shipped**: `NarrowerClassAndNameSpecificRegistrationWinsOverTheWildcard`
   (written for step 2) mutated the shared `PropertyEditorRegistry::instance()` singleton
   permanently, which leaked into every later test touching the same property name - fixed by
   giving that test its own local registry, matching how `ComponentEditorRegistry`'s tests already
   did this correctly. The VS-side `IOleUndoManager` bridge (per-document acquisition,
   `NativeUndoUnit`, replacing `CodeToolsEditorPane.cs`'s `StubCommands` entry) still waits on View
   Designer (step 5) having a real document to attach one to.
5. View Designer (§6.1) end to end — Toolbox, canvas, selection, Outline, Properties. Canvas
   load/save (§6.1 step 2) **done 2026-09-04**; Toolbox/selection/Outline/Properties (steps 1,
   3-5) still open — the canvas currently loads a real tree with nothing to interact with yet.
6. The `Bundle` scanner, then Resource Editor → Fonts → Templates (§6.2–6.4) — cheapest real
   payoff once the scanner exists, no new `newui` primitives needed.
7. The node-graph control, then Frame Map (§6.5) — the shared piece both Dependencies and Data
   Flow will also need.
8. Animations (§6.6), Dependencies (§6.7), Data Flow (§6.8), roughly in that order of how much
   still-unbuilt prerequisite each one carries.
9. Everything in §5 stays parked until something in 1–8 creates a concrete need for it.
