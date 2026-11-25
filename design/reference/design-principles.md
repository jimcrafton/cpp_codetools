# Visual Form Editor — chrome design system

Reference implementation: `color-editor.html` (color editor dialog).
Tokens: `tokens.css`.

This is the first UI piece in the app, so it's setting convention, not
matching one. Every new tool surface (dialogs, panels, inspectors,
toolbars) should read as part of the same instrument — apply these
rules rather than re-deriving a look per component.

## The core split

Two surface families, never mixed:

- **Canvas** (`--canvas-*`) — the form the user is designing. Light,
  paper-like. This is *their content*.
- **Chrome** (`--dlg-*`) — dialogs, panels, inspectors, toolbars. Dark,
  neutral. This is *the tool*.

Light canvas + dark floating chrome is the convention nearly every
serious design tool converges on (Figma, Sketch, Framer). It reads as
"precision instrument" and gives free contrast without extra shadow
or border work. Don't invert it for individual components.

## No brand accent in chrome

Chrome surfaces use only neutral grays (`--dlg-surface*`, `--dlg-border`,
`--text-hi`, `--text-lo`) and a neutral white focus ring
(`--focus-ring`) — never a saturated brand color. The only color
allowed to appear in chrome is the user's own content (a color swatch,
a preview, a selected value). If chrome carried a fixed accent hue, it
would visually compete with whatever the user is actually editing —
most obviously in a color editor, but the same logic holds for any
panel that previews user content.

Selection/active states on chrome elements use `--dlg-surface-3`
(a lighter neutral), not a color shift.

## Typography

One UI face (`--font-ui`) for everything except numeric/data values,
which use `--font-mono` with tabular figures — hex codes, RGB/HSL
channels, coordinates, dimensions. This is a functional distinction
(alignment of columns of numbers), not a decorative one — don't extend
monospace to labels or body text.

Sentence case throughout. No tracked-out all-caps labels.

## Density and spacing

Tool chrome is dense and functional — this isn't a marketing surface.
Use the 4px spacing scale (`--space-1` … `--space-6`) rather than
arbitrary values. Dialog padding, field gaps, and button padding in
the reference implementation show the target density.

## Components already defined

Reuse these rather than re-designing per dialog:

- **Field** — `--dlg-surface-2` background, `--dlg-border` border,
  `--radius-sm`/`--radius-md`, focus state = border lightens to
  `rgba(255,255,255,.35)`.
- **Tabs** — segmented control on `--dlg-surface-2`, active state is
  `--dlg-surface-3`, never a colored underline or accent fill.
- **Buttons** — ghost (`--dlg-border` outline, transparent fill) for
  secondary actions; solid (`--text-hi` fill, dark text) for primary.
  No third button style.
- **Checkerboard** — the standard alpha/transparency indicator
  (`--checker-a`/`--checker-b`), used behind anything with variable
  opacity.

## When extending this system

Before adding a new color, radius, or spacing value: check if an
existing token already covers the case. If chrome genuinely needs a
new neutral (e.g. a fourth surface level), add it to `tokens.css`
rather than hardcoding it, so it stays a single source of truth as
more dialogs get built.
