# GUI test harness for newui apps

**Status (2026-12-29): built.** The driver and tests are in `guitest/`; how to run them: [design/developing.md](design/developing.md#testing).
The text below is the original plan.

Goal: drive a real newui app through the OS input queue (`SendInput`), and ask it what it shows, so
focus, capture, scrollbars, DPI and popups are tested the way a user meets them.
Not a replacement for unit tests; a small set of end-to-end flows.

## Parts
1. **Automation server (newui, off by default).** Enabled with `--automation <pipe>`. Named pipe, JSON
   requests, each marshalled onto the UI thread.
   - `findView(name)` -> screen bounds, visible, enabled
   - `focused()` -> view name/type
   - `getText(name)`, `getProperty(name, prop)` (reflection), `treeSnapshot()`
   - `idle()` -> replies once input is drained and layout is done (no sleeps in tests)
   - `screenshot(name)` -> PNG from the framework's own render (cannot be occluded)
2. **Driver library (C++, cpp_codetools first).** Launches the exe, finds and foregrounds its window,
   checks it is not occluded (`WindowFromPoint`/`GetAncestor`), sends input:
   `click`, `doubleClick`, `drag`, `wheel`, `type`, `key`, `chord`. Coordinates always come from
   `findView`, never hard-coded. Cleanup guard: kills the exe and releases stuck modifiers on any exit.
3. **Tests.** Own target and runner; run on a machine/session nobody is using (SendInput moves the real
   cursor and needs the foreground).

## First slice
Server (pipe, findView, focused, getText, idle, screenshot) + driver (click/type/key/drag/wheel) + tests
against the testharness:
- explorer filter box: type, filter, clear
- tab switching
- tree wheel scroll, and scrollbar drag/click (where we have been bitten)

## Later
DPI round trip between monitors, IME/key repeat, capture and drag, focus after popup close, VS-hosted
case (UI Automation or vs-debug, separate effort).

## Open choices
- Server in newui (recommended, reusable) vs. app-local.
- Driver in C++ (recommended, tests beside the others) vs. Python (quicker ad-hoc exploration).

## Layout (decided 2026-10-15)
- newui/include/newui/automation.h + src/automation.cpp: the server (protocol v1 documented at the top of automation.cpp).
- cpp_codetools/guitest/: driver library + tests. Spin out to its own repo only if a second app needs it.
