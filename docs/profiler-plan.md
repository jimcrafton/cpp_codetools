# Profiler: plan

*Drafted 2026-12-30 against commit 69b8514. Proposed as roadmap feature 42 (the repo's `docs/feature-roadmap.md` uses numbers up to 41). Built so far: `tools/profile/profile_ide.py`, which it grows from, US-0, US-1 and PF-0. No Windows API below was tried for this plan; points marked **(check)** need a test before code relies on them.*

Goal: press one key in codetools, run the selected program, and see where the time went: as a hot list, a flame graph and a timeline, and **on the code itself**, with Clang explaining what the hot code is.

## Summary

- **Start with the reader, not the recorder.** `profile_ide.py` already records without administrator rights through Visual Studio's collector. Its recordings are test data for our own trace reader from day one.
- **Three ways to record, one reader:** Visual Studio's collector when installed (no elevation), our own ETW helper (elevated), and later Linux `perf` through `codetools_agent`.
- **Clang and LLVM tie the profile to the code:** samples map to declarations, loops and template instantiations; checks run only where the program is hot; findings are ranked by measured time.
- **No new third-party library.** ETW is part of Windows, and we already build LLVM.
- **First useful result: PF-0 to PF-3** (reader, record, views, code on the hot lines).

```
 record                         read                      understand              show
 ------------------------------------------------------------------------------------------------
 VSDiagnostics.exe  .etl  -->                                                     hot list, call tree
 codetools_collector  --->  trace reader --> profile  --> Clang: declarations, --> flame graph, timeline
 perf (agent, later)  --->  + symbols        model        loops, checks           heat in the editor
                                                                                  MCP, Python
```

## What changes from the earlier discussion

Reading the repo corrected three things:

| Said before | What the code shows |
|---|---|
| Replace VSDiagnostics to drop the Visual Studio dependency | It records **without elevation**, which our own ETW session can't. Keep it as the first recorder; add ours for machines without VS and for things it doesn't record |
| The heat in the editor waits for the editors to move into the view tree (lane 4) | Not needed. Git's change bars already work in the open editors |
| Opening a 4,153-line file is the test case | Already profiled and improved since. The better test is reproducing the tables in `large-files.md` ("Where the time goes, 2026-12-26") |

## What we already have

| Existing piece | Use |
|---|---|
| `tools/profile/profile_ide.py` | A working recorder and report; the reference for the reader's numbers |
| `ninja-profile` preset (Release, `/Zi`, `/DEBUG /OPT:REF /OPT:ICF`) | The build type to offer users |
| `RunController`, `makeLaunchPlan`, Products tab | Build, then start, with the target's launch settings |
| `build::Process` | Already creates the child suspended and in a job; needs only a hook before the resume |
| `cppbuild` (`devenv`) | Finding the Visual Studio installation |
| `ProjectIndex`: `extentStart` / `extentEnd`, `usr` per symbol | From a line to its declaration |
| `compileFlagsFor`, `cpptools_analysis` | Parsing a hot file with its real flags on Clang's C++ libraries |
| `analyzeTemplates`, `coffobj` | Instantiations and their code size, to sit beside their time |
| `DiffEditor`, `HistoryView`'s tab | The pattern for a tab that is a view, not a file |
| `GitEditorController` | The pattern for marking the open editors and following edits |
| Host interfaces (`idehosts.h`), `McpPolicy`, `mcp::PipeServer` (current-user DACL) | Claude and Python access; a safe pipe to the elevated helper |
| `codetools_agent` | Recording on a Linux host later |

## Third-party software

| What | Needed for | Notes |
|---|---|---|
| ETW (`StartTrace`, `TraceSetInformation`, `OpenTrace`, `ProcessTrace`) | Reading every Windows trace; our recorder | Part of Windows; Windows 8 or later for private system sessions |
| LLVM 23.1.2: PDB reader, symbolizer, `clangTooling`; later `clangTidy` | Symbols, code mapping, checks | Already built from source |
| `VSDiagnostics.exe` | Recording without elevation | Optional, called where installed, never shipped |
| `xperf` / WPA | Checking our numbers in PF-0; "Open in WPA" | Optional; no runtime use |

**Not chosen**

| Option | Why not |
|---|---|
| `xperf` or `wpr` as the engine | `xperf`'s text dump is slow and needs the Performance Toolkit; `wpr` needs elevation |
| TraceProcessor, PerfView's TraceEvent | .NET runtimes for a job of a few event types |
| Our own instrumentation | Tracy does zones and frames well. Import a Tracy trace later if wanted |
| A kernel driver | ETW samples in the kernel already |

## Parts

| Part | Kind | Content |
|---|---|---|
| `profile` | Static library, `include/profile/`, `src/profile/`. Public headers std-only | Model, aggregation, trace reader, symbols, file format, comparison |
| `codetools_profile` | Console exe, normal rights | Reads and symbolizes a recording; prints tables or JSON lines. The IDE runs it through `build::Process` |
| `codetools_collector` | Small exe, elevated on demand | One ETW session, one process. PF-6 |
| `cpptools_analysis/hotcode.h` | In the existing library | Declarations, loops and findings for hot lines |
| `ide/profile/` | IDE | `ProfileController`, `ProfileModel`, `ProfileView`, `ProfileHeatController`, tab `ProfileEditor` |

**Why reading runs in its own process.** DbgHelp is single-threaded for a whole process, and the debugger engine in the IDE uses it too. A child process also keeps a damaged trace, a huge PDB and their memory away from the editor, and Cancel is `Process::kill()`.

## Recording

| | A. Visual Studio's collector | B. `codetools_collector` | C. Linux `perf` |
|---|---|---|---|
| Elevation | No | Yes, a UAC prompt | No, but the host's `perf_event_paranoid` may refuse |
| Needs | Visual Studio | Nothing | `perf` on the host |
| CPU samples with stacks | Yes | Yes | Yes |
| Waits and thread switches | Not in the current config **(check)** | Yes | Later |
| Hardware counters | No | Where the CPU offers them | Yes |
| Step | PF-1 | PF-6 | PF-8 |

The IDE picks A when it is there and B otherwise, or when the user asks for waits or counters. It says which it used.

**Starting the program**

1. Build the target with a profiling preset (below).
2. Create it suspended: `build::ProcessOptions` gets a `beforeResume(pid)` hook. The IDE starts the program, never the helper, so **the program doesn't inherit administrator rights**. Set `lowPriority = false`: `Process` starts children below normal priority by default, which would distort the result.
3. Start the recorder on that pid, then resume. `profile_ide.py` attaches after the start and loses the beginning. Whether VSDiagnostics can attach to a suspended process: **(check)**. If not, use its `/launch`, or accept the loss and say so.
4. Stop on the user's Stop, the program's exit, or a limit (default 5 minutes).

**Profiling preset.** Debug builds give misleading profiles, and plain Release has no PDB. When the selected preset isn't optimized with symbols, offer to add one in the shape of `ninja-profile`, written to `CMakeUserPresets.json`. "Record anyway" stays possible, with a note in the results. bob targets: optimized, with bobc's CodeView PDB **(check line quality)**.

### Our own collector (PF-6)

- `StartTrace` with `EVENT_TRACE_SYSTEM_LOGGER_MODE`, a name and GUID of our own. Windows allows up to 8 such sessions, two of them reserved; a failure must say who else is recording if we can tell.
- Events: process, thread, image load, sampled profile; context switch and ready-thread for waits.
- `TraceStackTracingInfo` turns on stacks for the sample and switch events. `TraceSampledProfileIntervalInfo` sets the rate: default 1,000 a second, "detailed" 4,000 (what `CpuUsageHigh` gave us). The interval is system-wide: put the old value back.
- **It writes no files.** It reads its own session in real time, keeps only the target process, and sends events to the IDE over a pipe. An elevated program writing to a path a normal user controls is a classic privilege hole, and other processes' activity should never reach the IDE.
- If real-time reading loses events under load, the fallback is a file in a folder only administrators can write, streamed over the pipe and then deleted.
- Orphans: the session is stopped when the pipe closes. At start, remove a session with our name left by a crash.

## Reading a trace

`ProcessTrace` hands over raw events. What has to be built:

| Problem | Approach |
|---|---|
| **Stacks are separate events** | Match by `EventTimeStamp`, process and thread. Kernel and user halves may come as two events for one sample: join them. The order isn't documented, so keep unmatched samples for a short time window |
| **Cached stacks** | Newer Windows can store a stack once and refer to it by key (`TraceStackCachingInfo`, Windows 10 21H2 and later). Detect these events and support them if VS's recordings contain them **(check first in PF-0)** |
| **Samples name only a thread** | Thread start/end events and the rundown at the trace's start give the process. IDs are reused: keep lifetimes |
| **Addresses to modules** | Image load, unload and rundown events, by time |
| **Which PDB** | GUID and age from the binary's debug directory, never the file name. Say "PDB doesn't match" instead of showing wrong names |
| **Lost events** | Count them and show the number. Above 1%, a warning over every view |

**Symbols.** Look up each distinct address once. PF-0 compares two readers on codetools' own PDB and picks one:

- LLVM's PDB reader and symbolizer: already built, and the same library reads DWARF for Linux. Must return inlined frames and lines correctly for MSVC PDBs **(check)**.
- DbgHelp: known good with MSVC, single-threaded.

System DLLs get module and exported names by default. Microsoft's symbol server is opt-in through `paths::SymbolPath`, which already refuses other servers.

**ICF caution:** `/OPT:ICF` folds identical functions, so a sample can carry the name of a twin. Show "(folded with N others)" where the PDB lists several names at one address.

## Model

```cpp
namespace profile {
struct Frame  { ModuleId module; FunctionId function; std::uint32_t line; bool inlined; };
struct Node   { NodeId parent; FrameId frame; };                              // shared call-stack tree
struct Sample { std::uint64_t timeNs; ThreadId thread; NodeId stack; std::uint32_t weightNs; };
struct Selection { TimeRange range; std::vector<ThreadId> threads; std::vector<ModuleId> hiddenModules; };
}
```

- Every view is one aggregation over samples and a `Selection`: self time, total time, callers, callees, lines. Recursion counts a function once per stack.
- 24 bytes a sample: a minute at 4,000 a second with 8 busy threads is about 1.9 million samples, 46 MB. Aggregation runs on a worker; a newer selection cancels an older one.
- Percentages always come with sample counts. Rows under 10 samples are shown dimmed: not enough to act on.
- **File:** `.ctprofile`, versioned binary, holding samples, stacks, names, lines, source checksums, the preset, the git commit and the machine. No source text. Kept in `%LOCALAPPDATA%\codetools\profiles\<folder key>\`, the last 20; Save As for sharing. Treat an opened file as untrusted: check every count and index.

## The profile on the code: Clang and LLVM

Most profilers stop at "function, line, percent" (VTune also shows loops, found in the binary). We have the compiler's own view of the same source.

### 1. From an address to the code as it is now

1. The PDB gives the function, file, line and the inlined chain.
2. **Is the source still the same?** The PDB stores a checksum per source file. If the file on disk differs, find the version that matches (the open document, the git commit in the profile) and carry lines over with the existing text diff. Lines that were changed since show no heat rather than wrong heat.
3. **File and line to declaration:** the index's extents give the enclosing symbol and its `usr`. This doesn't depend on MSVC and Clang spelling a template's name alike.
4. Where several candidates remain (instantiations, overloads on one line), compare the decorated name with Clang's MSVC-ABI mangling.
5. Lambdas and generated functions go to the declaration around them.

With a `usr`, a profile row gets what the IDE already does: go to definition, find references, hover, the class diagram.

### 2. Views built on Clang's knowledge

| View | How |
|---|---|
| **Heat per loop**, not only per line | The AST gives loop extents; samples on lines inside, including inlined callees, add up to the loop. "This loop: 31%, 2 levels deep". Optimized code moves work between neighbouring lines, and the loop total is robust against that |
| **Templates summed and split** | All instantiations roll up to the template's declaration; opening the row shows each one's time beside its code size |
| **Inlining shown in place** | A call whose callee was inlined shows the callee's time at the call |
| **By class** | Methods' time on the class diagram's boxes |
| **Cost before editing** | Hover on a function: "4.1% of last profile, called mostly from X" |

### 3. Checks where it is hot

Run analysis only on the files that hold, say, the top 80% of the time in our own code, then keep findings that land in hot functions, ordered by that function's time.

| Finding | From |
|---|---|
| Copy in a range-`for`, by-value parameters, `push_back` in a loop without `reserve`, avoidable temporaries | clang-tidy `performance-*`, fixes through the light bulb. Needs `clangTidy` linked, which feature 6 wants anyway |
| Allocation in a hot loop (`new`, growing containers, `std::string` built each pass) | Our AST matcher, strengthened when `ntdll` heap frames sit under that loop in the profile |
| Virtual or `std::function` call in a hot loop | AST matcher |
| Padding or straddled cache lines in a struct a hot loop walks | `ASTRecordLayout`, shared with feature 12 |
| Loop not vectorized, and why | See the next section |

**Wording matters.** A check finds a pattern, the profile finds time; neither proves the pattern *caused* the time. The text is "possible cause", with a way to test it: change it, profile again, compare.

A real example from our own recording: 16% of the highlight worker's own time was `std::_Uninitialized_move`, range vectors growing under `appendStyleRanges`. The profile, the call tree and the `reserve` check together would have said so on that line.

### 4. What the optimizer did

- **Built with Clang:** recompile the hot file with `-fsave-optimization-record` and show missed inlining and vectorizing on hot lines.
- **Built with MSVC:** `/Qvec-report:2` for that file. Clang's remarks describe what *Clang* would do and must not be shown as fact for an MSVC binary.
- **Assembly with heat:** feature 31's view with samples per instruction, disassembled from the binary that ran, by LLVM. `llvm-mca` can then estimate what limits a hot block (x86; it assumes every load hits the cache).

### 5. Feeding the profile back to the compiler (later)

Sample-based PGO compiles again using a recorded profile. MSVC announced it in May 2026 (SPGO), and LLVM's `llvm-profgen` takes Windows binaries with DWARF. Both have their own recording formats and requirements, so this means driving their tools, not converting ours. Research after PF-7.

## User interface

**Mockups** (2026-12-30): https://claude.ai/artifact/TUcLHCe8cjRkia3pDnx6TA

| Mockup | Step |
|---|---|
| 1 Flame graph and timeline | PF-2 |
| 2 Heat in the editor, with loop totals and a finding | PF-3; the finding PF-5 |
| 3 Callers and callees, drawn as bands | PF-2 |
| 4 Why was it waiting | PF-6 |
| 5 Before and after, several runs each | PF-5 |
| 6 Code map: files sized by lines or time, darker for more time | After PF-3, on its own; new, not in the first draft |
| 7 Live CPU and memory | US-0 to US-2 |
| 8 Heap snapshots compared | HS-0 to HS-2 |

**Commands** (all through `CommandsController`; keys chosen in PF-2 after a conflict check)

| Id | Does |
|---|---|
| `profile.start` | Build, start and record the selected target; also "Profile" on a product |
| `profile.attach` | Record a running process |
| `profile.stop` | Stop and show |
| `profile.open`, `profile.compare` | Open a recording; compare two |
| `profile.heat` | Heat in the editors on or off |
| `profile.openExternal` | The trace in Visual Studio or WPA, when kept |

**The Profile tab** (`ProfileEditor`, as `DiffEditor` wraps `DiffView`):

```
 Release+symbols · codetools.exe · 12.4 s · 38,120 samples · 0 lost      [Hide system code] [Search]
 ┌ timeline ─ one lane per thread; drag to select a time range ─────────────────────────────────┐
 ├ Hot functions | Call tree | Flame graph | Findings ──────────────┬ Details ──────────────────┤
 │ appendStyleRanges    self 12%  total 68%                         │ callers · callees         │
 │ cppFoldsFor          self  8%  total 19%                         │ hot loops · findings      │
 └──────────────────────────────────────────────────────────────────┴───────────────────────────┘
```

- **One selection for all views**, held by `ProfileModel` (a `newui::Model`). Time range, threads, module filter and focused function apply everywhere, with a visible "clear".
- **Hide system code** (default on): time in the C runtime and Windows goes to our function that called it, as "Just My Code" does.
- **Flame graph** (`FlameCanvas`, a `SubView`): widths are share of time, not order. Skip boxes under half a pixel and merge neighbours; only visible rows are drawn. Zoom and keyboard as in the class diagram. Colors by module, from roles, and never color alone.
- **Double-click** opens the line; Enter does the same.
- Status text for a screen reader or a script: the hot list is always available as a table.

**Heat in the editor** (`ProfileHeatController`, following `GitEditorController`):

- A strip and a percentage beside hot lines, relative to the function or the whole run. Only lines over 0.5%.
- Needs a heat lane in newui's text margin, beside the one git's bars use (`setChangeMarks`). A small newui change, made in its own repo.
- Not through `EditorCommand::SetGutterMarks`: the debugger replaces that whole list with its breakpoints. Not in git's lane either.
- Marks move with edits. An edited line loses its heat.
- Off when the profile is cleared; the date of the profile is in the tooltip.

**Comparing** matches functions by `usr`, else by module and name. Time per run is shown first; share second, because a faster function raises everyone else's share. Two single runs differ by chance: offer "record 3 times", and show a change only as real when it exceeds the spread.

## Live CPU and memory (US)

*Added 2026-12-30.* A **Performance** panel beside Output and Problems (not "Usage": the IDE already has a Claude Usage panel): CPU and memory of the program started with F5 or Ctrl+F5, as it runs. No recording, elevation, PDB or Visual Studio. It says *that* something grew or got busy; the profiler and the heap snapshots say *what*.

### What it reads

| Value | From | Notes |
|---|---|---|
| CPU, in cores in use | `GetProcessTimes`, difference between two readings over elapsed time | "1.8 cores", not a percentage that means different things on 8 and 24 cores |
| Memory: private bytes | `GetProcessMemoryInfo`, `PrivateUsage` | The main line. What the program has asked for |
| Working set | The same call | A number only: Windows can shrink it at any time |
| Peak | Our own maximum over the program and its children | Adding up each process's own peak would be too high |
| Threads, handles, GDI and USER objects | `GetProcessHandleCount`, `GetGuiResources`, Toolhelp | US-2, off by default; handle and GDI leaks are common in Windows UI code |

- Four readings a second by default; the setting offers 1 to 10. Reading is on a worker thread and is stopped with the program.
- Keep process *handles*, never bare pids: a pid can be reused after an exit.
- **Children:** `build::Process` has a job object, which lists its processes and counts CPU time of children that already ended. A program started by the debugger is not in our job: follow children by parent pid, checking start times.
- History: 4 readings a second for an hour is 14,400 points, under 1 MB. After that, halve the resolution and keep each pair's minimum and maximum, so short peaks stay visible.

### Parts

| Part | Where | Content |
|---|---|---|
| `UsageSampler`, `UsageHistory` | The `profile` library (this is its first content), std-only headers | Readings, thinning, time ranges |
| `Process::usage()` | `cppbuild` | CPU time and memory of the job's processes; `nullopt` when nothing runs |
| `Snapshot::processId` | `include/dbg/types.h` | Today the engine keeps only a handle. Empty for a dump. On a remote target it is the host's pid, so never look it up on this computer |
| `ProgramUsageModel` (`newui::Model`), `ProgramUsagePanel` (`SubView`), `ProgramUsageController` | `ide/profile/` | State, drawing, wiring; panel id `performance`, command `view.performance` |

`ProgramUsageController` listens; it doesn't start or stop programs. `RunController` and `DebuggerController` each gain one event: a program started (name, pid, how), and it ended.

### Behaviour

- **Two graphs, one time axis**, never two scales in one graph. A crosshair shows both values at the pointer.
- **Events on the axis:** breakpoint stops, exceptions, heap snapshots, and output lines matching a pattern the user sets. Clicking one opens the output or the stop.
- **While paused** at a breakpoint the time is shaded, so a flat line isn't read as idle.
- **After the end** the graph stays until the next start. Selecting a range later narrows a CPU profile to the same seconds.
- The panel opens by itself only if the user asks for that in Options. Hidden, it still records, so opening it late shows the whole run.
- Claude and Python: `usage_report` (read-only policy): current, peak, and a thinned series. It answers "does memory keep growing while the test runs?".

### Steps

| Step | Content | Size | Done when |
|---|---|---|---|
| **US-0** (built) | `UsageSampler`, `UsageHistory`, on top of the `Process::usage()` seam; tests | Small | A test program that holds 100 MB and keeps one core busy reads within 5% for both |
| **US-1** (built) | Panel, model, controller; Ctrl+F5 | Small–medium | A run shows both graphs, children included; reading costs under 0.5% of a core |
| **US-2** (built) | F5: `processId`, paused shading, events on the axis; `usage_report`; extra counters | Small–medium | Stops are marked; attach works too |
| Later | A program on a host: `/proc` readings through `codetools_agent` | Small | |

### As built (US-0 and US-1, 2026-12-30)

- **`profile`** has a third class, `UsageMeter`: it turns two readings into a point, so tests need no thread or real time. Every reading carries the
  time it was taken at. `UsageHistory::thinned()` joins its entries to one a pixel at most, for the graphs.
- **History** holds an hour's points at the chosen rate (14,400 at 4 a second). When it is full, pairs are joined, and later points are joined
  alike, so the steps stay even.
- **`build::Process::pid()`** is new: the panel's program row needs it.
- **`RunController`** has `onProgramStarted` (name, pid), `onProgramEnded` and `programUsage()`. The end is said once for each start, always before the
  next start, and before `shutdown()` ends the program: whoever reads it has stopped by then.
- **`ProgramUsageController`** starts and stops the sampler on these. Its points are posted with the run's number; one of an earlier run is dropped.
- **Hidden**, the model still records; the panel works out and draws nothing, and catches up when it is painted again.
- **Ctrl+F5 with the panel in front** comes back to it when the program starts, instead of to Output.
- **Setting:** `performance.readingsPerSecond`, 1 to 10, from the next start.
- **A program that ends before a second reading** has no graph: "ended before it could be measured". A bob uefi target shows QEMU, which runs it.
- **Cost:** 0.13 ms of CPU a reading for two processes (Debug build), so 0.05% of a core at 4 a second (`cppbuild_tests` prints it).

### As built (US-2, 2027-01-02)

- **`build::ProcessTree`** (new file) reads a program we only have the pid of, with handles to it and its children. Listing all processes costs
  3 to 6 ms, so it looks for children after 250 ms, then half as often each time down to every 2 s: 0.2% of a core in all. What a child that is
  found late used before is not put on the moment it is found. `build::ProcessCounter` counts threads, handles, GDI and USER objects.
- **`DebuggerController`** has `onProgramStarted` (pid), `onProgramRuns` and `onProgramEnded`, whoever drives the debugger: F5, attach, MCP or
  Python. The pid is left out at the source for a session that isn't this computer's (`dbg::SwitchSession::isHome()`).
- **The program started last** is shown; the end of an earlier one that still ran changes nothing. Detaching ends the graph: "detached after 12 s".
- **Pauses** less than 250 ms apart are one, so stepping is one shaded stretch. At most 1,000 pauses (then the closest are joined) and 1,000 marks
  (then they are only counted).
- **Marked output:** with Ctrl+F5 the Program tab's lines; with F5 the debugger's console, read on the sampler's thread. A debugged console program
  has a window of its own, whose text we don't have. Times are up to a reading late.
- **`usage_report`** has no process ids. Python: `codetools.usage_report()`.
- **Settings:** `performance.countObjects`, `performance.markOutput`, `performance.openAtStart`.

## Heap snapshots (HS)

*Added 2026-12-30; moved up from "Later".* Take a snapshot, do something, take another, and see what was allocated in between and is still there, by call stack.

### How to get the data

| | A. Windows heap snapshots | B. Every allocation as an event | C. Our DLL inside the program |
|---|---|---|---|
| How | The heap keeps each block's stack; on request it sends all live blocks as ETW events (what `wpr -singlesnapshot heap` does) | ETW heap events for every allocation and free | Hook the allocator, write our own records |
| Data | The live blocks, per snapshot | Very large; events get lost | Ours to choose |
| Slows the program | While enabled, moderately **(check)** | A lot | Moderately |
| Risks | Little documented for use without `wpr` | Volume | Injection breaks easily and upsets virus scanners |
| Blocks from before it was on | Without a stack | Unknown | Unknown |

**Plan: A.** HS-0 proves it through `wpr` first, then without it. B is the fallback, and it also gives short-lived allocations, which A never sees (a loop that allocates and frees a million times shows in the CPU profile instead). C only if both fail.

- **Turn it on before the program's first allocation:** through the `beforeResume` hook if the setting can be made from outside on a suspended process **(check)**. `wpr` can also enable it by name, in a machine-wide registry key that stays behind for every later run of that name: avoid it, or always remove it again.
- **Elevation: (check).** The documentation doesn't say. If it is needed, this goes through `codetools_collector`, which puts HS after PF-6. Visual Studio's collector may offer a memory config; look in `AgentConfigs` first.
- Only the Windows heap is covered: `new`, `malloc`, `std::` containers. A program's own pool shows as one large block, and `VirtualAlloc`, mapped files and GPU memory not at all. The view shows the difference: "133 MB on the heap, of 165 MB private".

### What we do with it

- Same stacks, symbols and modules as the CPU reader; a heap snapshot is another section of the `.ctprofile`.
- **Difference:** group live blocks by allocation stack, subtract. Show growth in bytes and in blocks. "Allocated by" is the first frame outside the C++ runtime.
- **Repeated growth:** with three or more snapshots, mark groups that grow by about the same each time. That separates a leak from a cache filling up better than one difference does.
- **Never say "leak"** from a snapshot alone. The words are "still allocated".
- **Who keeps it (later):** from the allocation's line, Clang can often say which member the pointer ends up in, using the ownership work of feature 6. When the path crosses files it says it doesn't know.
- Debug builds add bytes around each block; sizes come from the heap, so note the build type.

### Steps

| Step | Content | Size | Done when |
|---|---|---|---|
| **HS-0 Spike** | `wpr` snapshots of a test program; read the events; then the same without `wpr`. Answer the three checks above | Medium, uncertain | A planted 10 MB kept in 5 blocks is found with its stack |
| **HS-1** | Snapshot button, storage, difference table with stacks and source links | Medium | Mockup 8 with real data |
| **HS-2** | Several snapshots, repeated growth, `heap_report` for Claude and Python (read-only; taking one follows `profile_start`) | Medium | A planted per-action leak is marked; a filling cache is not |

## Claude and Python

A `ProfileHost` in `idehosts.h`, implemented in `ide/hosts/`, used by both.

| Tool | Policy | Returns |
|---|---|---|
| `profile_list` | Read-only | Recordings of this folder |
| `profile_report` | Read-only | Hot functions, callers/callees, hot loops, findings; limits on rows, optional function or time range |
| `profile_compare` | Read-only | What changed between two |
| `profile_start` | As `debug_launch` | Builds and records a target of the open folder |
| `profile_attach` | Asks every time, as `debug_attach` | |

- Claude can't answer the UAC prompt or make elevation happen silently: with recorder B, `profile_start` waits for the user.
- Function names and paths in a report are data from a binary, not instructions.
- The loop this enables: profile, read the hot loop with its finding, edit, build, profile again, compare. The result is a measured change.

## Security

- **Elevated helper:** accepts a fixed message set (start with pid, rate, event groups; stop). It checks that the target belongs to the same user, limits the rate and duration, loads no DLL from the working folder, and runs no command.
- **Pipe:** current-user DACL as in `mcp::PipeServer`, a random name per run, and both ends check the other's process.
- **Location:** a per-user install puts the exe where the user's programs can replace it, and Windows would still ask to elevate it. Sign it when signing exists, and check its hash before starting it. This risk is a reason to keep recorder A first.
- **Nothing starts from project files.** `.codetools\` may hold display settings, never "profile on open" or a recorder path.

## Steps

| Step | Content | Size | Done when |
|---|---|---|---|
| **PF-0 Reader spike** (built) | `codetools_profile report <recording>`: unzip the `.etl` from an existing `.diagsession`, join stacks, modules, symbols; top functions with lines. LLVM against DbgHelp. Look for cached stacks | Medium, the riskiest | On the 10 MB typing recording, each of the top 20 functions is within 1 point of `profile_ide.py`'s figure |
| **PF-1 Record** | Recorder A, `beforeResume`, profiling preset, `.ctprofile`, `ProfileController` with start and stop | Medium | Profile a target from the Products tab; a `.ctprofile` is kept |
| **PF-2 Views** | Profile tab: hot list, call tree, details, flame graph, hide system code, search | Medium–large | 2 million samples: a new selection shows in under 200 ms |
| **PF-3 On the code** | Checksum and line carry-over, declarations by `usr`, templates summed, loops, heat in the editor, hover | Medium–large | Heat stays on the right lines after edits above them; changed lines lose it |
| **PF-4 Claude and Python** | `ProfileHost`, MCP tools, policy, bindings | Small–medium | Claude finds and explains a planted hot loop |
| **PF-5 Findings, comparing** | Hot-file checks, Findings tab, `performance-*` through the light bulb, compare | Medium | A planted copy in a hot loop is found, fixed, and the comparison shows the gain |
| **PF-6 Own collector, waits** | `codetools_collector`, timeline by state, what a thread waited for and what woke it | Large | Works on a PC without Visual Studio; explains a planted lock wait |
| **PF-7 Counters, assembly** | Cache misses and branch mispredictions where offered; heat on feature 31 | Medium | Per-function cache misses on both of your PCs, or a clear "not available" |
| **PF-8 Linux** | `perf` through the agent, DWARF symbols | Medium | Same views for a program on a host |
| Later | File I/O, live CPU profile, optimizer remarks, sample PGO | | |

The Performance panel (US-0 to US-2) and heap snapshots (HS-0 to HS-2) have their own tables above.

### As built (PF-0, 2026-12-30)

- **`profile`** has `Trace` and `TraceBuilder` (the joining), `addEtlEvent` (events from their bytes), `Profile` and `makeReport`: std only. **`profile_read`** has `readRecording` and `PdbSymbols`; only `codetools_profile` and its tests link it.
- **Checked against xperf** on recordings of codetools opening the 10 MB file (3,231 samples) and of typing in it (6,746): the top 20 functions by own and by total time all agree to 0.00 points.
- **Code in no module** is one row, `(unknown)`: 8% of the typing recording. Probably code made at run time (Blend2D and the graphics driver do that); not looked into.
- **DbgHelp reads the PDBs, not LLVM.** Both gave the same functions and lines. LLVM 23.1.2's own reader misses many inlined functions in what MSVC compiled (84 functions had other own times); DWARF for Linux is a separate matter.
- **No cached stacks** in what Visual Studio's collector records. A trace that has them is refused with a message.
- **Stacks go in and out of the kernel** more than once (window procedures), so a stack is never sorted into a kernel and a user part.
- **The recording is of the whole PC**, but only the target has stacks; that is how the process is picked. Samples from before stacks were on are left out and counted.
- **Merged functions** (`/OPT:ICF`) list their other names. That list costs most of the time: 3.8 s for a report with codetools' 362 MB PDB, about 0.6 s without. It is stored in the `.ctprofile`.
- **Recordings are zip files with 64-bit fields**, whatever their size.
- **`.ctprofile` (PF-1, part 1):** `makeProfile` takes one process out of a trace, and every report is made from that, so a raw recording and its `.ctprofile` can't disagree. Stacks are a shared tree. Checksums of the sources are the compiler's own, from the PDB. The machine is the processor's name, not the computer's. 0.4 and 1.1 MB for the two recordings above; a report takes 0.1 s.
- **Starting suspended:** `ProcessOptions::suspended` and `Process::resume()`. The collector attaches to a program that hasn't run yet, so its first instructions are in the profile.
- **The IDE (PF-1, part 2):** `ProfileController`, `ProfileRecorder` (the steps, on a thread; no window needed to test it) and `ProfileStore`.
  `RunController::profile()` starts the program suspended, `onProgramSuspended` says so, `resumeProgram()` lets it go; `onProgramStarted` comes then, so the Performance panel starts with the program.
- **The collector's session** has a GUID, not a number, and `update /lifetimeProcess:<the IDE>`: it ends and removes its files a few seconds after the IDE is gone, however that went. The same option on `start` does nothing.
- **The collector exits with 0 whatever happens** and its messages are translated. Only an answer about a session it has contains `{id}`; that is what is checked.
- **The build (PF-1, part 3):** `ProfilingBuild` and `ProfileBuildDialog`. Asked for a Debug build, one without a build type (from the File API model when there is one, else the preset), or a program already built without a PDB (from the path in its debug entry). A preset that fits is offered before a new one is made: here, `ninja-profile`.
- **The preset** takes the inherited release flags and adds `/Zi` and `/DEBUG /OPT:REF /OPT:ICF`; gcc and clang get RelWithDebInfo. For a folder without preset files the built-in Release is used, since a user file would hide the built-in ones.
- **Not known before the first build:** whether a Release build that was never made will have a PDB. It is built without a question; the profile then says so, and the next time asks.
- **Not done:** exported names for system DLLs (a module without a PDB is one row), and Microsoft's symbol server.

### As built (PF-2, 2026-12-30)

- **`profile/aggregate.h`** has all the numbers. A `CallTree` is made once for each way to look at a profile (hide system code, inlined functions on their own); a `Selection` (time, threads) only counts again, over the tree. `makeReport` is the same with everything selected.
- **System code** is a function without a source file, or with one under Visual Studio, Windows Kits or Microsoft's own build folders (`...\src\vctools\crt`), which the PDBs of the static runtime name. Third-party libraries built with the program count as yours.
- **Stacks with nothing of yours** stay visible as one row, `(no caller of yours)`: 26% of the typing recording, 5% of the opening one. A profile without any function of yours (no PDB) hides nothing.
- **Checked** against a second, slow count that walks every stack, on made-up profiles with recursion, inlining and system code; and on both recordings the report is byte for byte what it was.
- **The tab's tables** (part 2): `ProfileEditor`, `ProfileView`, `ProfileModel` in `ide/profile/`. Reading the 1 MB profile and counting take 26 ms in a Debug build, on the model's thread; a newer question cancels the one before.
- **The hot functions are a `ListView`** with headings over it, not a `TableView`: that one selects cells, and its Enter moves down instead of opening the line.
- **The call tree opens** as long as one call has at least half of its caller's time. A function without time of its own opens at its first known line.
- **The pictures** (part 3): `ProfileTimeline`, `FlameCanvas` and `CallBands`, with their sums in `ProfileLayout`. The flame graph shares its pane with the call tree, the bands theirs with the two lists, which stay as the way to see everything as text. A drag selects when the button is let go.
- **Colors by module:** three, then gray. Of the theme's series colors, blue, orange and magenta passed a check with every kind of color vision; no other three that were tried did. Boxes are pale for their text and have a strip of the full color. Modules with source of yours come first, then by time in the whole recording, so a selection never changes a color. A program linked into one `.exe` is all one color while system code is hidden.
- **In a flame graph** calls too narrow to see are merged into one box, "12 more". Boxes and bands leave out namespaces and template arguments; the tooltip has the full name.
- **Keys:** Alt+F2 and Shift+Alt+F2. The recorder no longer runs `codetools_profile report`; the tab shows the same numbers.

### As built (PF-3, 2026-12-31)

- **The numbers** (part 1): `profile::samplesOf` counts samples by any group of places in the code. A line, a loop and all instances of a template are such groups, so one count, checked against the slow one, serves all three (`ide/profile/ProfileCode.h`). On both recordings the lines add up to the function table exactly.
- **Loops come from the tokens** (`lex::cpp::loopsIn`), not from the AST: for C++17 on Windows, Clang doesn't parse the body of a template that isn't used (`-fdelayed-template-parsing`), and turning that off would change the problems every editor shows. Loops made by a macro aren't seen.
- **The text that was compiled** is looked for on disk, among the kept copies, then in the profile's commit, always by the compiler's checksum. When a recording ends, the sources that commit doesn't have are copied to `<name>.sources` beside the `.ctprofile`, named by checksum. A repository inside the folder (`3rdparty/newui`) counts as not committed.
- **Declarations** are found by line in the project index. Functions the compiler generated, and code the index leaves out (vendored folders), keep the PDB's name.
- **Heat** (part 2): newui's `TextFoldingController` has a heat lane between the breakpoints and the line numbers, off by default; its marks move with edits as folds do. `ProfileHeatController` fills it, for the profile whose tab was in front last and the time selected there. Percentages are of that time and include what a line calls; a loop on several lines has a bracket. A line shows from 0.5%.
- **A changed line** loses its heat with the next count, a fraction of a second after typing pauses; until then the mark stays where it was. Undoing the change brings it back. The counts run on a thread, over a snapshot of the text. In a file of 10 MB the first takes 0.6 s (Release), and an edit is as fast with heat as without: 149 ms each, over MCP.
- **Without the compiled text** there is no heat, and a line above the editor says so, but only if the file would have had any.
- Menu commands that are on or off now show a check mark in the menu bar too.
- **The tab on the code** (part 3): `ProfileCodeController` finds the declarations in the project index on a thread, and again when the index reads one of the profile's files anew. Instances of a template are one row with their common time; picking it shows the callers, callees and numbers of the hottest one, and says so. A lambda in a template is a row of its own. Without an index the instances stay apart.
- **Hot loops** are those of the picked function, where they are now; for a template, all its instances together. **Go to Source** and a double-click go to where the line is now, unsaved edits included; for a changed line, to where it was, and the status bar says so.
- **Hover:** the share includes inlined code, so it can be more than the row in the tab, which counts that in the caller. Constructors say nothing: a name there means the class.

### As built (PF-4, 2026-12-31)

- **Reading** (part 1): `profile_list` and `profile_report`, and the same two in Python, through `scripting::ProfileHost` (`ide/hosts/ProfileHostController`). The report is made by `ide/profile/ProfileReport` from the `.ctprofile`; no tab is opened.
- **Inlined functions are on their own** in a report, so its numbers can differ from the tab's function list, which counts them in the caller. Lines and loops agree with the heat in the editor.
- **Instances of a template** are one row by name alone (module, and the name without its arguments): the project index isn't needed. Overloaded templates of one name are one row too.
- **Loops are sorted by their own time**, since a program's main loop has nearly all of the total. Looked for in the 20 hottest files by own and by total time.
- **Lines are those of now**, unsaved edits included. A changed one has `compiledLine` and `lineNow` instead.
- **Recording** (part 2): `profile_start` and `profile_stop`, and `codetools.profile_start()`, `profile_stop()` and `profile_state()`, all through `ProfileController`. `profile_start` waits 120 s unless told otherwise; `profile_list` has the state of the recording and can wait for its end too.
- **A build that would mislead** is refused with the reason, and with the preset that fits if there is one. In a bob folder too, where Debug > Profile itself asks nothing.
- **The new tab** opens behind the one in front; its heat shows in the editors at once.
- **A program without an end** is recorded until `profile_stop` or the limit, and goes on running; `debug.stop` ends it.
- **Checked with programs of others** (2027-01-01; LULESH and "Ray Tracing in One Weekend", 24 s to 12 minutes): each function's share is within 0.013 percentage points of what `xperf` reads from the same file, work that was made more expensive is found where it was added, and the total is 1 to 2.5% above Windows' CPU time for the process. Recording costs about 1%, in short runs up to 7% (measured while other builds may have run).
- **Full speed** (`ProcessOptions::fullSpeed`): with Windows' power throttling on, off or left to Windows, the same run took 11.4 to 13.0 s, 5.7 s or 8.4 to 8.9 s of CPU time (three each, taking turns). A recorded program has it turned off. Other work on the computer, such as a build, still makes times differ, by half or more; shares move by a point or two. PF-5 has to compare shares, or several runs taking turns.
- **Not built:** `profile_compare` (PF-5), `profile_attach` (no command for it in the IDE yet).
- On the two recordings a report has about 10 KB and takes 0.8 s with reading (Debug build), 0.02 s for the next question.

**Order.** US-0 and US-1 first: small, useful at once, and independent of the trace reader. Then PF-0, on its own. PF-1 and PF-2 can run in parallel once the model's header is fixed, PF-2 on recordings from PF-0. PF-3 needs both. PF-4 can follow PF-1 with the plain report. HS-0 can follow PF-0, since it needs the reader's stacks and symbols; HS-1 follows PF-2, for its views.

### As built (code map, 2026-12-31)

- **The numbers** (part 1): `fileCosts` counts each file's samples over the function table's own tree, with every other number of the selection (`ProfileNumbers::files`). A function with code in two files (a constructor with initializers in its header) is split between them, where the table names only its hottest line's file. Samples of code without a known file are `elsewhere`, so the map can say what it leaves out.
- **The files** (`mapFiles`) don't depend on the selection: the project's, then those only the profile names. A file that isn't on this computer is as long as the last line the profile names.
- **The picture** (`mapTree`, `mapBoxes` in `ProfileLayout.h`) is a squarified treemap. Areas are in proportion within a folder; between folders only about, since titles take room. By lines, a box's place doesn't depend on the samples.
- **Measured** in Debug on both recordings, about 1,280 files: 4 to 5 ms to count, 0.7 ms to lay out, 25 ms for the folders, 50 ms to look whether files changed (0.6 s to read them all the first time).
- **The view** (part 2) is `CodeMapCanvas`, the third choice beside Call Tree and Flame Graph. `ProfileCodeController` finds the files on its thread while the map is shown, and again when the index changes. Five steps of the editors' heat color (none, under 1%, 1%, 3%, 10%) mean the same in every profile; the strongest still leaves text readable in the dark theme.
- **A click on a file** filters the function list (`ProfileModel::setFile`) by any code of a function in that file, so one with code in two files is listed for both. The title of the whole picture goes up a folder, since the mouse had no other way out.
- **Drawn** in Release in 4 to 5 ms with about 1,180 boxes, layout included. Asking the theme for each box's color had taken 22 ms more.

### When, and on which branch

As of 2026-12-30, RH-4 (remote debugging) is starting on `master`: its first part, separating `dbg::IDebugSession`, went in today, and `DapSession` comes next.

| When | Work | Branch |
|---|---|---|
| Now, before `DapSession` grows | The two seams: `Process::usage()` and `Snapshot::processId` | Straight to `master`, a small commit |
| Now, beside RH-4 | US-0, US-1 | `usage-graph` |
| Once RH-4's debugger work has settled | US-2: it touches `DebuggerController`, as RH-4 does | `usage-graph`, after merging `master` into it |
| After US-1, or beside it | PF-0. New files only, nothing in the IDE | `profiler` |
| After PF-2 | HS-1, HS-2 | `heap`, from `master` |

`processId` goes in early for a reason: `DapSession` then supplies it from the start (DAP reports a process id), instead of being changed later.

**In a worktree** (`git worktree add ..\cpp_codetools-usage usage-graph`), as earlier lanes did with branches:

- `3rdparty/newui` is not in git, so a new worktree fetches its own copy. That is right for work that changes newui (PF-3's heat lane). For US, point `FETCHCONTENT_SOURCE_DIR_NEWUI` at the existing checkout instead, and don't edit newui from there.
- `out\` is per worktree: one full build each. LLVM is shared through `CPPCODETOOLS_LLVM_ROOT`.
- Start the second IDE with its own `--settings`, `--session` and `--mcp-pipe`.
- GUI tests take the mouse and keyboard: never in two worktrees at once.

**Where merges will collide:** the root `CMakeLists.txt`, `unittests/CMakeLists.txt`, `ide/IdeWindowController.*` and `codetools.newui`. All one-line additions, but these were also the most-changed files of the last 40 commits. `RunController` is the only other shared file in US-1. Merge `master` in often, and merge US-1 back as soon as it works instead of holding it for US-2.

**Dependencies.** Feature 12 shares the layout code, 31 the assembly view, 6 the clang-tidy link, 41 the agent. None blocks PF-0 to PF-4.

**New files** go in the root `CMakeLists.txt`; `codetools_profile.exe` (and the collector) also in `cmake/install.cmake`.

## Tests

- **Reader, no trace needed:** the joining logic takes plain event structs, so tests feed split stacks, late stacks, reused thread ids, unloaded DLLs and lost events.
- **Reader, real:** a small recording and its PDB in `unittests/data` (under a few MB), with known answers.
- **Known program:** functions `burn30` and `burn70` spinning for fixed shares, one inlined, one in a DLL, one recursive, one template with two instantiations. Expected shares within 5 points. Skipped when no recorder is there.
- **Hot code:** source plus a made-up line profile in, loops and findings out. No recording needed.
- **Heat:** edits above, inside and across hot lines (`nativeeditcontrols_tests`).
- **IDE:** `codetools_guitests` opens a stored `.ctprofile`, picks a function, checks the line. No recording in GUI tests.
- **Usage:** a test program that holds a known amount of memory and keeps a known number of cores busy, with a child that ends early. History thinning keeps peaks. No GUI needed for either.
- **Heap difference:** made-up blocks and stacks in, growth table out; repeated growth against a filling cache.
- **Damaged files:** cut and altered `.ctprofile` and `.etl` files end in a message.
- **Speed:** opening and re-selecting 2 million samples joins `benchmarks.md`.

## Risks

- **VS's recordings are undocumented.** The ETL inside is standard ETW, but which events it holds may change with an update. Check the version, fail with a clear message, and have recorder B as the way out.
- **Stack joining is where profilers go quietly wrong.** Hence PF-0's comparison with `xperf`, repeated in the tests.
- **Line heat in optimized code is approximate.** Prefer loops and functions, and say so in the guide.
- **Counters:** a sample lands a few instructions after the miss, and says nothing about which field. Virtualization settings may remove them altogether.
- **Symbolizing big PDBs** (LLVM's own) may be slow: cache results by PDB GUID and age.
- **Parsing hot files costs seconds each** (the index's 5 s a file). Background, few files, cached by content and flags.
- **Scope.** WPA covers all of Windows; this doesn't try to. Power, drivers, GPU and boot stay out; use WPA for them.

## Decisions to make

1. Recorder A first, B at PF-6 (recommended), or B right after PF-2 so nothing depends on Visual Studio?
2. Keep the raw `.etl` beside the `.ctprofile`? About 130 MB per recording in our tests. Proposed: only for the last one.
3. Start US-0 and US-1 now on a branch, beside RH-4 (recommended), or after RH-4?

## Corrections this makes to other docs

- `bluesky/bluesky.md` §9.3 and the roadmap's register say real cache-miss data needs VTune or a special driver. Windows records hardware counters through ETW (`wpr -pmcsources` lists them). The advice stands for *field-level* misses, and the static "layout risk" flag is still worth having.
- The register's "Flame-graph gutters" (parked) and "Sampling profiles from ETW" (research) become this feature. "Thread contention ribbons" is PF-6's timeline.

## References

- System trace sessions: https://learn.microsoft.com/en-us/Windows/Win32/etw/configuring-and-starting-a-systemtraceprovider-session
- Stack events: https://learn.microsoft.com/en-us/windows/win32/etw/stackwalk-event
- Session settings (stacks, rate, counters, stack caching): https://learn.microsoft.com/en-us/windows/win32/api/evntrace/ne-evntrace-trace_query_info_class
- Hardware counters: https://learn.microsoft.com/en-us/windows-hardware/test/wpt/recording-pmu-events
- VSDiagnostics: https://learn.microsoft.com/en-us/visualstudio/profiling/profile-apps-from-command-line
- Heap tracing: https://learn.microsoft.com/en-us/windows-hardware/test/wpt/startheaptrace
- Heap snapshots with `wpr`: https://learn.microsoft.com/en-ca/windows-hardware/test/wpt/record-heap-snapshot
- Heap snapshots, how they work inside: https://gary-nebbett.blogspot.com/2024/01
- Making a custom pool visible to heap tools: https://learn.microsoft.com/en-us/visualstudio/profiling/custom-native-etw-heap-events
- Sample PGO in MSVC: https://devblogs.microsoft.com/cppblog/?p=36517
- `llvm-profgen` on Windows: https://lists.llvm.org/pipermail/cfe-commits/Week-of-Mon-20240325/562080.html
- In the repo: `docs/benchmarks.md` (Profiling), `docs/large-files.md`, `docs/ide-mcp-security.md`, `docs/remote-host-plan.md`
