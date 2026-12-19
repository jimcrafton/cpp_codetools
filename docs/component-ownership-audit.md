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
- [ ] `DesignerEditor` (via `NativeEditor`): its content becomes a `SubView` owned by the tab's RootView (phase 1).
- [ ] `MenuDesigner`: a `SubView`, owned by the canvas well, not a `unique_ptr` member of DesignerEditor.
- [ ] `ComponentEditor`, `SelectionOverlay` (a `newui::Overlay`, not a Component), `ViewDesignerModel` (holds views:
      it is a `Model`, so its selection is plain data or it subscribes to `onFreeing`).
- [ ] `ColorEditorDialog`, `GradientEditorDialog`, `GridTracksEditorDialog`, `NewControllerDialog`: likely
      `// @ui role=dialog` markers, after checking that each is a stack modal dialog with a plain session.

Components in smart pointers or by value (rule `owned`):
- [ ] `DesignerEditor::hoverGhost_` (`unique_ptr<SubView>`), `menuDesigner_` (`unique_ptr<MenuDesigner>`).
- [ ] `DesignerEditor::viewDesignerController_` and `documentController_` held by value.
- [ ] `NativeEditor::rootView_` (`unique_ptr<RootView>`) and `controlMap_`: the editor host; decision pending (plan
      phase 1: convert `NativeEditor`/`CppEditor` too, or later).
- [ ] Tests and helpers that make models with `make_unique` (`PropertiesModel`, `DocumentOutlineModel`,
      `StringListModel`, `StringTreeModel`, ...): move to a `TestOwner`.

Hand deletes (rule `deletes`):
- [ ] DesignerEditor `scratch`, `sample`, `created`, `probe`, `child` (clearDocument); DesignerClipboard `view`;
      MenuDesigner `view`; PropertiesGrid `liveEditorView_` (also skips `destroy()`, so its children leak) and `popup`;
      PropertyEditor `popup` (2); ColorChoices `item`; ColorEditorDialog / GradientEditorDialog `child`: `free()`.

`std::function` events (rule `events`):
- [ ] PropertiesGrid's 12 handlers/providers (`afterCommitHandler_`, `delegate*`, `parentCandidatesProvider_`,
      `parentChangeRequestedHandler_`) and `Workspace::primarySelectionProvider_`: Delegates, providers as query
      Delegates. Their setters take the ~12 lambdas DesignerEditor stores (not caught by the `lambdas` rule, which only
      sees `x->onY = [...]`).
- [ ] `TypePickerCell::onSelected_`, `paintPreview_`, `PickerRow::onChosen_`, `FontListView::onChanged`.
- [ ] `MenuDesigner::changedHandler_`, `SelectionChangedHandler` (not reported: MenuDesigner is not a Component yet).

Not visible to the script:
- [ ] `aliveFlag_` weak guards: DesignerEditor, PropertiesGrid, FindReplaceController.
- [ ] `cancelPosts(this)` in a destructor instead of `beforeDestruction()`: DesignerEditor, MenuDesigner,
      PropertiesGrid, ProjectExplorer (and ClaudePanel, below).
- [ ] Teardown order: `~DesignerEditor` frees its members while the Workspace, Properties and outline still hold
      `this` / `&undoStack_` / `DocumentOutlineModel::source_` (crash risk on tab close).
- [ ] Undo entries hold detached views and MenuItems with no owner: leaked when the stack trims or clears.
- [ ] `ViewDesignerController` selection and `MenuDesigner` bar pointer: not told when their target is freed.
- [ ] `MenuBar::rebuildButtons()` frees the button whose mouse-up is still running (drag on a bar button).

## Elsewhere (not in the Designer plan; listed so the list is whole)

- views: `CppEditor`, `EditorStatusBar`, `FindReplaceController`, `HighlightController`, `ProjectExplorer`,
  `DebugPanels`, `DebugAttachDialog`, `DebugLaunchDialog`, `NativeToolWindow`, ide `ClaudePanel`, `ClaudeLogView`,
  `LaunchSettingsDialog`, `OptionsDialog`.
- static-only classes: `AutomationHook`, `DelegateChips`, `DesignerClipboard`, `IncludeGraphPopup`, `IncludeManager`,
  `IssuesPopup`, `McpPolicy`, `NativeToolWindowManager`, `OptionsCatalog`, `PathTouchLog`, `ToolboxRegistry`,
  `ViewStyleRegistry`, `VsAutomation`.
- `FontsModel` is not a `newui::Model`.
- owned: debugger table/tree models (`BreakpointTableModel`, `StackTableModel`, `VariableTreeModel`),
  `DirectoryTreeModel`, `ExplorerTreeModel`, `MenuItem`, `TextStyleSheet` (HighlightController's holder), `RootView`.
- events: `ClaudeController::onAlwaysAllowedChanged`, `DebuggerController::onAskClaudeWhy`,
  `DocumentsController::onEditorContextMenu`, `OptionsDialog::onApplied`, `DocumentTabs` handlers and factory,
  `IncludeGraphView::onCentre` / `onOpen`, `McpController` observers, `DebugLaunchDialog::browse_`.
- lambdas: `ClaudeController` stores 17 lambdas in `ClaudePanel`'s `on*` members; `DebuggerController`,
  `IdeWindowController`, `WorkspaceController` one each.
- deletes: `DocumentTabs`, `FindReplaceController`, `IncludeGraphPopup`, `IssuesPopup`, `ProjectExplorer`, ide
  `BuildController`, `ClaudeController`, `ClaudePanel` (2), `DebuggerController`, `OptionsDialog` (3).
- text (byte-wise or local conversions): `Settings`, `account_usage`, `bridge_main`, `fileapi`, `pipe`, `service`,
  `session`, `testharness`, `text`: use `utf8ToWide` / `wideToUtf8` (`newui/utils.h`).
- `ClaudePanel` cancels its posts in the destructor.
