# Key recorder

For IDE-TERM-1: in full GUI suite runs a typed "-" was sometimes lost (last seen 2026-12-26, cause unknown). It records
which keys the test driver sent and which code in the IDE took each one.

```powershell
python tools\keylog\record_keys.py run --times 3    # full GUI suites, about 10 minutes each; ends at the first lost key or failed test
python tools\keylog\record_keys.py run --filter "TerminalGui.*"
python tools\keylog\record_keys.py compare out\keylog\<folder>
```

- A run takes the mouse and keyboard: leave them alone until it ends.
- Needs the Debug GUI tests (`out/ninja/ninja-debug`, target `codetools_guitests`). The recorder builds itself into `out/keylog/bin`.
- `sent.log` has only simulated keys, from the whole computer. `taken.log` has every key an open `codetools.exe` gets, a
  person's too: close your own IDE first, and don't share the logs without a look.
- Each run gets a folder under `out/keylog` (about 11 MB for a full suite); delete it when done.

Reading the result: a "-" that was sent and never taken by any caller was lost before the IDE's code saw it. If it was
taken, its line in `taken.log` ends with the calls that took it (`module+offset`, innermost first).

The recorder slows each key a little, so it may hide a timing bug.
