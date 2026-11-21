# codetools++ Marking Menus - Design Spec

Design only. No code exists for any of this yet, and the implementation is meant to go on its own branch.
Written from the design canvas (boards A-J, listed in section 9), `pie menu.docx`, reference images `mm1`-`mm5`, and a
research pass on Maya, Fusion 360, Inventor and Blender. The canvas is the visual source of truth; this file is the
written contract.

Items that are assumptions, or that I could not verify, are marked **[open]** and collected in section 8.

## 1. Decisions made

| # | Decision | Why |
|---|----------|-----|
| 1 | **Wedge rings**, not label tiles. The full command name and its chord show in a caption pill under the ring. | Angle-only selection allows a flick from any distance. Tiles are a possible later skin, because the model and the renderer are separate (5.1). |
| 2 | **Designer trigger is the Space bar.** | User choice. Space is unused in the Designer today. |
| 3 | **C++ editor trigger is the right mouse button**, tentatively. Click and release keeps today's classic menu. Drag opens the ring. | Space types a space in a text editor. Fusion 360 uses the same split. |
| 4 | **Ring choice = one trigger, plus a modifier, plus the selection.** Space = context ring, Shift+Space = Edit, Ctrl+Space = Add. | Maya's model: one right-click, and Ctrl/Shift/Ctrl+Shift choose among menus. |
| 5 | **Designer first.** Editor rings are designed but not scheduled. | User choice. The editor has no Find, Go to Line or Undo yet. |
| 6 | **Rings are fixed in v1.** A ring editor is fully designed (section 7) and deferred to v2. | User choice. |
| 7 | **Two tiers maximum.** Sub-rings use at most four directions. | From the source doc. A third tier makes the stroke unrepeatable. |
| 8 | **Every slice gets a keyboard path with no new chord**: hold Space and press arrow keys. A few high-use commands also get direct chords. | Removes "no chord" from the design. |
| 9 | **Add ring category sub-rings** show the three most-used controls plus **All...**, which opens the Toolbox popup. | Toolbox categories have more than four controls. Three plus All keeps the sub-ring at four cardinal directions. The user chose "most-used plus All"; four plus All would need a diagonal, which I avoided. |
| 10 | **2+ selected in a Flex, Grid or Card parent opens Arrange with every slice dimmed.** | The same selection always gives the same ring. Shift+Space still reaches Edit. |
| 11 | **Flex Grow and Shrink change weight by 1, never below 0.** | User choice. |
| 12 | **A vertical flex uses the horizontal ring turned a quarter turn clockwise**, icons included. Earlier is up, Later is down, Grow is right, Shrink is left. | User accepted the default. One rule, no second ring to learn. |
| 13 | **Tap Space keeps the ring open.** Ring outer radius stays 146 px. Chords F2, F7 and Alt+Arrow are accepted. | User choices. |
| 14 | **All shortcuts are configurable, through four layers** (section 6.1): VS's Keyboard dialog for command chords, a Marking rings options page for held trigger keys, the ring editor for slice contents, and a keymap file for `testharness.exe`. | User asked for a UI to manipulate every shortcut. VS already has one for chords, so we register commands with VS instead of rebuilding it. |

## 2. Interaction model

### 2.1 Geometry (real pixels, logical units)

| Item | Value |
|------|-------|
| Ring radius (outer) | 146 px |
| Inner edge of wedges | 40 px |
| Hub circle | 36 px radius |
| Dead zone | 35 px radius. Releasing inside it cancels. |
| Slices | 8, each 45 degrees, centered on the compass points. Sub-rings: up to 4, each 90 degrees. |
| Icon | 28 px, drawn on a 24-unit grid. Label 8.5 px, upper case. |
| Show delay | 250 ms |
| Fade-in | 60 ms |
| Tier-1 opacity once a sub-ring is open | 25% |
| Sub-ring pivot | Where the pointer turned, at least 80 px from the first centre |
| Ring background opacity | About 88% |

The doc suggested a 130 px outer edge. 146 px is what the mockups use, so the labels fit. Treat both as tunable.

### 2.2 Direction resolution

Win32 y grows downward, so flip dy before `atan2f`:

1. `dx = x - cx`, `dy = y - cy`. If `dx*dx + dy*dy < 35*35`, the result is none.
2. `angle = atan2f(-dy, dx)`, normalised into `[0, 2*pi)`.
3. Add half a slice (`pi/8` for 8-way) so the compass points sit at the centre of a slice, then divide by the slice width.
4. Map index 0..7 to E, NE, N, NW, W, SW, S, SE.

Sub-rings use the same code with 90 degree slices over N, E, S, W.

### 2.3 Designer gesture: hold Space

States: `Idle`, `Held`, `RingShown`, `SubRingShown`, plus `Sticky` (2.6).

- `Idle -> Held` on Space key-down when `canvasOwnsKeyboard()` is true and the key is not an auto-repeat
  (`repeatCount == 0`). The modifier keys at that moment choose the ring (2.4). The pointer position is the ring centre,
  or the selection centre if the pointer is off the canvas.
- `Held`: track the pointer. Nothing is drawn.
- `Held -> RingShown` after 250 ms.
- **Release Space** on a slice runs its command. Inside the dead zone it cancels.
- A **flick that ends before 250 ms** runs the slice unseen.
- `RingShown -> SubRingShown` when the pointer turns inside a hub slice past 80 px. The sub-ring is centred at the turn,
  tier 1 drops to 25%, and a dashed breadcrumb runs back to the first centre. Moving back down the breadcrumb closes the
  sub-ring.
- **Cancel** on Esc, focus loss, or window deactivation. Auto-repeat is ignored.
- The gesture never starts while a Properties field, the Outline or the Toolbox has focus, so typing a space there is
  untouched.

Existing hooks: `DesignerEditor::handleKeyDown` already receives `keyMask` and `repeatCount`, and newui has an
`onKeyUp` delegate on `View`. Pointer tracking needs the existing mouse-move path.

### 2.4 Which ring opens

Rules run in order and the first match wins. These are also the shipped defaults for the v2 rules editor.

| # | Condition | Ring |
|---|-----------|------|
| 1 | Shift held with Space | Edit |
| 2 | Ctrl held with Space, or nothing selected | Add |
| 3 | 2 or more selected | Arrange. Every slice dims unless the parent has free geometry. |
| 4 | One selected, parent has an `AnchorLayout` (or no layout) | Pin |
| 5 | One selected, parent has a `FlexLayout` | Flex child |
| 6 | One selected, parent has a `GridLayout` | Grid child |
| 7 | One selected, parent has a `CardLayout` | Card child |

Rules 3-7 follow `policyFor()` and `hasFreeGeometry()`. Alt+Space is deliberately unused: Windows keeps it for the
window menu.

### 2.5 Sub-rings

Hubs are marked with a small chevron on the outer edge of the slice. A sub-ring has at most four directions and does not
open another. It ends the gesture: release runs the item.

### 2.6 Tap Space: sticky ring

A press and release that never leaves the dead zone leaves the ring open. A click on a slice runs it, and Esc closes it.
This suits a first try and toggle rings such as Pin. **[open]** I could not confirm Blender's tap timeout from its
manual, so the exact tap threshold is a tuning value, not a fact.

### 2.7 Suspended while the ring is open

Canvas hover highlights, snapping, and drag-select are suspended, so the pointer moving toward a slice does not fight the
canvas. Ghost preview draws only once the ring is visible, so a fast flick never shows it.

### 2.8 C++ editor trigger: right button

| Input | Result |
|-------|--------|
| Click and release, pointer stays in the dead zone within 250 ms | Classic context menu, unchanged |
| Press and drag out of the dead zone | Ring for the caret state, flick runs unseen |
| Press and hold still | Ring appears after 250 ms. A **More** hub opens the classic menu. |

The ring is chosen from the caret state: Navigate (no selection), Select (text selected), Fix (caret on a diagnostic).

### 2.9 Keyboard path

Hold Space (Designer) and press arrow keys. One arrow gives a cardinal, two together give a diagonal. Releasing Space
runs the slice. A second direction while Space is held enters the sub-ring for a hub. Esc, or releasing with no direction,
cancels. This gives every slice a keyboard route with no assigned chord. **[open]** The editor has no equivalent, because
Space is a typing key there.

## 3. Ring catalog

`Command id` is a proposal. It should be the same id the menus and shortcuts use, so the ring editor (section 7) can
list it.

### 3.1 Designer rings

**Arrange** - 2 or more selected, parent has free geometry. The last-selected control is the dominant one and never moves.

| Dir | Label | Command id | Real operation | Enabled when |
|-----|-------|-----------|----------------|--------------|
| N | Top | align.top | `computeAlign(..., AlignKind::Top)` | 2+ free-geometry |
| NE | Center | align.hcenter | `AlignKind::HorizontalCenter` | 2+ |
| E | Right | align.right | `AlignKind::Right` | 2+ |
| SE | Middle | align.vmiddle | `AlignKind::VerticalMiddle` | 2+ |
| S | Bottom | align.bottom | `AlignKind::Bottom` | 2+ |
| SW | Space (hub) | - | sub-ring Space | 3+ (dims below) |
| W | Left | align.left | `AlignKind::Left` | 2+ |
| NW | Size (hub) | - | sub-ring Size | 2+ |

Sub-ring **Space**: E `distribute.h`, S `distribute.v` (`computeDistribute`). Sub-ring **Size**: N height, E width, S both
(`computeMatchSize`, `MatchSizeKind`). Each applies as one undoable step.

**Pin** - one control, parent is an `AnchorLayout`. Slices toggle flags in `AnchorLayoutParams::setAnchors`.

| Dir | Label | Effect |
|-----|-------|--------|
| N / E / S / W | Top / Right / Bottom / Left | Toggle `Anchor::Top` / `Right` / `Bottom` / `Left` |
| NE | Ctr X | Toggle `Anchor::CenterX` |
| SE | Ctr Y | Toggle `Anchor::CenterY` |
| NW | Fill | Set Left, Top, Right and Bottom |
| SW | None | Set `Anchor::None`. Checked in `layout.cpp`: with no anchors the child keeps its current position and size, so this frees the control from the container. |

Checked slices mirror the current flags. Default is Left and Top. Opposing edges set together stretch. After a change,
margins must be recomputed so the control stays where it is (see `applyFreePositionAnchorParams`).

**Flex child** - one control, parent is a `FlexLayout`. Drag is `LinearReorder` here, so the ring reorders and edits
`FlexLayoutParams::weight` (`setWeight`).

| Dir | Label | Effect |
|-----|-------|--------|
| W / E | Earlier / Later | Move one place in the child order (`reorderChild`) |
| NW / NE | First / Last | Move to the start / end |
| N / S | Grow / Shrink | Weight plus or minus 1, never below 0 |
| SE | Fill | Weight 1 |
| SW | Fixed | Weight 0 |

**Vertical flex:** the same ring turned a quarter turn clockwise, icons rotated with it: W to N, E to S, NW to NE, NE to SE,
SE to SW, SW to NW, N to E, S to W. So Earlier is up, Later is down, First is NE, Last is SE, Grow is right, Shrink is
left, Fill is SW and Fixed is NW.

**Grid child** - one control, parent is a `GridLayout`. Policy is `GridCell`.

| Dir | Label | Effect |
|-----|-------|--------|
| N / S / W / E | Up / Down / Left / Right | Move to the adjacent cell. Dims when it would leave the grid. |
| NE / NW | Col + / Col - | `columnSpan` plus or minus one |
| SE / SW | Row + / Row - | `rowSpan` plus or minus one |

Uses `setRow`, `setColumn`, `setRowSpan`, `setColumnSpan`. Spans clamp at 1 and at the track count.

**Card child** - one control, parent is a `CardLayout`. Dragging is refused, so the ring works on pages.

| Dir | Label | Effect |
|-----|-------|--------|
| N | Show | Make this page active (`CardLayout::show(index)`) |
| NW / NE | Prev / Next | `previous()` / `next()`. Both wrap around, as they do today. |
| W / E | Earlier / Later | Reorder the page |
| SW | Add | New page |
| SE | Clone | Duplicate the page |
| S | Delete | Delete the page |

**Add** - nothing selected, or Ctrl+Space. Slices are the real Toolbox categories from `ToolboxRegistry::categories()`.

| Dir | Label | Effect |
|-----|-------|--------|
| N | Contain (hub) | Sub-ring: SubView, ScrollView, TabControl, All |
| NE | Menus (hub) | Sub-ring: Toolbar, MenuBar, ToolbarButton, All |
| E | Input (hub) | Sub-ring: TextField, TextControl, DropDownList, All |
| SE | Data (hub) | Sub-ring: ListView, TreeView, All |
| W | Basic (hub) | Sub-ring: Button, Label, Toggle, All |
| S | Paste | `Ctrl+V`. Dims when the clipboard is empty. |
| SW | Layout (hub) | Sub-ring Anchor, Flex, Grid, Card. Current one is checked. |
| NW | Parent | Select the parent container. Alt+Up. |

Each category sub-ring holds the **three most-used controls** in that category, plus **All...** on S, which opens the
Toolbox popup for that category. The controls listed are defaults until usage data exists. FlexLayout (Vertical and
Horizontal) lives under All. The grouping was checked against the `@reflect category=` annotations in newui: containers
(SubView, ScrollView, TabControl), basic (Button, Toggle, Label, Image), textinput (TextField, TextControl, DropDownList,
Progress, Slider, Stepper), data (ListView, TreeView), menutoolbar (Toolbar, MenuBar, ToolbarButton, ToolbarSeparator,
SegmentedControl). A class can carry more than one category, so a control may appear in two sub-rings.

**Edit** - Shift+Space. The same for every selection.

| Dir | Label | Effect / chord |
|-----|-------|----------------|
| N | Dupe | `duplicateSelection`, Ctrl+D |
| E | Copy | Ctrl+C |
| SW | Cut | Ctrl+X |
| SE | Paste | Ctrl+V. Dims when the clipboard is empty. |
| S | Delete | Del |
| NE | Order (hub) | Sub-ring: N Bring to Front, E Bring Forward, S Send to Back, W Send Backward (`computeZOrder`) |
| W | Events (hub) | Jump to a delegate handler. F7. Dims until the C++ editor has GotoLine. |
| NW | Name | Focus the Name property in the Properties grid. F2. |

### 3.2 Editor rings (designed, not scheduled)

| Ring | Dir | Label | Effect |
|------|-----|-------|--------|
| Navigate | N / S | Prev / Next | Previous / next sibling symbol in the cpptools outline |
| | W / E | Parent / Child | Enclosing symbol / first child symbol |
| | SW / SE | Def / Refs | Go to definition / find references (clang cursor at the caret) |
| | NW / NE | Back / Fwd | Jump history |
| Select | N / S | Comment / Format | Toggle line comment / format selection |
| | W / E | Outdent / Indent | |
| | NE / SE | Find / Replace | Wait on the editor's Find engine, so ship dimmed |
| | SW / NW | Copy / Wrap (hub) | Wrap sub-ring: braces, if, for, namespace |
| Fix | N / S | Prev / Next | Step through the file's diagnostics |
| | E | Fix | Apply clang's suggested edit |
| | W | Copy | Copy the message |

The Navigate ring uses the same four directions as tree navigation in the Designer, so the gesture carries over.

## 4. Visual spec

- **Ring:** dark, about 88% opaque, over the canvas. Wedge edges 1 px in a mid grey.
- **Slice states:** normal, active (accent fill plus a bright arc on the outer edge), disabled (darker, greyed icon and
  label), checked (dim accent fill plus a tick).
- **Hub:** shows the ring name, and a line of context underneath (for example "2 selected" or "page 2 of 3").
- **Caption pill:** appears under the ring once a slice is active. Shows the full command name and the chord. A slice with
  no direct chord shows its Space+arrows route instead (editor rings show "no chord"). A disabled slice shows no caption.
- **Ghost preview:** a dashed accent outline of the result on the canvas, drawn only while the ring is visible. This follows
  the existing cue pattern (`LayoutEditingPolicy::drawCue`, `SelectionOverlay`).
- **Flick trail:** a thin light line from the centre to the pointer.
- **Icons:** monochrome, one vocabulary. Solid boxes are the controls, dashed boxes are parents or ghosts, thin lines are
  guides, arrows show direction. They are drawn with plain paths on a 24-unit grid. About 60 are needed.

## 5. Architecture notes (design level)

### 5.1 Separation

Four parts, so a different look (for example label tiles) is a renderer swap and not a rewrite:

1. **Model:** rings, slices (direction, command id, label, icon, hub, enabled rule, checked rule). Pure data, loaded from a
   file (section 7).
2. **Context resolver:** selection plus parent layout plus modifiers to a ring id (2.4).
3. **Input controller:** the state machine in 2.3 and 2.8. It owns timing, the dead zone, direction maths and sub-ring
   pivots. It draws nothing.
4. **Renderer:** an overlay view above the design surface, like `SelectionOverlay`, that draws the ring, the ghost and the
   trail from the controller's state.

### 5.2 Commands and undo

Each slice runs an existing operation and pushes one `UndoableAction` through the same `undoStack_` the menus use, so
undo, redo and the future IOleUndoManager bridge need no changes. A compound gesture is one step.

### 5.3 Existing code the design leans on

| Need | Where it lives |
|------|----------------|
| Align, distribute, match size, z-order | `DesignerArrange.h`: `computeAlign`, `computeDistribute`, `computeMatchSize`, `computeZOrder` |
| Free geometry test | `hasFreeGeometry()` |
| Which gesture a parent allows | `policyFor()` in `LayoutEditingPolicy.h` |
| Anchor sync after a change | `applyFreePositionAnchorParams`, `syncChildLayoutParams` |
| Copy, cut, paste, duplicate, delete | `DesignerEditor` (`copySelection`, `cutSelection`, `pasteFromClipboard`, `duplicateSelection`, `deleteSelection`) |
| Right-click menu with Order, Align, Space Evenly, Make Same Size | `DesignerEditor::showComponentContextMenu` |
| Keyboard ownership | `canvasOwnsKeyboard()` |
| Toolbox categories | `ToolboxRegistry::categories()` |
| Grid row and column verbs | `GridLayoutEditor` verbs via `ComponentEditor` |
| Symbol tree, diagnostics | `cpptools::Parser` |

### 5.4 Work that does not exist yet

Space handling and any ring code. Select-parent and sibling navigation on the view tree. **Change layout is not undoable
today**, so the Add ring's Layout sub-ring inherits that. Jump to code needs the editor's GotoLine. Find and Replace need a
Find engine. Most-used tracking for the Add sub-rings.

Verified in the code as existing: `FlexLayoutParams::setWeight`, `GridLayoutParams::setRow / setColumn / setRowSpan /
setColumnSpan`, `View::reorderChild`, `CardLayout::show / next / previous`, `AnchorLayoutParams::setAnchors`.

## 6. Keyboard chords

The universal path is in 2.9. Direct chords are for the commands used all day.

| Command | Chord | Status |
|---------|-------|--------|
| Duplicate, Cut, Copy, Paste | Ctrl+D, X, C, V | Exists |
| Undo, Redo | Ctrl+Z, Ctrl+Shift+Z | Exists |
| Order | Ctrl(+Shift)+PgUp / PgDn | Exists |
| Delete | Del | Exists |
| Focus Name property | F2 | Accepted |
| Jump to code | F7 | Accepted. Waits on the editor. |
| Select parent, first child | Alt+Up, Alt+Down | Accepted |
| Previous, next sibling | Alt+Left, Alt+Right | Accepted |
| Align lefts, rights, tops, bottoms | Alt+Shift+Left, Right, Up, Down | Proposed |
| Center, middle | Alt+Shift+H, Alt+Shift+M | Proposed. Check for clashes. |
| Go to definition, find references | F12, Shift+F12 | VS default |
| Toggle comment, format selection | Ctrl+K Ctrl+C, Ctrl+K Ctrl+F | VS default |
| Find, replace | Ctrl+F, Ctrl+H | VS default |
| Indent, outdent | Tab, Shift+Tab | VS default |
| Apply suggested fix | Ctrl+. | VS default |
| Navigate back, forward | Ctrl+-, Ctrl+Shift+- | VS default. Verify in your keymap. |

**[open]** I did not check any chord against the VS keymap. The Alt+Shift ones are still only proposals.

### 6.1 Where shortcuts are configured

Board K. Each kind of key goes to the place that already suits it, and nothing is stored twice.

| Layer | Keys | Where the user changes it | Stored |
|-------|------|---------------------------|--------|
| 1. Command chords | Ctrl+D, F2, Alt+Shift+Left, F12 and so on | VS: Tools > Options > Environment > Keyboard | VS user settings |
| 2. Ring trigger keys | Space, Shift+Space, Ctrl+Space, Space+arrows, tap to keep open, delay, dead zone, radius | A **Marking rings** options page | VS options storage |
| 3. Slice contents | What each direction does | Ring editor (v2, section 7) | User JSON5 file |
| 4. Outside VS | `testharness.exe` | A keymap file next to the exe | File |

**Why VS's dialog for chords.** It already gives conflict display, per-scope bindings, and export and import, and it
roams with the user. Rebuilding it would be a lot of work for a worse result.

**Why the trigger keys are separate.** Holding Space and pressing arrows is a gesture, not a chord, so the Keyboard dialog
cannot express it.

**Command table.** One table of stable ids, for example `CodeTools.Designer.AlignLefts`, mapping to a native handler.
The menus, ring slices, chords and the harness all call the same handler. The ring editor's command picker (board J) reads
this table. The ring caption shows the chord the user has actually bound.

**Flow inside VS.** A chord bound in the Keyboard dialog is consumed by VS's key filter and delivered to
`CodeToolsEditorPane` as `IOleCommandTarget.Exec` with the command id. The pane already routes Undo, Redo, Cut, Copy, Paste,
Find, Replace and GotoLine this way (`StubCommands`). Unbound keys, including Space and the arrows, reach the canvas
directly. The Designer's chords are hardcoded in `DesignerEditor::handleKeyDown` today and would move onto this path with the
same defaults.

**Scale.** About sixty new Designer commands: Edit 7, Order 4, Align 6, Distribute 2, Size 3, Pin 8, Flex 8, Grid 8, Card 8,
tree navigation 4, Name and Events 2. Most ship with no chord and are reached through Space plus arrows. The editor rings
mostly reuse commands VS already has (F12, Shift+F12, Ctrl+K Ctrl+C and so on).

**Not yet present.** The extension has no `.vsct` file, so no command is registered with VS yet.

**Checked against Microsoft Learn** (research pass, 2026-09-20):
- A `.vsct` `Button` gives a command a name. The `CommandWellOnly` flag makes it available only for customization, such as
  binding a key, so chord-only commands need no menu placement.
- A `<KeyBinding>` in `<KeyBindings>` can set `editor` to the GUID of an editor factory, which makes the default binding
  available only in that editor.
- `IVsFilterKeys2.TranslateAcceleratorEx` translates a key message to a command and can run it. Command routing goes tool
  window, then document window, then hierarchy, then global.
- `EnvDTE.Command.Bindings` returns a command's bindings as strings such as `Global:: CTRL+SHIFT+ALT+Y`, for commands that
  appear in the Keyboard page. This is how the ring caption can read the user's actual chord.
- The Keyboard dialog has a "Use new shortcut in" scope list, a "Shortcut currently used by" conflict box, and export and
  import through `.vssettings`.

**Not verified. These decide whether this design holds:**
1. **Does VS's key filter run before a child HWND on a separate message-loop thread?** This is the biggest risk.
   `EditThreadHost` runs the native surface on its own thread, and a loop that never calls `TranslateAccelerator` will not
   translate accelerators. The Undo and Redo path suggests routing works, but that is not proof for arbitrary chords. A
   spike must settle it before anything else is built on this layer.
2. **Global shortcuts cannot use Enter, Tab, Home, End, PgUp, PgDn or the arrow keys** in VS's dialog. If that restriction
   also applies to editor-scoped bindings, the accepted Alt+Arrow chords and the Alt+Shift+Arrow chords could not be
   remapped through the dialog. Fallbacks: keep those few in a native key table with our own remap UI, or pick chords
   without those keys. Space+arrows is unaffected, because it is raw key handling.
3. Whether the editor scope appears in the dialog's "Use new shortcut in" list. The docs imply it but do not say so.
4. Whether an SDK-style net472 `AsyncPackage` project builds a `.vsct`. Nothing found says it cannot.
5. Whether the dialog has a Reset button. The docs pass did not find one, so the board K mockup does not show one.

## 7. v2: ring editor

Fully designed on boards G and J, not built in v1.

- **Ring list** grouped Designer, C++ Editor, Sub-rings, with a modified dot and Reset ring.
- **Sector inspector:** command (picked from the shared command table), command id, enabled-when, close-after-run,
  stay-open-for-toggles, opens-sub-ring, icon and label, sector control (add, remove, duplicate, move, make hub), and
  timing and size sliders (show delay, dead zone, ring radius).
- **Rules editor:** the ordered list in 2.4, with defaults read-only and user rules placed above them. Conditions can test
  selection count, parent layout, free geometry and the selected control's class.
- **Storage:** a JSON5 file in the Resources folder, like the `.newui` layouts. Shipped defaults are never edited. A user
  file overrides them ring by ring. Sketch:

```json5
{
  rings: {
    arrange: {
      title: "ARRANGE",
      slices: {
        N:  { command: "align.top", icon: "align-top" },
        SW: { hub: "space", enabledWhen: "free >= 3" },
      },
    },
    space: { span: 90, slices: { E: { command: "distribute.h" }, S: { command: "distribute.v" } } },
  },
  rules: [
    { when: "selection == 0", ring: "add" },
    { when: "selection >= 2 && freeGeometry", ring: "arrange" },
  ],
}
```

- **Checks:** one command per direction (replace after confirmation); hubs need children; at most four directions and two
  tiers in a sub-ring; Delete may not sit on a diagonal; import shows a diff; a practice canvas runs the ring exactly as
  the Designer would, including the 250 ms rule.

## 8. Open questions and unverified items

1. **Add sub-rings, three plus All.** Decision 9 says "most-used plus All". I drew three plus All so the ring stays at four
   cardinal directions. Say so if you want four plus All on a five-slice ring.
2. **Tap timeout for sticky.** From Blender, unverified. Tune by hand.
3. **Maya specifics.** I could not verify Maya's key-repeat handling, its display-delay default, or its number of
   directions per menu.
4. **VS keymap.** No chord was checked against VS. The Alt+Shift+Arrow, Alt+Shift+H and Alt+Shift+M chords are proposals.
   Ctrl+Alt+Arrow is avoided on purpose because some graphics drivers use it to rotate the screen, which I did not test.
5. **Editor keyboard path.** None, since Space types there.
6. **Editor right-button behaviour** is tentative. Confirm once the editor has a context menu of its own to preserve.
7. **Layout change is not undoable** today (section 5.4).
8. **VS key routing to the hosted HWND, and whether editor-scoped bindings can use arrow and PgUp/PgDn keys** (section 6.1, items 1-2). Spike before building the chord layer.
9. **Hit testing edge cases:** pointer leaving the canvas or window mid-gesture, and multi-monitor DPI. Not designed.
10. **Card Next and Prev wrap around** because `CardLayout` does. Decide if the ring should stop at the ends instead.

## 9. Mockup index

Canvas: https://claude.ai/artifact/JLjBDJ55kbKPAQGBiJ96PT (private to the owner unless shared).

| Board | Content |
|-------|---------|
| A | Designer in context: Arrange ring, ghost preview, dominant control, disabled slice, caption |
| Ring | The shared ring part all boards use |
| B | Nine rings: Arrange, Pin, Flex row, Flex column, Grid, Card, layout-owned Arrange, Add, Edit |
| C | Timing, fast versus paused gesture, tier-2 sub-rings (Order, Size, Layout, Containers with All) |
| D | C++ editor in context: Navigate ring over the outline tree |
| E | Editor rings: Navigate, Select, Fix |
| F | Alternate forms: label tiles over the classic menu, satellite sub-ring, double ring |
| G | Ring editor, first pass |
| H | Triggers: Space in the Designer, right button in the editor, which ring opens |
| I | Keyboard access and chord proposals |
| J | Ring editor detail: rules, command picker, storage, checks |
| K | Key mapping: the four layers, the flow from a chord to a handler, the VS Keyboard dialog, the Marking rings options page |
