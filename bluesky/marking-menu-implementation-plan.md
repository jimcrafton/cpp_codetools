# Marking Menus - Implementation Plan

Companion to `marking-menu-design.md` (the contract) and the design canvas. This file says what to build, in what order,
and how each step is proven. It is written for the implementation branch, which the user creates. Nothing here has been
started, and Claude does not commit or push.

Scope is **Designer v1**: the Space-bar rings, the caption, the keyboard path, and the VS chord layer. The C++ editor rings
and the v2 ring editor are out of scope for this plan.

## 1. Ground rules

Taken from `CLAUDE.md` and the working agreements, so the branch does not have to rediscover them.

- **Conventions:** private members end in an underscore; counts and indices are `std::size_t`; invariants `throw
  std::runtime_error("Class::method: ...")`; no `std::min` or `std::max`; comments are short and only where the reason is
  not obvious.
- **Where new code goes:** `extension/NativeEditControls/`, namespace `CodeToolsVsix`, beside `DesignerArrange` and
  `LayoutEditingPolicy`. Tests go in `unittests/` and are added to the `nativeeditcontrols_tests` target in
  `unittests/CMakeLists.txt`.
- **Build:** the PowerShell vcvars recipe in `CLAUDE.md`. Always build `nativeeditcontrols_tests` **and** `testharness`,
  because the user runs the harness. Run the test exe directly, not through `ctest`.
- **Tests prove logic, not input or looks.** Do not test keyboard or mouse handling by calling `onKeyDown` or
  `onMouseMove` directly, since there is no real message pump and that approach has missed real bugs before. A pure state
  machine fed plain event structs is fine. Wiring to views is verified by hand in `testharness`. A test that asserts an
  internal style or state field does not prove something looks right, so visual checks are the user's own look, or a pixel
  comparison of a real render.
- **newui changes** go through the newui repo, and the user pushes and pulls them into `3rdparty/newui`. Never copy edited
  files into the vendored tree. The plan tries to need none.
- **Threading:** everything native runs on `EditThreadHost`'s thread. VS calls arrive through `RunAndWait`.

## 2. Architecture recap

Four parts, so a different look is a renderer swap (design spec 5.1):

| Part | Files (new) | Depends on |
|------|-------------|------------|
| Geometry | `MarkingMenuGeometry.h/.cpp` | nothing |
| Model | `MarkingMenuModel.h/.cpp`, `DesignerRings.cpp` (default rings) | geometry |
| Context resolver | `MarkingMenuContext.h/.cpp` | `policyFor`, `hasFreeGeometry`, selection |
| Controller | `MarkingMenuController.h/.cpp` | geometry, model, an injected clock |
| Renderer | `MarkingMenuPainter.h/.cpp` | model, controller state |
| Commands | `DesignerCommands.h/.cpp` | existing `DesignerEditor` operations |

**The overlay slot.** `RootView` has exactly one `Overlay`, and `SelectionOverlay` already holds it. An overlay also has no
mouse routing of its own. So the ring is **not** a second overlay: `MarkingMenuPainter` is called from the end of
`SelectionOverlay::paint`, through a provider hook like `setActiveDragCuesProvider`, and input comes through the
`DesignerEditor` handlers on the root view. No newui change is needed for this.

## 3. Milestones

Each milestone ends with a stated proof. Sizes are relative (S, M, L), not time.

### M0. Spikes (settle the risks before building)

Three small, throwaway experiments. Each ends in a short written result and a decision. Do these first, in this order.

**S1. The Space input path (S).** In `testharness`, log what the Designer canvas receives while Space is held: key-down with
`repeatCount`, key-up, the modifier mask, and mouse-move with no button pressed. Check that key-up reaches
`root->onKeyUp` when nothing has focus, that `canvasOwnsKeyboard()` is true then, and what happens to the pointer position
when it leaves the window. Proof: a log the user can read. **If key-up or button-less mouse-move do not arrive, this is the
one place a newui change might be needed.**

**S2. VS key routing (M).** In the VSIX, add a single `.vsct` command with `CommandWellOnly`, give it a default binding
scoped to the editor factory, and see whether `CodeToolsEditorPane.Exec` receives it while the native window on
`EditThreadHost`'s thread has focus. Then try one chord that uses an arrow key and one that uses PgUp, bound in an
editor scope through the Keyboard dialog, to learn whether VS's restriction on those keys covers scoped bindings. Also
confirm an unbound key (Space) still reaches the canvas. Proof: yes or no for each of the four questions. The result decides
whether M9 uses VS chords, our own remap, or a mix. See design spec 6.1, items 1-2.

**S3. Rendering feasibility (S).** In `testharness`, draw one hard-coded ring through the `SelectionOverlay` hook: wedge
paths with alpha, 8.5 px text, and icons. Settle how icons are drawn. The design's icons are path strings on a 24-unit grid.
`ToolboxRegistry` already loads SVG icons through `Bundle`, so decide between shipping the ring icons as SVG files in
`Resources/Images/icons/` or embedding the path strings. The drop shadow in the mockup is a blur, so also check what Blend2D
offers and drop it if it is costly. Proof: the user looks at it and says whether it reads as the mockup.

### M1. Pure core (M)

Geometry: direction from a point and a centre, with the y flip, the dead zone, the half-slice offset, and 4-way sub-rings.
Model: rings, slices, hubs, enabled and checked predicates. Resolver: the rules table in design spec 2.4. Controller: the
state machine (`Idle`, `Held`, `RingShown`, `SubRingShown`, `Sticky`) driven by plain event structs and an injected clock,
so the 250 ms rule can be tested without waiting.

Tests (`test_marking_geometry.cpp`, `test_marking_controller.cpp`, `test_marking_context.cpp`): all eight directions and the
boundaries between them; the dead zone; a flick under and over 250 ms; a pause; sub-ring pivot and backtrack; tap-to-stick;
cancel on Esc; auto-repeat ignored; the modifier and selection combinations that choose each ring, including the
layout-owned Arrange case. Proof: tests pass. No UI yet.

### M2. Renderer (M)

`MarkingMenuPainter` draws a ring from a model plus controller state: wedges, active arc, disabled and checked states, hub,
chevrons, icons, labels, breadcrumb, and the caption pill. Wire it into `SelectionOverlay`. Add a temporary debug key in the
harness that shows a ring at the pointer. Proof: the user compares it with board A and the Ring part. If the same code
also renders to an image, a pixel comparison against a saved render is a useful regression guard.

### M3. Space gesture and the Edit ring (L)

Wire `DesignerEditor::handleKeyDown` and key-up, pointer tracking, and the `canvasOwnsKeyboard()` gate. Cancel on Esc, focus
loss and deactivation. Suspend hover and snapping while a ring is open. Build the **Edit ring** end to end, because it only
reuses commands that exist: Duplicate, Copy, Cut, Paste, Delete, and the Order sub-ring. Events and Name are present but
dimmed or stubbed. One `UndoableAction` per slice through the existing `undoStack_`. Proof: in `testharness` the user holds
Shift+Space, flicks, and the control duplicates; undo reverses it; a quick flick draws nothing.

### M4. Command table (M)

One table of stable ids to handlers. Route the existing chords in `handleKeyDown`, the right-click menu, and the ring slices
through it, with no behaviour change. Proof: existing tests still pass; the menu and shortcuts behave as before. This step
makes every later ring a matter of data.

### M5. Arrange ring (L)

The Arrange ring with the Space and Size sub-rings, using `computeAlign`, `computeDistribute` and `computeMatchSize`. Ghost
preview from the returned `BoundsChange` list, drawn only while the ring is visible. Enabled rules match today's menu (two
or more, three for distribute). The layout-owned dimmed variant for Flex, Grid and Card parents. Proof: tests for the
enabled and dimmed rules; the user aligns two controls with a flick and sees the ghost first when they pause.

### M6. Pin ring (M)

Toggle `Anchor` flags through `AnchorLayoutParams::setAnchors`, keep margins in step with `applyFreePositionAnchorParams`,
show current flags as checked, and support the sticky ring for multiple toggles. Proof: tests on the flag arithmetic (Fill,
None, opposing pairs); the user toggles edges and the control stays put.

### M7. Flex, Grid and Card rings (L)

Flex uses `setWeight` (plus or minus 1, minimum 0) and `reorderChild`, including the vertical ring as the horizontal one
turned a quarter turn. Grid uses `setRow`, `setColumn`, `setRowSpan`, `setColumnSpan`, with edge dimming and span clamps.
Card uses `show`, `next`, `previous` and page reorder, add, clone and delete. Proof: tests for each rule; the user tries
each layout kind in the harness.

### M8. Add ring (L)

The five category hubs, each opening three controls plus All, using `ToolboxRegistry::categories()` for the lists. All opens
the Toolbox popup. Paste, Parent, and the Layout sub-ring. **Decide first** whether to make layout swap undoable, since it is
not today and the Layout sub-ring would inherit that; if not, mark the slice clearly. Most-used tracking is a small
persistent counter. Proof: adding a control by flick and pick; the counters change the sub-ring order.

### M9. Keyboard path and the chord layer (L, depends on S2)

Space plus arrows picks a slice, with sub-rings and cancel. Tap-to-stick. Then the chord layer: the `.vsct` commands, the
`IOleCommandTarget` extension on `CodeToolsEditorPane`, default bindings scoped to the editor factory, the **Marking rings**
options page, the DTE lookup for the caption, and a keymap file for the harness. If S2 shows the arrow and PgUp restriction
applies, keep those few chords in a native table with our own remap. Proof: the user rebinds a chord in VS and the Designer
follows; Space and its modifiers are changed on the options page.

### M10. Polish (M)

Tuning of delay, dead zone and radius; DPI and multi-monitor behaviour; the pointer leaving the window mid-gesture; long
label clipping; the Events and Name slices once the editor can jump to code. Proof: a checklist the user runs.

## 4. Order and dependencies

```
S1, S2, S3  ->  M1  ->  M2  ->  M3  ->  M4  ->  M5  ->  M6
                                              \->  M7
                                              \->  M8
                             M3  ->  M9 (also needs S2)  ->  M10
```

- The spikes run first because each can change a later step. S2 in particular can change M9 but not M1 to M8, so M1 can
  start while S2 is being answered.
- M4 comes before the individual rings so each ring is only data plus its previews.
- M5, M6, M7 and M8 are independent of each other once M4 is done, so they can be ordered by what the user wants to try first.
  Arrange is first because it has the clearest ghost preview and exercises the dimming rules.
- The Edit ring comes before any layout ring in M3 because it needs no new commands.

## 5. Risks

| Risk | Where it bites | Mitigation |
|------|----------------|------------|
| VS's key filter does not reach the hosted window on its own thread | M9 chords | S2 first. Fallback is a native key table and our own remap page. |
| VS refuses arrow, PgUp and PgDn keys in bindings, even scoped | Alt+Arrow and Alt+Shift+Arrow chords | S2 tests it. Fall back to our own remap or different chords. |
| Key-up or button-less mouse-move do not reach the root | M3 | S1 first. This is the only known place a newui change might be needed, and it goes through the newui repo. |
| One overlay slot, already used | M2 | Paint the ring from `SelectionOverlay` through a provider hook. |
| Icons as paths do not fit Blend2D loading | M2 | S3 decides between SVG files and embedded path strings. |
| Layout swap is not undoable | M8 | Decide before M8: fix it, or mark the slice. |
| Blur shadow is costly | M2 | Drop the shadow; it is decoration. |
| Timing feels wrong on real hardware | M10 | The values are settings, not constants. The mockups cannot answer this. |

## 6. Definition of done for v1

- Space opens the right ring for each selection, and Shift+Space and Ctrl+Space open Edit and Add.
- A flick under 250 ms runs unseen; a pause shows the ring; the ghost preview shows only when visible.
- All Designer rings in the design spec exist, with the dimming and enabled rules.
- Every ring action is one undo step.
- Space plus arrows reaches every slice; tap keeps the ring open.
- Chords are configurable in VS's Keyboard dialog (or the fallback), and the trigger keys on the options page.
- The right-click menu still works, unchanged.
- The unit tests for the core, resolver, controller and each ring's rules pass, and the user has tried every ring in
  `testharness`.

## 7. Not in this plan

The C++ editor rings and their right-button trigger; the v2 ring editor and its JSON5 storage; label-tile or other
skins; anything that depends on the editor having Find, Go to Line or Undo.

## 8. Bookkeeping

When work starts, add the milestones to `bluesky/project-tracker.xlsx` in place (the file must be closed in Excel to be
edited), and keep it in step at the end of each session.
