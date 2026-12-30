# Debugger on Microsoft's Debugger Engine: plan

**Status (2026-12-29): built** and in the IDE: phases 0 to 3, the panels, source breakpoints by address and bob debugging (sections 10 and 11).
Still open: UI for conditional and data breakpoints, memory, registers, threads and disassembly, and data tips. Sections 1 to 9 are the original plan.
How it works today: [design/build-debug-git.md](design/build-debug-git.md).

Mockup: `bluesky/mockups/debugger-ui-mockup.html` (also published as an artifact).
Source material: `docs/debugger UI for cdb.docx` (an AI chat transcript). Its approach is sound; its code is
**not** usable as written (see "What the doc gets wrong"), so it is used for ideas only.

## 1. Feasibility: confirmed

Checked on this machine on 2026-11-19, including a running spike (a ~70 line C++ program driving `dbgeng`).

| Question | Result |
|---|---|
| Headers and import lib present? | Yes. `DbgEng.h` and `x64\DbgEng.Lib` in Windows SDK 10.0.19041, 22621, 26100 and 28000. |
| Redistributable engine present? | Yes. `C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\` has `dbgeng.dll`, `dbghelp.dll`, `dbgcore.dll`, `dbgmodel.dll`, `symsrv.dll`, `cdb.exe`. |
| Can we load the Kits copy, not System32's? | Yes. Copied next to the spike exe; `GetModuleFileName` confirmed that copy was the one loaded (dbgeng is not a KnownDLL). |
| Launch a native exe under it? | Yes. `CreateProcess2Wide`, then `WaitForEvent` returned `S_OK` at the initial break. |
| Source-line breakpoint? | Yes. `` `target.cpp:9` `` through `SetOffsetExpressionWide` hit at the right line. |
| Call stack with names and file:line? | Yes. `target!compute  target.cpp:9`, `target!main  target.cpp:13`, CRT frames, `ntdll`. |
| Locals/args with types and values? | Yes. `GetScopeSymbolGroup2` gave `a:int=3, b:int=4, sum:int=7, p:struct Player, v:class std::vector<int,...>`. |
| Same engine as cdb/WinDbg (so `dt`, `dx`, `k`, `!analyze` available)? | Yes (`ExecuteWide`). Output must go through an output callback. |

Not yet verified (each is a Phase 0/1 task, none is a feasibility risk):
- `dx` / NatVis rendering of `std::string`, `std::vector` (my spike swallowed the output).
- `SetInterrupt` on a running target, attach to a live PID, crash-dump open, condition/hit-count breakpoints.
- The redistribution terms for the Debugging Tools DLLs. Read the SDK `redist.txt` before shipping.
- Debugging an x86 target from the x64 engine.

### Limits to design around (found by the spike)

1. `IDebugSymbolGroup2` gives **raw** values. `Player p` shows `struct Player`; `std::vector` shows only its type.
   Useful rows need either `dx` text per variable or the Data Model (`dbgmodel.dll`, `IHostDataModelAccess`).
2. `EvaluateWide("sum*2")` returned garbage (`1607020837000`) under the default MASM syntax. The evaluator
   must be switched to C++ (`SetExpressionSyntaxByName(L"C++")`) before any hover/watch evaluation.
3. The engine does **not** stop at the process start unless told to: without
   `DEBUG_ENGOPT_INITIAL_BREAK` the target ran to completion and `WaitForEvent` failed with `E_UNEXPECTED`.
4. Stepping needs `SetCodeLevel(DEBUG_LEVEL_SOURCE)`. Without it my step moved one *instruction*, so the line did not change.
5. Thread affinity is real: every `IDebug*` call on the creating thread, except `SetInterrupt`.
6. It is a Windows-only, user-mode-first design. Fine for this project (Windows/MSVC).

### What the doc gets wrong (so we do not copy it)

- `CreateFlags = DEBUG_ONLY_THIS_PROCESS` alone does not start a debug session; it needs `DEBUG_PROCESS | DEBUG_ONLY_THIS_PROCESS`.
- Initial-break handling is omitted from the engine options (point 3 above).
- `SYMOPT_*` constants live in `dbghelp.h`, which the sample never includes.
- Source breakpoint expression is built without the backticks the engine expects.
- `EvaluateWide` is used without setting C++ syntax (point 2).
- The `.cpp` is garbled (statements flattened onto single lines, `make_unique(...)` without a type, `std::dequestd::string`).
- `stop()` reads `m_impl->control` from the UI thread. Only `SetInterrupt` is allowed there.
- `resume()` sets `targetRunning` and then waits, but `stop()`/`pause()` can race it; needs one state machine (below).

## 2. Approach

Host `dbgeng` directly. No `cdb.exe` text scraping. Three layers, each usable without the one above it:

```
 newui panels (editor gutter, stack, locals, ...)      Claude Code
            |                                              |
       DebugController                                 MCP client
            |                                              |
            +-----------+  DebugService (JSON commands) +--+
                        |      (named pipe or in-proc)
                   DebugSession   (std-only public API, snapshots, events)
                        |
                   EngineHost     (the one thread that owns dbgeng COM)
                        |
                     dbgeng.dll
```

Decisions:

1. **New static lib `cppdebug`**, in `include/dbg/` + `src/dbg/`, std-lib-only public headers like `lex`. `<windows.h>`
   and `<dbgeng.h>` appear only in `.cpp` files, so nothing collides with newui/Blend2D macros.
2. **One engine thread**, which owns the `IDebugClient` and loops `WaitForEvent`. Everything else posts closures to it.
   Results are plain structs (`Snapshot`), never COM pointers.
3. **Explicit state machine**: `Idle -> Launching -> Running <-> Paused -> Exited`. Commands are legal only in
   certain states; illegal ones return an error instead of racing. `breakNow()` is the only call that skips the queue.
4. **Dedicated DLLs shipped next to our exe** (`cppdebug_copy_dbgeng(target)` CMake helper, like
   `cpptools_copy_libclang_dll`), so we get the modern engine and `dx`/NatVis, not System32's.
5. **Rich values through `dx` first, symbol group as the fallback**, behind one `ValueFormatter` so the choice can change.
6. **Two front ends over one command layer**: the newui UI and an MCP server both call `DebugService`, so Claude and the
   user can drive the same session and see the same state.
7. **Host order**: testharness first (fast iteration, GUI test driver exists), VS extension second. In the VS extension
   VS's own debugger must not be attached to the same process.

## 3. Core classes

Namespace `dbg`. Public (std-only) unless marked *internal*.

### Data types (`dbg/types.h`)

```cpp
enum class SessionState { Idle, Launching, Running, Paused, Exited };
struct SourceLocation { std::filesystem::path file; uint32_t line = 0; uint64_t address = 0; };
struct StackFrame     { uint32_t index; uint64_t ip, frameOffset, stackOffset; std::string function, module;
                        SourceLocation where; bool inlined = false; };
struct Variable       { uint32_t id; uint32_t depth; std::string name, type, value; bool hasChildren, expanded; };
struct BreakpointInfo { uint32_t id; BreakpointKind kind; SourceLocation requested, bound;
                        std::string expression, condition; uint32_t hitCount, passCount; bool enabled, pending; };
struct ThreadInfo     { uint32_t engineId, systemId; std::string name; uint64_t ip; bool current; };
struct ModuleInfo     { std::string name, imagePath, symbolStatus; uint64_t base, size; };
struct StopInfo       { StopKind kind; std::string text; uint32_t breakpointId; uint32_t exceptionCode; bool firstChance; };
struct Snapshot       { uint64_t version; SessionState state; StopInfo stop; uint32_t threadId, frameIndex;
                        SourceLocation current; std::vector<StackFrame> stack; std::vector<Variable> locals;
                        std::vector<Variable> watches; std::vector<BreakpointInfo> breakpoints;
                        std::vector<ThreadInfo> threads; };
```
`Snapshot::version` increases on every change so UI and MCP can tell what they last saw.

### `DebugSession` (the façade; Pimpl)

| Method | Implementation notes |
|---|---|
| `launch(LaunchOptions)` | Enqueue: set symbol options + path, `AddEngineOptions(INITIAL_BREAK)`, `CreateProcess2Wide(DEBUG_PROCESS\|DEBUG_ONLY_THIS_PROCESS)`. Options: exe, args, cwd, env, symbol path, source path, break-at (`main`/initial/none). |
| `attach(pid, AttachOptions)` / `openDump(path)` | `AttachProcess` (non-invasive optional) / `OpenDumpFileWide`. |
| `detach()` / `terminate()` | `DetachProcesses` / `TerminateProcesses`, then `EndSession`. |
| `resume()` / `stepOver()` / `stepInto()` / `stepOut()` / `runToLine(file,line)` | `SetCodeLevel(SOURCE)`; `SetExecutionStatus(GO / STEP_OVER / STEP_INTO)`; step-out = `ExecuteWide("gu")`; run-to-line = temp one-shot breakpoint then go. |
| `breakNow()` | `SetInterrupt(DEBUG_INTERRUPT_ACTIVE)`. Safe from any thread. |
| `waitForStop(timeout)` -> `Snapshot` | Blocks the caller on a condition variable until state leaves `Running` or timeout. Used by MCP and tests, never by the UI thread. |
| `selectThread(id)` / `selectFrame(index)` | `SetCurrentThreadId`, `SetScope`, rebuild locals group, publish snapshot. |
| `snapshot()` | Latest copy under a mutex. Cheap. |
| Breakpoints: `addBreakpoint(spec)`, `removeBreakpoint(id)`, `setEnabled(id,bool)`, `setCondition(id,expr)`, `setHitCount(id,n)` | Delegates to `BreakpointManager`. |
| Values: `expand(varId)`, `collapse(varId)`, `evaluate(expr, frame)`, `addWatch(expr)`, `removeWatch(id)`, `formatAs(varId, Format)` | Delegates to `ValueModel`/`ExpressionEvaluator`. |
| Raw: `readMemory(addr,len)`, `writeMemory(addr,bytes)`, `registers()`, `disassemble(addr,count)`, `modules()`, `execute(cdbCommand)` | Read APIs always on; `writeMemory`/`execute` gated by `Policy` (section 5). |
| Events: `setListener(Listener*)` with `onSnapshot`, `onOutput`, `onStateChanged` | Called on the engine thread; the front end marshals. `Listener` is std-only. |

### `EngineHost` *(internal)*
Owns the thread. `std::future<T> post(F)`; runs closures in order between waits; loop is
`drain commands -> if target running: WaitForEvent(INFINITE) -> publish`. Initialises COM objects
(`DebugCreate(IDebugClient5)`, queries `IDebugControl4`, `IDebugSymbols3`, `IDebugRegisters2`,
`IDebugDataSpaces4`, `IDebugSystemObjects4`), and releases them on the same thread at shutdown. Exposes the
interface pointers only to other internal classes via a `Engine&` handed into each closure.

### `EventCallbacks` *(internal; `IDebugEventCallbacksWide`)*
Interest mask: breakpoint, exception, create/exit process, load/unload module, create/exit thread, session status,
engine state. Fills a `StopInfo` and returns `DEBUG_STATUS_BREAK` or `NO_CHANGE` per the exception policy
(first-chance exceptions configurable, default: ignore C++ `0xE06D7363`, break on access violations).
Load-module events trigger `BreakpointManager::reconcile()` so deferred breakpoints bind.

### `OutputCapture` *(internal; `IDebugOutputCallbacksWide`)*
Two sinks: a permanent console stream (tagged by `DEBUG_OUTPUT_*` mask: normal, error, warning, debuggee) and a
scoped capture used by `execute()`/`dx` to return text without polluting the console. Appends to a ring buffer
(default 1 MB) so the UI and MCP can both read "the last N lines".

### `BreakpointManager` *(internal)*
Source line (`` `file:line` ``, normalised to forward-compatible path), function (`module!name`), address, and data
(`DEBUG_BREAKPOINT_DATA`) breakpoints. Conditions use the engine's command string
(`"j (expr) '';'gc'"`), hit counts use `SetPassCount`. Tracks `requested` vs `bound` line and the
`DEBUG_BREAKPOINT_DEFERRED` flag (so the gutter can show a hollow marker until the module loads). Breakpoints set
before launch are stored and applied at the initial break.

### `StackReader` *(internal)*
`GetStackTraceEx` (includes inline frames), name via `GetNameByOffsetWide`, line via `GetLineByOffsetWide`, caps at
256 frames with a "more" marker. Per-thread, on demand for non-current threads.

### `ValueModel` + `ValueFormatter` *(internal)*
`ValueModel` wraps `IDebugSymbolGroup2` for locals/args (`GetScopeSymbolGroup2`) and for watches
(`AddSymbolWide`). Expansion is lazy: `ExpandSymbol` only when the user (or MCP) asks, children capped at 200 with a
"more" row. `ValueFormatter` decides how to render a value: types with a NatVis visualizer or a standard-library type
go through `dx -r1 <expr>` (captured, parsed into name/value rows); everything else uses the symbol group's text.
Cache is keyed by snapshot version so a repaint never re-queries the engine.

### `ExpressionEvaluator` *(internal)*
Forces C++ syntax once at startup. `evaluate(expr, frame)` first tries `EvaluateWide`, falls back to `dx`, returns
`{ok, type, value, error}`. Hover data tips use this. Side-effecting expressions (calls, assignment) are rejected unless
`Policy::allowSideEffects` is set.

### `MemoryReader`, `DisassemblyReader`, `RegisterReader` *(internal)*
`ReadVirtual`/`WriteVirtual` (partial reads allowed: unreadable bytes returned as a mask), `Disassemble2`-style
lines with source-line interleave, `IDebugRegisters2` get by name with change highlighting vs the previous stop.

### `SymbolConfig` *(internal)*
Symbol path (default `srv*<cache>*https://msdl.microsoft.com/download/symbols` only when the option is on),
`SYMOPT_LOAD_LINES | UNDNAME | DEFERRED_LOADS`, source-path remapping via `SetSourcePathWide`, and a visible module
list with PDB status (loaded / deferred / no symbols), since "why no locals" is the first support question.

### `SnapshotBuilder` *(internal)*
Runs on the engine thread after every stop and every selection change; assembles a `Snapshot`, bumps `version`, hands
it to the listener. Never touches UI types.

### Command layer: `DebugService` (public, std-only)
A table of named commands (`"debug.launch"`, `"debug.step"`, ...) taking a JSON object and returning a JSON object,
all implemented against `DebugSession`. It is the single place that defines argument names, validation, result
shapes and output limits. The UI controller uses `DebugSession` directly; the MCP server and the GUI test driver use
`DebugService`. JSON handling: check whether `lex` (JSON5 parse) has a compact writer; if not, add a small one there
rather than a new dependency.

### UI classes (`extension/NativeEditControls/`, and testharness)
| Class | Role |
|---|---|
| `DebugController` | Owns `DebugSession`; on wake, `pollEvents()` on the UI thread, copies the newest `Snapshot` into the models. Owns F5/F9/F10/F11/Shift+F11/Shift+F5 routing. |
| `CallStackModel`, `LocalsModel`, `WatchModel`, `BreakpointsModel`, `ThreadsModel`, `ModulesModel` | newui list/tree models fed from the snapshot. Tree expansion calls back into `DebugSession::expand`. |
| `BreakpointGutter` (subclass of the folding gutter control) | Red/hollow/conditional glyphs, current-line arrow, click and right-click menu. Specialised feature lives in a subclass, base keeps small hooks (see memory note). |
| `ExecutionLineOverlay` | Uses the existing `TextStyle` line-tint overlay for the yellow current line and the red breakpoint line. |
| `DataTipPopup` | Hover over an identifier while paused; reuses the identifier-under-cursor lookup the editor already has and calls `evaluate`. |
| `DebugToolbar`, `DebugConsole`, `MemoryView`, `DisassemblyView` | Virtualised views, only visible rows laid out. |
| `DebugOptions` | Settings under codetools++: symbol path, cache dir, break at, exception policy, MCP policy. Options, not environment variables. |

## 4. Threading and data flow

```
UI thread               engine thread (EngineHost)                      dbgeng
---------               ---------------------------                     ------
click F10  --post-->    SetCodeLevel; SetExecutionStatus(STEP_OVER)
                        WaitForEvent(INFINITE)  ---------------------->  (blocks)
                        <----------------------------------------------  step done
                        SnapshotBuilder -> Snapshot(v+1)
RunLoop wake <--post--  listener.onSnapshot
copy into models, repaint
click Pause --SetInterrupt (any thread)--------------------------------> WaitForEvent returns
```

Rules: no COM pointer leaves `EngineHost`; no newui type enters `dbg::`; the UI keeps only the newest snapshot
(coalescing); anything over ~16 ms of engine work (expanding a 10,000 element vector) stays on the engine thread
and arrives as a later snapshot.

## 5. MCP support (so Claude can drive it)

Goal: from Claude Code I can build a target, launch it under the debugger, set breakpoints, step, read
state and report what is wrong, using the same session the user sees.

### Process shape
- **`cppdebug_mcp.exe`**: a stdio MCP server (JSON-RPC 2.0; `initialize`, `tools/list`, `tools/call`, `resources/list`,
  `resources/read`). Registered in `.mcp.json` next to the existing entries.
- **Two modes, one binary**:
  - *Headless* (default): hosts its own `DebugSession`. Claude works alone, nothing on screen. Good for CI and tests.
  - *Shared* (`--pipe <name>`): connects to the debugger UI's named pipe and forwards to its `DebugService`, so the
    user watches every step Claude takes and can intervene. Same pattern as the existing `vs-mcp-shim.ps1` and
    newui automation pipe. The UI side adds an opt-in pipe server (`CPPDEBUG_PIPE` as a **setting**, not an env var).
    *(2026-12-15: the codetools IDE's own MCP server, `ide-plan.md` I-M, now covers this: its `debug_*` tools drive
    the debugger the user sees. Shared mode is not needed for that.)*
- Classes: `McpServer` (protocol loop, schema registry), `ToolRegistry` (maps tool name to a `DebugService` command and a
  JSON schema), `PipeTransport` (client + server halves), `McpPolicy` (below).

### Tools
Run-control tools **block until the next stop** (or a timeout, default 30 s) and return the new snapshot, because an
agent needs a synchronous answer. On timeout they return `state: "running"` and the caller uses `debug_wait`.

| Tool | Args | Returns |
|---|---|---|
| `debug_launch` | exe, args?, cwd?, breakAt? | snapshot at first stop |
| `debug_attach` / `debug_open_dump` | pid / path | snapshot |
| `debug_status` | | state, stop reason, thread, location |
| `debug_continue`, `debug_step_over`, `debug_step_into`, `debug_step_out`, `debug_run_to` (file,line) | timeoutMs? | snapshot |
| `debug_break`, `debug_wait` | timeoutMs? | snapshot |
| `debug_stop` | detach? | final state |
| `debug_set_breakpoint` | file+line, or function, or address; condition?, hitCount? | id, bound location, pending? |
| `debug_list_breakpoints`, `debug_remove_breakpoint`, `debug_enable_breakpoint` | id | |
| `debug_stack` | thread?, maxFrames? | frames |
| `debug_select_frame`, `debug_select_thread` | index / id | snapshot |
| `debug_locals` | depth? (default 1), maxChildren? | variable tree |
| `debug_evaluate` | expression, frame? | type, value, error |
| `debug_watch_add`, `debug_watch_remove` | expression / id | |
| `debug_source` | file?, around? (default current), lines? | source text with line numbers and the current-line marker |
| `debug_read_memory` | address, length (cap 4 KB) | hex + ASCII |
| `debug_registers`, `debug_disassemble`, `debug_modules`, `debug_threads` | | tables |
| `debug_output` | tail? | last N console lines |
| `debug_execute` | cdb command | captured text (**gated**) |

Resources: `debug://snapshot` (latest snapshot JSON) and `debug://console`, with `notifications/resources/updated`
when they change, so a client that supports subscriptions does not need to poll.

### Safety and visibility
- `McpPolicy` levels: **read-only** (inspect, step, breakpoints), **standard** (adds evaluate, with side effects off),
  **full** (adds `debug_execute`, memory write, side-effecting evaluate). Default is standard. Set in `DebugOptions`.
- Launching an exe requires the path to be inside an allow-list (solution/build dirs by default).
- Output caps on every tool (rows, bytes, children) with an explicit `truncated: true` so Claude knows to ask for more.
- Shared mode: the UI shows a "Claude is driving" banner, an activity log of each tool call, and a pause-agent
  toggle that makes every command return `busy: user in control`.
- All values and strings read from the debuggee are data, never instructions; the tool results label them as such.

### Why this fits the other design choices
Because `DebugService` is the single command layer, the GUI test driver (newui automation) can use the same commands as
Claude, and the integration tests below double as MCP tests.

## 6. Phased plan

| Phase | Deliverable | Exit test |
|---|---|---|
| 0. Spike to library | Turn the scratch spike into `cppdebug` with `EngineHost`, state machine, `DebugSession::launch/resume/stepOver/stop`, snapshot with stack. CMake helper copies the DLLs. Add `cppdebug_tests` with a fixture target exe (the `compute()` program). | Launch fixture, hit `target.cpp:9`, assert stack `compute <- main`, step to line 10, run to exit code 0. |
| 1. Inspection | Locals, `expand`, watches, C++ evaluator, `dx` formatter, memory, registers, disassembly, modules, threads, console capture. Verify the items marked "not yet verified". | Locals of the fixture match expected, `std::string`/`std::vector` render readable, `evaluate("sum*2")==14`. |
| 2. Breakpoints and robustness | Conditional, hit-count, deferred, data breakpoints; `breakNow`; attach; dump; exception policy; target crash and exit paths; teardown while running. | Interrupt a spinning target; conditional bp fires on the 5th iteration; killing the target mid-step leaves the session `Exited`, not hung. |
| 3. MCP | `DebugService`, `McpServer`, headless mode, `.mcp.json` entry, policy. | A script-driven MCP client runs the Phase 0/1 scenarios end to end. Then I use it from Claude Code on the fixture. |
| 4. UI in testharness | `DebugController`, models, gutter/line overlay, toolbar, call stack, locals, watch, breakpoints, console, data tips, `DebugOptions`. | newui-gui-driver tests: set bp by clicking the gutter, run, assert Locals row text, step, assert current line. |
| 5. Shared MCP mode + VS host | Pipe server in the UI, "Claude is driving" banner; the same panels in the VSIX (HostServices additions, VS debugger conflict handling). | Claude steps while the user watches; both see the same snapshot version. |
| 6. Later | DAP server front end (cppdap), memory/disassembly polish, NatVis authoring, x86 targets, kernel/remote, time-travel traces (`dbgeng` supports TTD). | |

Cross-cutting: every phase builds the testharness target too (per the standing build rule); no commits by me.

## 7. Risks

| Risk | Mitigation |
|---|---|
| Engine thread deadlock or hang on teardown (Heisenbug pattern seen before) | One state machine; `breakNow` is the only cross-thread call; test teardown in every state; run tests without instrumentation as the real check. |
| `dx` output parsing is brittle | Hide it behind `ValueFormatter`, keep a symbol-group fallback, golden-file tests per type. |
| NatVis coverage for STL differs from VS's debugger | Say so in the UI; start with `std::string`, `vector`, `map`, `unique_ptr`, measure the rest. |
| Source-line breakpoints on moved/optimised code bind elsewhere | Always show `requested` vs `bound`; pending state is visible. |
| VS debugger and dbgeng contending for one process (VSIX) | Phase 5 problem; testharness first; refuse to attach to a process VS already debugs. |
| Redistribution terms | Read `redist.txt` in Phase 0 before any DLL is copied into a shipped layout. |
| Agent misuse (arbitrary cdb commands, memory writes) | `McpPolicy`, allow-listed launch paths, audit log, user pause toggle. |

## 8. Prior art and techniques (web research, 2026-11-19)

I found **no maintained open-source custom-UI debugger built on dbgeng** to copy from. The useful material is the API docs, the DAP/MCP debugger ecosystem, and a few cautionary reports. I did not check licences, star counts or maintenance status beyond what is noted.

| Source | What to take from it |
|---|---|
| Microsoft docs on [`WaitForEvent`](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/dbgeng/nf-dbgeng-idebugcontrol-waitforevent) and [callback objects](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/using-callback-objects) | Execution model is "set status, `WaitForEvent`, handle events". The engine is inaccessible during the wait and not re-entrant. Callbacks fire on the session thread inside `WaitForEvent`, so no `DispatchCallbacks` is needed there. Confirms the one-engine-thread design. |
| [A Qt Creator commit](https://git.qt.io/tohunger/qt-creator/-/commit/d0865ed2a2ba126c6eb1d30ed17cd0abce7ed097) adding a standalone dbgeng app | Uses a polling loop, `WaitForEvent` with a 1 ms timeout, so one thread can service a command queue and the engine. **Adopt this shape** instead of `INFINITE`: it removes the need for the interrupt race the doc's code has. Qt Creator's own CDB integration is also worth reading for type formatting. Not confirmed current. |
| [OSR forum thread](https://community.osr.com/t/how-does-the-callbacks-work-in-a-dbgeng-based-debugger/46758) | A custom console debugger deadlocked inside `WaitForEvent` after a break request through `SetExecutionStatus`. Reinforces: break only with `SetInterrupt`, and test teardown while running. |
| [OSR "Basics of debugger extensions"](https://www.osr.com/nt-insider/2010-issue2/basics-debugger-extensions/), [MSDN Magazine, March 2011](https://msdn.microsoft.com/magazine/gg650659) | Background on `IDebugClient`/`IDebugControl` division and standalone use. |
| MS docs on the [Data Model C++ overview](https://learn.microsoft.com/en-au/windows-hardware/drivers/debugger/data-model-cpp-overview) and [`IDebugHostEvaluator2::EvaluateExpression`](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/dbgmodel/nn-dbgmodel-idebughostevaluator2) | NatVis is provided by a data-model provider inside `dbgeng.dll`; `IHostDataModelAccess` bridges to it and `EvaluateExpression` returns an `IModelObject`, which MS calls the preferred evaluation path. This is the structured alternative to parsing `dx` text. |
| [Debug Adapter Protocol spec](https://microsoft.github.io/debug-adapter-protocol/specification) | Model our `Variable` tree on it: `variablesReference` handles, lazy child fetch, paging (`start`/`count`, `indexedVariables`), threads -> frames -> scopes -> variables. DAP `setBreakpoints` returns the **actual** bound breakpoints, which matches our `requested` vs `bound` fields. A `stopped` event is the signal that a step finished. |
| Google's [cppdap](https://fuchsia.googlesource.com/third_party/github.com/google/cppdap/+/3b01ef99aef27d2d3f3382b75edef43591e963c7/include/dap/protocol.h) | A C++ DAP implementation. Option for a later phase: a `cppdebug` DAP front end, so VS Code and other editors can use our engine for free. |
| MCP debugger servers: [gdb-mcp / dbgmcp / dapug / Debugium / llmdb](https://github.com/alexmx/llmdb) and [LLDB's built-in MCP server](https://llvm.googlesource.com/llvm-project/+show/ba767d0bbbde4107700ff66ecfd97eb75d85a35d/lldb/docs/use/mcp.md) | Common pattern: one session per debuggee, a DAP event marks completion of run-control, verbose payloads trimmed to compact JSON, and a raw-command escape hatch. gdb-mcp adds **stop-epoch guards** so an agent cannot act on stale frames. llmdb runs a per-agent daemon. Security note from dbgmcp's docs: raw commands can run shell commands. |

Changes this research makes to the plan:
1. **Engine loop**: `WaitForEvent(…, 1 ms)` polling inside the engine thread, draining the command queue between polls. `SetInterrupt` remains the only cross-thread call.
2. **Stale-state guard**: every MCP/service mutation accepts an optional `ifVersion` equal to a `Snapshot::version`; a mismatch returns `stale: true` plus the current snapshot. Same idea as gdb-mcp's stop epochs, and we already have the counter.
3. **Variable handles** follow DAP (`variablesReference`, paging, `indexedVariables`) so a DAP front end stays cheap later.
4. **Value rendering**: keep `dx` text as the first cut, but Phase 1 includes a spike on `IDebugHostEvaluator2` through `IHostDataModelAccess` to decide whether structured results replace text parsing.
5. **Optional Phase 6 item**: DAP server front end (cppdap) over `DebugSession`, in addition to MCP.
6. MCP results stay compact: names and values only by default, `verbose: true` for addresses/types, and `truncated` markers (already in the plan).

## 9. Decisions (confirmed 2026-11-19)

1. **Host order**: testharness first, VS extension second.
2. **Rich values**: `dx` text first. Phase 1 still includes the Data Model (`IHostDataModelAccess`) spike to decide whether to replace it later.
3. **MCP**: headless first (phase 3, before any UI exists). Shared mode (user and Claude on one session over a named pipe) stays in phase 5, built on the same `DebugService` command layer. Cost accepted: the user will not see Claude's steps on screen until phase 5.
4. **Targets**: x64 only to start. x86 is deferred (phase 6).

Next step when the user is ready: Phase 4 (UI in testharness). Optional first: watches and function/address breakpoints, which Phase 3 left out.

## 10. Implementation status (2026-11-21)

Phases 0-3 are built and tested, and Phase 4 is mostly built and user-verified live (as of 2026-11-21 everything has been committed by the user). `cppdebug_tests`: 34 tests (30 for Phases 0-3, 4 for `DebugController`), clean under `--gtest_repeat`, no leaked fixture processes. `cppdebug_mcp.exe` smoke-tested over real stdio. The rest of the UI, shared (pipe) MCP mode, VSIX host, watches and function/address breakpoints are not built.

| Phase | State | Files |
|---|---|---|
| 0 Spike to library | Done | `include/dbg/{types,session}.h`, `src/dbg/session.cpp`, fixture `unittests/fixtures/debug_target/`, `unittests/test_debug_session.cpp` |
| 1 Inspection | Done, except the Data Model spike and watches | locals, children, evaluate, memory, registers, modules, threads, disassemble, execute, NatVis load |
| 2 Breakpoints and robustness | Done | conditional, hit-count, data, deferred bps; `breakNow`; attach/detach; dumps; `ExceptionPolicy` |
| 3 MCP | Done (headless), except "use it from Claude Code" | `include/dbg/{service,mcp_server}.h`, `src/dbg/{service,mcp_server,mcp_main}.cpp`, `unittests/test_debug_service.cpp`, `.mcp.json` entry `cppdebug` |
| 4 UI in testharness | Built and user-verified live except list panels, data tips, `DebugOptions` (see below) | `extension/NativeEditControls/{DebugController,DebugDialogs}.{h,cpp}`, `Resources/debug{launch,attach}.newui`, `testharness.cpp`, `unittests/{test_debug_controller,test_debug_dialogs}.cpp`; newui `textfolding.{h,cpp}` |

### Phase 4 status (2026-11-20)
Built, with unit tests but **not tried on screen**:
- **`DebugController`** (UI-thread wrapper, no newui types): start (full `LaunchOptions`), attach, detach, openDump, stop, resume/step/pause, toggleBreakpoint, `breakpointLines`, `poll()` (one report per snapshot version), static `listProcesses(filter)` (Toolhelp).
- **Dialogs from `.newui` files** (`Bundle::loadDialog`, `ColorEditorDialog` pattern): `DebugLaunchDialog` (program, arguments, working folder, symbol path, Browse) and `DebugAttachDialog` (filter, process list, Refresh, symbol path). Start/Attach are disabled until the input is valid and the hint says why. Values are captured on accept because the controls are freed before `showModal` returns.
- **Debug menu** in the testharness: Start Debugging..., Attach to Process..., Open Crash Dump..., Continue, Step Over/Into/Out, Break, Detach, Stop Debugging, Toggle Breakpoint (caret line). Last launch choice and attach symbol path are kept in memory only.
- **Gutter marks**: newui `TextFoldingController` has an optional mark column (red dot, hollow ring for disabled, yellow arrow for the current line) and an `onMarginClicked` event; fixed colours, because no theme role fits. `EditorCommand::SetGutterMarks` (text1 `b:12,20;d:5;c:30`, 1-based) and `NativeEditor::setMarginClickedHandler` carry it to the harness, which marks every open C++ tab and toggles a breakpoint on a click. Marks do not move with edits; the host re-sends them.
- Plain-text panel (state, stack, locals) under the editors; the stop line opens its file and is tinted.

### Phase 4 update (2026-11-21): hotkeys, live verification, GUI tests
User-verified live in the testharness: gutter click sets a breakpoint, launch stops at it, stepping works, stepped-into files open in the editor.
- **Hotkeys** on the Debug menu items via newui `Action`s: F5 continue, Shift+F5 stop, F9 toggle breakpoint, F10 over, F11 into, Shift+F11 out. The Action list lives in a `shared_ptr` vector in `main` because `MenuItem::setAction` is non-owning. F5 when Idle/Exited with a known launch starts it; `--debug-exe <exe>` seeds the launch.
- **Three bugs found live and fixed**: (a) the poll timer was `postDelayed` before `run()`, which aborted (exit code 3); it is now posted from `postIdle`. (b) `CppEditor` has no `currentPath()`, so the gutter handler never installed; the harness uses the new `DocumentTabs::pathAt(i)`. (c) a launch paused in ntdll's loader break, so steps looked dead; `DebugController` now resumes past `StopKind::InitialBreak` on launch only (not attach or dump).
- **Tests**: controller test `LaunchRunsToBreakpointThenStepOverAdvancesLine` (`cppdebug_tests`, now 34). GUI-driver tests in `guitest_tests.cpp` (12/12 under repeat): `F9SetsABreakpointAndF5F10StepThroughTheFixture` and `ClickingTheGutterSetsABreakpointThatStopsTheLaunch`; guitest CMake gained `DEBUG_FIXTURE_EXE/SOURCE` and a `cppdebug_fixture` dependency. Gotcha: F9 prints the breakpoint list into the debug panel, so a test must wait for "Paused" before matching a line.
- The newui mark-column change is committed in newui and no longer needs a manual copy.

Not built at that date (the list-model panels came later, section 11): list-model panels (call stack, locals, watch, breakpoints, replacing the plain-text panel), data tips, `DebugOptions` (persisting launch options), Detach-vs-Stop on closing the window, launch dialog history, driving the Start Debugging dialog from the GUI driver (needs `Automation::expose` of the dialog root). Panel layout is being mocked in HTML first (section 11).

### Deviations from the plan above
- **Engine loop**: 1 ms `WaitForEvent` poll as planned in section 8.
- **`evaluate`** is `dx -r0` only (no `EvaluateWide`-first).
- **`breakNow`** uses `DebugBreakProcess` on the engine's process handle: `SetInterrupt` does nothing while the engine thread polls. The break lands in an injected thread, so `selectThread` is needed to reach main.
- **Engine default syntax stays MASM** (dx and `@@c++` do not care), so deferred breakpoints re-evaluate. (Source-line breakpoints and conditions changed on 2026-12-28, see below.)
- **NatVis is not active until `.nvload`**; `cppdebug_copy_dbgeng` copies the `Visualizers` folder and the session loads the stl and windows files at the initial break.
- **Resume after an exception stop** must use GO_NOT_HANDLED, or the fault retries forever. `Breakpoint` callbacks must return NO_CHANGE.
- **Phase 3 JSON** is newui's vendored json5, not a custom type (user preference). Its gotchas, all handled in `service.cpp`: `json5::document` must never be moved (replies are boxed in `JsonReply`), a missing key reads as the number 0 (use `jget`), the builder needs children popped before their key slot, and the writer needs `sanitizeUtf8`.
- **Tool surface**: tool names are the service command names (`debug_*`); addresses are `"0x..."` strings; `ifVersion` stale guard on mutating commands; `debug_run_to` uses a temporary breakpoint; `debug_children` added for lazy expansion. Policy levels read-only / standard / full (`debug_execute` is full); `debug_launch` is restricted to `--allow-dir` folders (default: working directory). Options are command-line args, not environment variables.
- **Not built from section 5**: watches, function/address breakpoints, resource subscriptions (`notifications/resources/updated`), the `verbose` flag, JSON-RPC batches (dropped by MCP in 2025-06-18).

### Source breakpoints by address, external code, bob (2026-12-28)
- **Source breakpoints** no longer use a `` `file:line` `` expression. The session asks each module for the line's addresses
  (`GetSourceEntriesByLineWide`, each entry's own file checked, since the engine falls back to the bare name silently, plus
  inline call sites) and sets one engine breakpoint per address under one user breakpoint. Adjacent entries of one line are
  one place. Modules are looked at on load and dropped on unload.
- **Conditions and hit counts** are judged in the engine callback per user breakpoint, not by a breakpoint command string.
- **External frames** (`StackFrame::external`): no source line, or bob's runtime. Steps don't stop in them. The panel groups them.
- **Trap stops** (`StopKind::Trap`, `Snapshot::selectedFrame`): see "B-6 as built" in ide-bob-plan.md.
- `debug_enable_breakpoint` is built.

### Open items
1. Phase 3 exit check: restart Claude Code so `.mcp.json` loads, then drive the fixture through the `cppdebug` server.
2. Phase 1 leftover: the `IHostDataModelAccess` spike (decides whether structured values replace `dx` text).
3. Watches and function/address breakpoints (session level, then service tools).
4. Phase 4 remainder: ~~list-model panels~~ (built, section 11), data tips, `DebugOptions`, Detach-vs-Stop on close, dialog GUI test (hotkeys, gutter marks and stepping are done and verified).
5. Report the two json5 bugs (document move, missing key = number 0) to newui.
6. ~~Commit order~~: the user has committed everything (2026-11-21).

## 11. Panels and data tips (design, 2026-11-21)
Replace the plain-text panel with list-model panels: **Call Stack**, **Locals**, **Watch**, **Breakpoints** (tabbed, plus the existing console), and **data tips** on hover in the editor. Mockup: `bluesky/mockups/debugger-panels-mockup.html`. Locals and Watch share one lazy tree model (`debug_children`, DAP-style handles); Call Stack click calls `selectFrame` and opens the file; the Breakpoints list toggles/removes and shows requested vs bound. Decisions are recorded here once the user has reviewed the mockup.

### Panels: built 2026-11-21, user-verified live 2026-11-28
Update 2026-11-28: the user checked the dock live (gutter, hotkeys, stepping and panels all look good). The Locals and Watch rows have since moved to name | value | type columns with the changed value tinted (`VariableTreeController` + `VariableItem` in `DebugPanels.cpp`), so the "one string" and "leading `* `" notes below are out of date. Data tips (DBG-13) are not built yet; hovering while paused shows nothing. They are first on the next debugger pass.

- `DebugController` now holds the Locals and Watch trees (`VarNode`, lazy `expand`/`collapse`, open nodes kept across steps, changed values flagged against the previous stop of the same frame), `selectFrame`, and a watch list (`addWatch/setWatch/removeWatch`, evaluated in the selected frame at every stop). `Report` carries the stack, breakpoints, selected frame and its source line.
- `DebugPanels.{h,cpp}` (newui): `StackTableModel`, `BreakpointTableModel`, `VariableTreeModel` (an unloaded node shows a "..." placeholder child until opened), and the tabbed dock (Call Stack, Locals, Watch, Breakpoints, Console) over a one-line status field `debugStatus`. Picking a stack row selects that frame and shows its line; picking a breakpoint row shows its line; Delete removes a watch or breakpoint; the Watch tab has an input field above its tree. The testharness uses it in place of the plain-text panel.
- Differences from the mockup: rows are one string ("name = value   (type)") because `TreeItem` paints one string, so the changed value is marked with a leading `* ` instead of an orange tint; no Name/Value/Type columns in the trees; no data tips yet; no per-breakpoint hit counts, enable/disable or condition editing; a watch is edited by deleting and re-adding it.
- Tests: `cppdebug_tests` 37 (3 new controller tests), `nativeeditcontrols_tests` 1079 (5 new in `test_debug_panels.cpp`), guitest 27; the two debugger GUI tests now read the `debugStatus` field.
