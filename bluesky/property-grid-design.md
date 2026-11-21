# Properties panel: real Grid design (planning only, not yet built)

Session: 2026-09-05, continuing the View Designer's Properties panel work (designer-plan.md
§6.1 item 5, §4.1). The `PropertiesPanel`/`PropertyRow` implementation shipped earlier the same
session (manual `SubView` rows, no virtualization, real `PropertyEditor`/`PropertyEditorRegistry`
wiring, 76+ tests passing) **stays the current, real, working implementation** - everything below
is a *design for a follow-up replacement*, worked out via discussion, not started.

## What triggered this

Comparing the shipped panel against the real mockup (`bluesky/designer-surface/Main.dc.html`'s
own Properties panel section) surfaced real gaps:

- No collapsible groups for nested/non-POD properties (`bounds`, `style`, `layoutParams`, etc.) -
  shown as flat "(unsupported)" rows instead. Fixed same-session via a hand-rolled
  `PropertyRow::buildGroupHeader()` + recursive `PropertiesPanel::buildPropertyRows()` - works,
  but reinvents chrome (`ChevronGlyph`) that `newui::TreeItem` already provides for free.
- No Delegates section. Fixed same-session (`Class::allDelegates()` + `Delegate::
  describedListeners()`, both already-real reflection APIs) - a flat list after the properties,
  no click-to-jump (no such mechanism exists anywhere in this codebase yet, only in the mockup).
- Checkbox instead of dropdown for bools, swatch preview for colors - fixed same-session
  (`PropertyRow::build()` special-cases `typeid(bool)`/`typeid(newui::Color)`).
- No resizable key/value column divider (real gap in the mockup comparison too - most real
  property grids, including VS's own Properties window, have one). Not started at all yet.

The user's own observation mid-review: this might call for a genuine `newui::Grid`/`Table`
control rather than continuing to hand-roll `PropertiesPanel`'s manual row positioning. What
follows is the resulting design discussion.

## The data: is it flat or hierarchical?

Flat *per object* (`Class::allProperties()` returns a plain `std::vector<const Property*>`), but
genuinely hierarchical for *display*: a property whose `type()` resolves to another registered,
addressable `Class` (e.g. `bounds()` → `Rect`, `style()` → `ViewStyle&`) has its own child
properties, visible once expanded - and that nested Class can itself have further nested
properties. That's exactly `newui::TreeModel`'s shape (`childCount(path)`/`value(path)`, path = a
sequence of child indices) - the same shape `ToolboxModel` already uses for category→entry
nesting, just one more level deep in general.

Delegates (`Class::allDelegates()`) are a separate, non-nested flat list appended after the
property tree - matches the mockup's own layout (a `Delegates` section after the property rows).

**Proposed**: `PropertiesModel : newui::TreeModel` - one Model per selected object, re-pointed
(not rebuilt) on `ViewDesignerController::onSelectionChanged`. A path's `value()` needs more than
a display string (unlike `ToolboxModel`) - enough to build a `CodeToolsVsix::PropertyEditor` on
demand: the real `Property*`, the owning `Class*`, and the `void*` instance it reads/writes
through (which changes per nesting level - a property's own `address(instance)` becomes the
`instance` for its children).

## The real complication: `newui::Item`/`TreeItem` are not Views

Checked directly (`items.h`): `Item`'s own class comment states outright that it isn't a View -
"there's no `this` to give it" to a `ThemedViewStyle`. `TreeItem`/`ListItem`/`TableItem` only ever
*paint themselves* via `paint(ctx, rect, ...)`; none of them can host a real child `SubView`.
`PropertyRow` today is the opposite: a real `SubView` with real live children (`TextField`,
`Toggle`, `DropDownList`). That mismatch is the crux of whether `TreeView` can be reused at all.

**Resolved via discussion, not a hard blocker**: nothing actually prevents adding a real child
`SubView` onto a `TreeView` - it derives plainly from `Control`/`View` and never overrides
`addChild()`/`removeChild()` (confirmed by reading its class - no `childViews_` redirection the
way `ScrollView` has one). The real gap is virtualization/synchronization, not capability:
`TreeView::paint()` only creates `Item`s for currently-visible rows, pooled and released within
that one call - there's no persistent per-row object, no exposed "row rect for path X" query, and
no "visible rows changed" event a live child widget could hook to track its row.

## The design that resolves it: exactly one live editor, not one per row

Real property grids (VS's own Properties window, WinForms `PropertyGrid`) don't keep a live
editor control per row at all - only the *currently selected* row gets a real, live editor
widget; every other row just paints its value (text/checkbox glyph/swatch) via the ordinary
Item mechanism. This sidesteps the virtualization problem entirely: there's only ever zero or one
live child widget to manage, not N recycled across scrolling.

**`TreeView` already has everything needed to drive this** - it already tracks selection
(`selectedPath()`, `onSelectionChanged`) and already resolves a path to a visible row index
(`TreeController::visibleIndexOf()`, referenced by `TreeView::selectRange()`'s own doc comment -
confirms this is real, existing API, not something to add). The mechanism:

1. `PropertyItem : newui::TreeItem` paints every row's *inactive* state - key label + a
   plain-text/checkbox-glyph/swatch rendering of the value, reusing `Item`'s real existing chrome
   (hover/selected fill, indent, expand/collapse triangle - the same thing `PropertyRow`'s
   hand-rolled `ChevronGlyph` reinvents today) - plus reading one shared column-width value (see
   below) to split its own row rect into key/value sub-rects.
2. On `onSelectionChanged`: commit + destroy the previous live editor widget (if any); if the
   newly-selected row is a real editable leaf (not a group header/section header/delegate row),
   create exactly one editor widget (same `TextField`/`Toggle`/`DropDownList` choice
   `PropertyRow::build()` already makes today) and position it over that row's current on-screen
   value-column rect.
3. Getting that rect needs combining already-real, likely-already-public `TreeController` pieces
   (`visibleIndexOf(path)` → visible row index → `itemHeight()`/cumulative offset for Y, current
   bounds for X) - **not yet confirmed exactly which of these are public vs. private**; the next
   real step before implementing is reading `TreeController`'s actual class definition
   (`controllers.h`) to see what's already exposed vs. what (if anything) needs a small, genuinely
   general addition to `newui::TreeView` itself (e.g. a public `rectForPath()`-shaped query) -
   this was in progress when the session paused to write this up.

## The resizable key/value column divider

Confirmed during discussion: this does **not** require a general N-column Grid/Table control.
A real Grid/Table earns its keep with independent per-column headers/widths/sorting/reordering;
this case is a fixed two-column split (key, value), no header row, no sorting, no reordering -
narrow enough to fit entirely inside the `TreeItem` painting model:

- One shared `keyColumnWidth` float, owned by whichever class orchestrates the whole grid (the
  `TreeView` subclass, or its `TreeController`/model) - not per-row, not a general "columns"
  abstraction.
- `PropertyItem::paint()` reads that one shared value to divide its own row rect.
- The drag handle needs no new primitive - whichever class already owns mouse events for the row
  area checks "is this mouse-down near the shared divider X" in its own handler (same shape as
  `CanvasWell`'s own resize-drag, or `newui::Splitter`'s divider drag) and mutates that one float,
  then requests a repaint.

## Placement (once this is actually built)

Same placement convention this whole session has followed throughout: single real consumer, ties
to `PropertyEditor`/`PropertyEditorRegistry` (already `cpp_codetools`-only, single-consumer,
established 2026-09-03) → `PropertiesModel`, `PropertyItem`, and whatever `TreeView` subclass
orchestrates the live-editor-on-selection + resizable divider all belong in `cpp_codetools`
(`extension/NativeEditControls/`), **not** `newui`. The one piece that might genuinely need a
`newui`-side change is a small, generally-useful `TreeView`/`TreeController` row-rect query (if it
doesn't already exist in some usable form) - real second-consumer reasoning applies to *that*
specific query (any `TreeView` consumer could want "where is row X right now" - tooltips, drag-
indicators, overlays), not to the Properties-specific orchestration built on top of it.

## Explicitly not needed

A general `newui::Grid`/`Table` control (independent N columns, headers, sorting, reordering) -
nothing discussed here requires it. Worth its own separate design *if* a real multi-column,
sortable data-table need shows up later (e.g. a data browser) - not a prerequisite for this.

## Status / how to resume

**Nothing from this design has been implemented.** The current, real, shipped, tested
`PropertiesPanel`/`PropertyRow` (manual `SubView` rows, `ChevronGlyph`, recursive
`buildPropertyRows()`/`buildDelegateRows()`, `PropertyRow::Kind` enum) stays exactly as it is and
keeps working - this is a plan for eventually replacing its internals, not an in-progress rewrite.
Nothing needs to be reverted or is left half-done.

To resume: read this file in full, then start by reading `newui::TreeController`'s real class
definition (`D:\code\newui\include\newui\controllers.h`) to confirm what row-rect/visible-index
API is already public vs. needs a small addition - that was the exact next step in progress when
this session paused. From there: build `PropertiesModel` first (standalone, tested, no View
involved yet), then `PropertyItem` (paint-only, tested via the same "render into a real
`BLImage`/`BLContext`, check pixels" pattern already used for `RootViewProxy`/`Shape` this
session), then the live-editor-on-selection + resizable-divider orchestration last.
