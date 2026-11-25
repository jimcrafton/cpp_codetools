# Find / Replace / Go to line - design notes

Mockup: `find_replace.html` (interactive; Ctrl+F / Ctrl+H / Ctrl+G). Chrome follows
`design/reference/design-principles.md` (dark neutral chrome, no accent color).

## Decided (v1)

- **Overlay widget** inside the C++ editor, non-modal, top-right; not a modal dialog.
- **Go to line**: tiny popup, top-center. `line` or `line:column`; out of range shows the valid range and stays open.
- **Basics**: Aa (match case), whole word, "N of M" count / "No results" (red field border),
  Enter / Shift+Enter next/prev with wrap, Esc closes, toggles + last text persist.
- **1. Ghosted replace preview** - while typing in Replace, each match shows old text struck
  through + new text beside it, in place. Nothing changes until committed.
- **2. Semantic scope chips** - kind: All / Code / Comments / Strings (lexer first, libclang tokens
  later); region: File / current Function (name shown on the chip).
- **3. Match minimap** - ticks colored by kind, current match outlined, caret marker, function
  dividers, click to jump, per-function counts under the chips. The strip is meant to be reusable:
  a mirrored strip on the left for other visualizations is planned.
- **4. Rename-aware replace** - "Rename" button enabled when the query is a plain identifier with
  code matches; replaces code references only (later: real libclang references), honoring the
  region. "Replace all" stays purely textual.

- **Caret-anchored placement** (not top-right): opens just below the caret line (above if no
  room), aligned to the caret column, never over the caret line; then holds still while stepping
  matches; re-anchors to the other side of the current match only if it would hide it. Drag grip
  to relocate (remembered for the session). Clicking elsewhere in the editor moves the caret but
  not the widget. Go to line uses the same rule. Mockup has a Near caret / Top-right toggle.
  Implementation idea: reuse `placeCallout()` (CalloutPlacement.h) with the caret line rect as the
  anchor and the editor's screen rect as the container. Whether `PopupTool` can host Find/Replace
  (needs to stay open, keep focus, not dismiss on editor clicks) is still to be checked; it is a
  good fit for Go to line.
- **Token awareness**: identifiers only (decided; not operators/numbers/strings). With no
  selection, Ctrl+F/H seed Find from the identifier the caret is in or right after, and turn on
  whole-word automatically (typing in Find drops it; clicking the lit button turns it off). With
  Replace, the Replace field is pre-filled with the same token, selected and focused. Search starts
  on the token under the caret. Re-seeds only when the caret was moved by the user; no token keeps
  the last text. A real selection always wins.
- **Locals default to Function scope**: if the seeded token is a local variable or parameter of the
  function at the caret, region defaults to Function, otherwise File (still user-changeable). The
  mockup fakes the local/param test with regexes; the real one should come from libclang
  (declaration cursor's semantic parent is a function).

## Parked - revisit once the basics work

- **5. Structural search / replace** (ast-grep / comby / JetBrains SSR style): patterns like
  `$x.push_back($y)` with captures highlighted in a small pattern editor, replacement hints before
  commit. Candidate backend: libclang cursors/tokens or ast-grep-style tree matching. Big feature; own design pass.
- **7. Results as a multibuffer** (Zed style): list of match excerpts with context, editable in
  place, once search spans multiple files. Not needed while the editor is single-file.
- **6. Edit-the-matches mode** (Alt+Enter = a cursor on every match): not discussed yet; needs a
  multi-cursor check in `TextControl` first.

## Open questions for the .newui conversion

- Needs a segmented-chip control (`Button` with `toggleButton` + `checked` works; `Button` chrome is
  the native themed one, so dark custom styling won't carry over).
- Ghost text and minimap ticks are custom painting (editor/scrollbar side), not `.newui` views.
- Kind-dot colors and tick colors are content colors (match syntax highlight hues), not chrome accent.
