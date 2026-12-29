# Fonts and Colors

Tools > Options > Text Editor > Fonts and Colors (built 2026-12-21). Mockup: https://claude.ai/artifact/5sa5KD91St7xrMyK711xBB

## What it sets

For each language (All languages, C++, bob, CMake, Plain text) and each theme (dark, light):

- **Code**: keyword, type, function, identifier, constant, string, number, operator, punctuation, preprocessor, comment,
  property name, error token. Each gets a color plus bold, italic and underline.
- **Names (C++, bob)** (2026-12-28): what libclang or bob's front end says a name is, a row per kind (namespace, class, field, parameter, macro, ...) and per
  modifier (declaration, readonly, deprecated, static, virtual), keys `semanticField`, `semanticStatic`, ... Fields, parameters,
  macros and namespaces have a built-in color; any other row not set leaves the name as the lexer colors it. A modifier's color goes before the kind's; their font styles add up.
- **Editor**: background, plain text, line numbers, current line, selection, other uses of a name, error squiggle,
  warning squiggle, inactive code. Each gets a color only (`#RRGGBBAA` for a translucent tint).
- **Font**: family and size in points, per language and not per theme.

A language takes whatever it doesn't set from All languages. All languages takes it from the built-in scheme
(`lex::Theme` for tokens, the editor's own defaults for its parts). A part nobody set keeps the editor's default, so it
still follows the system accent.

## In the settings file

Only what is set is written, nested under `appearance`:

```json5
appearance: {
  all: { dark: { comment: "#6A9955 italic" } },
  cpp: {
    font: { family: "Consolas", size: 11 },
    dark: { keyword: "#569CD6 bold", background: "#1A1A1A", selection: "#264F7880" },
  },
}
```

A look is `#RRGGBB` or `#RRGGBBAA`, followed by any of `bold`, `italic`, `underline`. Values that don't parse are
ignored, and so is a size outside 6 to 48.

## Code

- `extension/NativeEditControls/EditorAppearance.*`: plain data. It does the parse and format, the inheritance
  (`resolve`, `resolved`), `fromSettings` and `changesFrom` (the keys to write or remove).
- `HighlightController`:
  - `highlightStyleSheet(Resolved)` builds the token styles plus the occurrence, warning and inactive parts.
  - `applyEditorLook` sets the font, text color and the `ThemedEditStyle` colors.
  - The sheet cache is keyed by `EditorAppearance::signature`.
- `CppEditor::applyAppearance` re-applies on a file-kind change, a theme change, or a change to any `appearance.*` key.
  Several key changes in a row are applied once.
- newui: `ThemedEditStyle` holds `codeBackground`, `selectionColor`, `currentLineColor` and `lineNumberColor`. Each is
  off by default. The gutter and the current line read them, as does the selection through
  `TextSelection::draw(..., fill)`.
- `ClaudePanel::applyStyles`: code blocks in a conversation can mix languages, so they take the All languages look:
  - the token colors;
  - the font family (not the size: they stay at the panel's text size);
  - the background and plain-text colors, when those are set.

  Like the editors, it restyles once after a batch of `appearance.*` changes.
- `ide/FontsColorsModel` (`newui::Model`) and `ide/FontsColorsPage` (`SubView`, `Resources/fontscolors.newui`) make up
  the page. `OptionsDialog` shows the page in place of the option rows and writes `model().changes()` through
  `OptionsCatalog::writeChanges(path, changes, keyChanges)`.

## Tests

- nativeeditcontrols_tests `EditorAppearance.*` (6): parse/format, inheritance, reading Settings, changes, the style
  sheet, and real pixels for the background and gutter.
- ide_tests `OptionsCatalog.AKeyChangeSetsOrRemovesItsNestedKey`.
- GUI: `CodetoolsOptionsGui.FontsAndColorsSetsACppColorThatTheEditorDraws`. It sets a C++ background and bold keywords,
  checks the file, checks the open editor's pixels, then resets.
- GUI: `CodetoolsClaudeGui.CodeBlocksUseTheFontsAndColorsOfAllLanguages`. It runs against the fake sidecar: it writes an
  All-languages background into the settings file, counts red pixels in a window screenshot, then clears the setting.
  The test fails when the change is broken on purpose.

## Not done

- The VS extension (frozen) gets the editor side for free but has no page.
