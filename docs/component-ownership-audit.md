# Components held outside the ownership tree (audit, 2026-12-18)

The rules are in `CLAUDE.md`, "UI classes are views" (the same as curvy's, from its `docs/newui-component-ownership-plan.md`
section 11 and `docs/component-ownership-audit.md`). In short: every `newui::Component` has an owner, or is a child view of
a parent view; nothing holds one in a `unique_ptr` / `shared_ptr` or by value, or `delete`s it; events are Delegates;
an object refers only to something that outlives it, or the target tells it through `onFreeing`.

`tools/checkViewOwnership.py` (ported from curvy) checks `extension/NativeEditControls`, `ide` and `src`. Everything it
found on 2026-12-18 is in its `ALLOWED` list, which only shrinks: take an entry out as its fix lands (the script fails
on a stale entry). Below, the same findings grouped by the plan that fixes them, plus what the script cannot see.
Line numbers move; re-check before editing. Ticks mark what is fixed.

## Designer area (Designer plan, phases 1-3)

Classes that hold views but are not views (rule `views`):
- [x] The designer is `DesignerView`, a `SubView` owned by the tab's RootView (phase 1, 2026-12-18). `DesignerEditor`
      stays as a thin `NativeEditor` host that subscribes to the view's `onFreeing` (still reported: it goes with the
      NativeEditor/CppEditor plan).
- [x] `MenuDesigner`: a `SubView` layer owned by the canvas well; its columns etc. are its children.
- [ ] `ComponentEditor`, `SelectionOverlay` (a `newui::Overlay`, not a Component), `ViewDesignerModel` (holds views:
      it is a `Model`, so its selection is plain data or it subscribes to `onFreeing`).
- [ ] `ColorEditorDialog`, `GradientEditorDialog`, `GridTracksEditorDialog`, `NewControllerDialog`: likely
      `// @ui role=dialog` markers, after checking that each is a stack modal dialog with a plain session.

Components in smart pointers or by value (rule `owned`):
- [x] `hoverGhost_` and `menuDesigner_`: owned components, plain pointers.
- [x] `viewDesignerController_` and `documentController_`: `createOwned`.
- [x] `ViewDesignerModel`, `DocumentOutlineModel`, `DocumentOutlineController`: `new` handed straight to the adopter.
- [ ] `NativeEditor::rootView_` (`unique_ptr<RootView>`) and `controlMap_`: the editor host; decision pending (plan
      phase 1: convert `NativeEditor`/`CppEditor` too, or later).
- [ ] Tests and helpers that make models with `make_unique` (`PropertiesModel`, `DocumentOutlineModel`,
      `StringListModel`, `StringTreeModel`, ...): move to a `TestOwner`.

Hand deletes (rule `deletes`):
- [x] DesignerView `scratch`, `sample`, `created`, `probe`, `child`; MenuDesigner `view`; PropertiesGrid
      `liveEditorView_` (now freed after the event that ended the edit) and `popup`; IssuesPopup `popup`.
- [x] DesignerClipboard `view` (and it is a namespace now, not a static-only class).
- [ ] PropertyEditor `popup` (2); ColorChoices `item`; ColorEditorDialog /
      GradientEditorDialog `child`: `free()`.

`std::function` events (rule `events`):
- [x] PropertiesGrid's 12 handlers/providers (`afterCommitHandler_`, `delegate*`, `parentCandidatesProvider_`,
      `parentChangeRequestedHandler_`) and `Workspace::primarySelectionProvider_`: Delegates, providers as query
      Delegates. Their setters take the ~12 lambdas DesignerEditor stores (not caught by the `lambdas` rule, which only
      sees `x->onY = [...]`).
- [x] `PickerRow::onChosen_` (now a Delegate the grid `connect`s to), `MenuDesigner::changedHandler_` and
      `SelectionChangedHandler` (now `onChanged` / `onSelectionChanged`).
- [ ] `TypePickerCell::onSelected_`, `paintPreview_`, `FontListView::onChanged`.

Not visible to the script:
- [x] `aliveFlag_` weak guards: DesignerView (issues popup: `IssuesPopup` is now the callout's content view with an
      `onOpen` Delegate), PropertiesGrid (delegate picker rows).
- [ ] `alive_` in FindReplaceController.
- [x] `cancelPosts(this)` moved to `beforeDestruction()`: DesignerView, MenuDesigner, PropertiesGrid.
- [ ] Same for ProjectExplorer (and ClaudePanel, below).
- [x] Teardown order: the designer is freed as a view, so its panes go before its members; the outline model is told
      when its source goes (`onFreeing`).
- `DesignerView::verifyState_` stays a `shared_ptr`: it is shared with worker threads, which cannot subscribe.
- [x] Undo entries hold detached views and MenuItems with no owner: now each is kept by a shared
      `DetachedItemKeeper` (every entry naming it holds it); the last entry to go frees it if it is still detached
      (phase 2). Undo of Delete puts each control back at its index; undo/redo drop detached views from the selection.
- [x] `ViewDesignerController` selection and `MenuDesigner` bar pointer: subscribe to `onFreeing`. A bar freed
      during an open menu edit no longer has the edit committed into it (that hit a newui assert).
- [x] `MenuBar::rebuildButtons()` during a bar-button drag: safe as is. RootView runs its own mouse handlers (where the
      designer drags) before it picks the target, and drops a removed view from capture; a test drives the drag
      through the real dispatch (phase 3). Also phase 3: an undone grid edit relabels the item's own bar, Delete /
      Source swap / New / Open drop an open menu edit, New/Open free the old document's names, and newui writes
      signed ints as signed and reads an old `4294967295` back as -1.

## Elsewhere (not in the Designer plan; listed so the list is whole)

- views: `CppEditor`, `EditorStatusBar`, `FindReplaceController`, `HighlightController`, `ProjectExplorer`,
  `DebugPanels`, `DebugAttachDialog`, `DebugLaunchDialog`, `NativeToolWindow`, ide `ClaudePanel`, `ClaudeLogView`,
  `LaunchSettingsDialog`, `OptionsDialog`.
- static-only classes: `AutomationHook`, `DelegateChips`, `IncludeGraphPopup`, `IncludeManager`,
  `McpPolicy`, `NativeToolWindowManager`, `OptionsCatalog`, `PathTouchLog`, `ToolboxRegistry`,
  `ViewStyleRegistry`, `VsAutomation`.
- `FontsModel` is not a `newui::Model`.
- owned: debugger table/tree models (`BreakpointTableModel`, `StackTableModel`, `VariableTreeModel`),
  `DirectoryTreeModel`, `ExplorerTreeModel`, `MenuItem`, `TextStyleSheet` (HighlightController's holder), `RootView`.
- events: `ClaudeController::onAlwaysAllowedChanged`, `DebuggerController::onAskClaudeWhy`,
  `DocumentsController::onEditorContextMenu`, `OptionsDialog::onApplied`, `DocumentTabs` handlers and factory,
  `IncludeGraphView::onCentre` / `onOpen`, `McpController` observers, `DebugLaunchDialog::browse_`.
- lambdas: `ClaudeController` stores 17 lambdas in `ClaudePanel`'s `on*` members; `DebuggerController`,
  `IdeWindowController`, `WorkspaceController` one each.
- deletes: `DocumentTabs`, `FindReplaceController`, `IncludeGraphPopup`, `ProjectExplorer`, ide
  `BuildController`, `ClaudeController`, `ClaudePanel` (2), `DebuggerController`, `OptionsDialog` (3).
- text (byte-wise or local conversions): `Settings`, `account_usage`, `bridge_main`, `fileapi`, `pipe`, `service`,
  `session`, `testharness`, `text`: use `utf8ToWide` / `wideToUtf8` (`newui/utils.h`).
- `ClaudePanel` cancels its posts in the destructor.
