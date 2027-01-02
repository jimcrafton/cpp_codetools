# Building and debugging

## Choose what to build

The Build toolbar has two lists:

- **Preset:** a named configuration from `CMakePresets.json` or `CMakeUserPresets.json`. If the project has neither, codetools offers
  `default-debug` and `default-release`, which build in `out/build/`.
- **Target:** the program or library to build and to start. You can also right-click one in Products and choose **Set as Startup Target**.

| Command | Keys |
|---|---|
| Build | Ctrl+Shift+B |
| Configure, Rebuild, Clean, Cancel Build | Build menu |

Building saves your files first. The Build panel shows progress and output.

## Fix errors

**Problems** lists the errors and warnings of the last build. Click one to go to the line. For a selected problem you may see:

- **Apply fix**, when the compiler or codetools knows the correction. Its menu can fix all others like it in the file.
- **Fix with Claude**, or **Fix build errors** for all of them.

## Run and debug

| Do this | Keys |
|---|---|
| Start in the debugger, or continue | F5 |
| Start without the debugger | Ctrl+F5 |
| Set or clear a breakpoint on this line | F9 |
| Step over, into, out | F10, F11, Shift+F11 |
| Restart | Ctrl+Shift+F5 |
| Stop | Shift+F5 |

F5 and Ctrl+F5 build the target first. Arguments, environment variables and the working folder are set in **Debug > Launch Settings...**

A program started with Ctrl+F5 on this computer has no keyboard input. If it needs some, run it in the Terminal panel.

When the program stops, the Debug panel shows:

- **Call Stack:** click a function to see its code and variables. Library code is folded into one *External code* row.
- **Locals** and **Watch:** open a value to see its parts. Add your own expressions to Watch.
- **Breakpoints:** Space switches one on or off, Delete removes it.
- **Console:** type a debugger command.

You can also:

- Debug a running program: **Debug > Attach to Process...**
- Look at a crash: **Debug > Open Crash Dump...**
- Ask Claude about it: **Claude > Ask Why the Program Stopped**

Conditional breakpoints, breakpoints on data, threads, memory and disassembly have no panel yet. Claude can use them for you, and so can
[Python scripts](../py-codetools-module.md).

## See CPU and memory

**View > Performance** graphs what a program uses while it runs, together with the programs it starts. It follows the one you started last,
with F5, Ctrl+F5 or **Debug > Attach to Process...**:

- **CPU**, in processor cores in use: 1.8 is one core and most of another.
- **Memory**, as private bytes: what the program has asked for. Below it are the working set (what is in RAM now) and the peak.

Point at a graph to read both values at that time. The table lists each process; `conhost.exe` is what Windows adds to a console program. Every run is recorded from its start, also while the panel is
closed, and stays until the next start. After an hour older parts get coarser, but short peaks stay visible. A program that ends within a moment
can't be measured. If you start a program while you look at this panel, codetools comes back to it after the build; otherwise it shows the
program's output. Programs on a host aren't shown yet.

Marks on the time axis say what happened. Point at one to read it, click it to go there:

- **Circle:** a breakpoint. **Triangle:** an exception or a bob trap. A click opens the line.
- **Square:** a line the program printed that matches your pattern. Set it in **Options > Performance > Mark output lines**, such as
  `error|loaded`. With Ctrl+F5 that is the text in Output's Program tab; with F5, the Debug panel's console (`OutputDebugString`), because a
  debugged console program has a window of its own.

Shaded time is when the debugger held the program, so a flat line there isn't idling. Options can also show threads, handles, GDI and USER
objects, and bring the panel to the front whenever a program starts.

codetools looks for the programs a debugged program starts every two seconds, and more often at first. One that ends sooner can be missed.

Ask Claude about it, such as "does memory keep growing while this runs?": it reads the same numbers.

## See where a program spends its time

**Debug > Profile** (Alt+F2), or **Profile** in the menu of a program in the Products tab, builds the program and records its CPU use from its first
instruction. The recording ends when the program does, when you choose **Debug > Stop Profiling** (Shift+Alt+F2), or
after five minutes (**Performance > Longest profile** in the options). After Stop Profiling the program goes on running; Shift+F5 ends it.

A few seconds later the profile opens as a tab. Programs yours starts are not in it.

- **The timeline** has a lane for each thread, the busiest first; higher is busier. Drag across it to look at that part of the time only: everything
  below follows. Escape or **Clear** goes back to all of it.
- **The functions**, by the time they took: **Own** is time in the function itself, **Total** includes what it called, **Samples** says how often it was
  seen (four times a millisecond while it runs). Click a heading to sort. Rows with fewer than 10 samples are faint: too few to say much.
- **The call tree** under them is open along the path that took the most time. **Flame Graph** shows the same as a picture: each box is a function,
  under the one that called it, and as wide as its share of the time. The order from left to right is by time spent, not by when it ran. Click a box to
  zoom in, Backspace goes back. Colors tell modules apart.
- **Code Map** shows where in the project the time went: each source file is a box in the box of its folder, and the darker it is, the more of the time
  went to its own code.
  - **Lines** makes files as large as they are long, so you also see the ones that took no time. **Time** makes them as large as their time.
  - Click a file to list only its functions; **Clear** lists all again. Double-click it, or press Enter, to open its hottest line.
  - Click a folder to zoom in on it, and the title at the top to go up again. Backspace goes back, and the arrow keys go from file to file.
  - Sizes compare well within a folder; between folders only about, as their titles take room. Files too small to see are one box, such as `23 more`.
  - Your project's files come from the folder's index, so they can take a moment after opening it. Files of libraries appear when the profile has them.
  - Time without a known source file isn't on the map; the line above it says how much that is.
- **The function you pick** is at the right, with who called it and where its time went: as **Bands**, or all of them as **Lists**. Click one to go to it.
- **Rest the pointer** on a function, a box or a band for its full name and numbers.
- **Double-click** a function, or press Enter, to open its hottest line, where it is now if you have edited the file since. The status bar says so when
  that line itself was changed.
- **A template's instances** are one row with all their time, like `sum<...> (3 instances)`. Click its arrow, or press Right and Left, to see each. The
  details are then those of the hottest one. This needs the folder's index, so it can take a moment after opening the folder.
- **Hot loops**, in the details, are the loops of the picked function that cost most. Click one to go to it.
- **Hide System Code** is on at first: time in Windows and the C++ libraries counts for the function of yours that called them. Time that no function of
  yours caused is the row `(no caller of yours)`.
- **Search functions** looks in names, files and modules.

While a profile is open, the editors show it beside the code:

- **A strip and a percentage** in the margin say what a line cost with everything it calls, from 0.5% of the CPU time. A loop has a bracket over its lines
  and the sum of all of it. The strip at the right has a tick for each hot line. Rest the pointer on a percentage for its samples and the recording's date.
- It is the profile whose tab you looked at last. Select a part of its timeline, and the editors show that part. Close its tab, and the heat goes.
- It moves with the code as you type. A line you change loses its heat, as its cost is no longer known.
- If the version of a file that was compiled can't be found any more, there is no heat, and a line above the editor says so.
- **Debug > Heat in Editors** turns it off and on.
- **Rest the pointer on a function's name** in C++ code to see what it cost, such as "4.1% of the last profile, called mostly from paint".

While it is recorded, a program runs at full speed: Windows otherwise slows down programs that have no window in front, and two recordings would be
hard to compare. Other work on the computer, such as a build, still makes the times longer. A program that works in the background can be slower in everyday use than its profile says. The percentages hardly change.

In optimized code a single line is approximate: the compiler mixes neighbouring lines. The sum of a loop is safer.

**Debug > Open Profile...** lists the profiles kept for the folder. A `.ctprofile` also opens from the explorer or with File > Open File.

A profile needs an optimized build with debug information: a Debug build spends its time in other places, and without a PDB there are no
function names. If the selected CMake preset isn't like that, codetools asks first:

- **Add Profiling Preset** adds one that inherits the selected preset, but is Release with symbols and has a build folder of its own. It goes into
  `CMakeUserPresets.json`, your own presets, which you usually don't commit. If the project has a preset that fits, the button is
  **Use That Preset**. Either way it becomes the selected preset, and its first build is a full one.
- **Record Anyway** records this build. The profile says above its results what to be careful about.

In a bob folder nothing is asked; the profile says so when it was built with `-O0` or has no PDB.

Each profile is kept as a `.ctprofile` file with the folder's private state, in
`%LOCALAPPDATA%\codetools\workspaces\<folder>\profiles\`; Output's IDE tab gives its full name. The newest 20 stay; rename one to keep it
longer. Sources you hadn't committed when you profiled are copied to a `.sources` folder of the same name, so that their lines can still be found
after you edit them; they are deleted with the profile, so rename both. The profile itself has no source text. It holds the paths of your source files, so think of that before you pass one on.

Recording looks at each busy thread 1,000 times a second and stops it for a few microseconds each time. That slows a program down by up to about a tenth, mostly one
with a single busy thread, and hardly changes the shares. **Performance > Profile samples per second** in the options takes fewer. Record for a few
seconds at least: a short recording is less exact. Time in Windows itself counts for the function that called it; time spent waiting is not shown.

Only 64-bit (x64) programs can be profiled, and not ones that run as administrator. Programs on a host, and programs for Linux, can't be profiled.
After Run on Host, pick **This computer** in the Build Host toolbar first.

**Claude can do this too.** Ask it "why is this slow?". It builds and records a program of the open folder with the launch settings you gave it, then reads the
hottest functions, files and loops, and the lines of a function with their source text. After a change it can record again and tell you what that brought.

- You see the recording as if you had started it, and can stop it. The profile opens as a tab behind the one you are working in.
- It is asked for like the debugger: the Claude panel asks you once in a conversation, other MCP clients need the Standard policy.
- No dialog opens for it. A build whose numbers would mislead is refused, unless Claude asks for that build anyway; it never adds a preset.
- It can't stop a recording that you started.

## Make an installer

1. Set the path to `winstaller.exe` in Options.
2. Make sure the project has CMake `install()` rules. They decide what goes in.
3. Fill in **Build > Installer Settings...**; this writes `installer.json5`.
4. Choose **Build > Build Installer**, then **Show Installer in Explorer**.

codetools builds the MSI but never installs it.

## bob projects

A folder with a `bob.json5` is built with bobc; its profiles take the place of presets. If a folder has bob files but no `bob.json5`, use **Create
bob.json5**. F5 works as in C++: breakpoints and stepping are on bob lines, and the debugger stops where a contract fails.

If the folder also has a `CMakeLists.txt`, CMake builds it.

A target can be a program for Linux: `{ name: "hello-linux", main: "hello.bob", system: "linux" }`. It is built here, into `linux/` in the output
folder, and runs on a Linux host (below). The runtime for Linux is looked for beside
bobc and in bob's `linux-release` build; `linuxRuntime: "<folder>"` names another. Debugging it takes a bobc and a runtime with `-g` for Linux: then
`bobDebug.py` is beside `libbobrt.a`. With an older one `-g` is left out.

## Linux hosts

List your machines in **Options > Remote Hosts**, separated by `;`: `Dev box = ssh me@devbox; Ubuntu = wsl Ubuntu`. ssh uses your own keys and
`~/.ssh/config`. Only this setting names hosts; a project can't.

| In the menus | What it does |
|---|---|
| File > Open Folder on Host... | Opens a folder that is on the host (below) |
| Tools > Connect to Host... | Connects this folder. The first time it asks, and puts a small helper program into `~/.codetools/agent` there |
| Tools > Push to Host | Saves your files and sends the project |
| Debug > Run on Host | Builds the program and runs it there. A CMake project is built on the host; a bob program for Linux is built here and sent. It opens in the Terminal panel; Shift+F5 stops it |
| Build > Build, with the host picked in the **Build Host** toolbar | Sends the project and builds it there (CMake) |
| F5, Ctrl+F5, with the host picked in the Build Host toolbar | Builds there, and debugs or runs the program there |
| Tools > Open Terminal on Host... | A shell there |

**What is sent.** The files git knows, and new ones it doesn't ignore, to `~/.codetools/work/<project>-<id>/src`. Only what changed is sent, and a file you
delete here is deleted there. Without git, build folders and files that look like keys are left out. Links and submodules aren't sent.

**Files changed on the host** are never overwritten or deleted: the push stops before it changes anything, and Output lists them. Keep what you need of
them, delete them there, and push again.

**A folder that is on the host.** **File > Open Folder on Host...** lists the folders there; pick one, and pick **Open** in it. The first time,
codetools asks whether it may save into that folder. It then works on a copy on this computer, and the title and status bar show `project [Dev box]`.

- Every save goes to the host at once. So does every other change of the copy: Replace in Files, a rename, Claude's edits, new and deleted files.
- **A file that was changed there too** is never overwritten: the merge editor opens, with the copy's text as *Mine* and the host's as *Host*. **Save and
  Send** writes the result to both. **Tools > Merge Changes on Host...** goes back to those you left. A file that isn't text is a question.
- **Without a connection** you can go on. The status bar says how many changes wait, and a tab's title says *not sent yet*. They are sent when you
  connect again (**Tools > Connect to Host...**); opening the folder from Open Recent doesn't connect by itself.
- **Changes made on the host** (a `git checkout` in a terminal there, a generator) come here by themselves while you are connected, and the open tabs show
  them. A file with unsaved edits stays as it is, and its tab says *changed on Dev box too*: save it to merge both, or close it without saving to get the host's.
  After a lost connection everything is compared once you connect again. codetools doesn't connect again by itself.
- Deleting more than 20 files at once, or all there are, is asked about before they are deleted there.
- **What stays on the host:** what git ignores, `.git`, links, submodules, files over 10 MB, and names Windows can't have or can't tell apart (`Src` and `src`). Output lists them. New files here
  that git ignores there, and build folders, aren't sent. Above 50,000 files or 1 GB it asks first.
- **Build, F5 and Ctrl+F5** work in that folder itself, for a CMake project. Nothing is pushed: what you changed goes there first, and a file that was changed
  on both sides has to be merged before the build starts. There is no Build Host to pick, as this computer doesn't build it; without a connection,
  Build says so. The build folder must be inside the project, and not behind a link that leads out of it. codetools puts a `.gitignore` into a build folder it makes, so that git and
  the copy leave it out.
- **Git** runs on the host, with the settings, hooks, sign-ins and SSH keys it has there, while you are connected. See [Git](git.md), "A folder on a host".
- The copies are in `%LOCALAPPDATA%\codetools\hosts`; **Options > Remote Hosts > Copies of host folders** names another place.

**Building on the host.** The Build Host toolbar shows while you are connected and the folder is a CMake project. Pick the host in it, and Configure,
Build, Rebuild and Clean run there with the host's own CMake and compiler. Every build sends your changes first. Presets are those meant for the host
(a `condition` on `${hostSystemName}`), and the build folder must be inside the project. Problems open your files here; one in a header of the host
opens a read-only copy. Disconnecting goes back to "This computer".

**Editing Linux code.** While the host is picked, the C++ editors read your code as its compiler does: `<unistd.h>` is found, and `#ifdef __linux__`
code isn't faded. This starts once the project has been configured there. The first time, codetools copies the host's headers to `.codetools\remote`
in the background; Output says when it is done. Go to Definition opens those copies, read-only. The explorer keeps showing this computer's build.

**F5 and Ctrl+F5 on the host.** With the host picked in the Build Host toolbar they build there and start the program there. A Linux program built
here is sent and started there too, while you are connected. Breakpoints, stepping, the call stack, locals and watches work on your files here. The
debugger is the host's own: `lldb-dap` 20 or later, else `gdb` 14 or later; install the package `lldb` or `gdb` there, or Xcode on a Mac. To pick another, use
**Options > Remote Hosts > Debuggers**: `Dev box = gdb; Ubuntu = /opt/llvm/bin/lldb-dap`.

- **Launch Settings...** give the arguments, variables and working folder (one inside the project). A program with a window needs the host's
  `DISPLAY` or `WAYLAND_DISPLAY` there, such as `DISPLAY=:0`.
- The program runs in the **Terminal** panel's Program tab, where you type to it. Ctrl+C there ends it; under the debugger it stops it, as Break does.
  Closing the tab ends the program. With **Options > Remote Hosts > Run programs in the Terminal panel** off, what it prints is in the Debug panel's
  console (F5) or Output's Program tab (Ctrl+F5), and it gets no input. On a Mac, F5 always works that way.
- Attach, Open Crash Dump... and Start Debugging... are for this computer. A program started by F5 there can't be detached.
- A bob program for Linux is debugged there too, with breakpoints in your files here. Strings, arrays and objects are shown as bob shows them; the
  sources needn't be on the host. In a core dump of one, that takes gdb: with lldb they are plain memory.
- Only you can start something on the host. Claude and scripts can look at the stopped program and step it. With lldb, evaluating expressions and
  conditional breakpoints need the full MCP policy, because lldb can run commands there; a breakpoint that already has a condition is left out.

**A crash on the host.** **Debug > Open Core Dump on Host...** lists the core dumps there, the newest first: in the project's folder on the host, in the
folders where Ubuntu and systemd put them, and for WSL those Windows keeps in `%TEMP%\wsl-crashes`. **Another File...** takes any path on the host. You see the line it crashed
on, the call stack, variables and threads; nothing can run. The program is found from the dump: it must still be where it ran, and not be built again since.

- Most systems keep no dumps unless asked. **Options > Remote Hosts > Keep core dumps** asks for them when you start a program with Ctrl+F5 there (WSL needs no
  setting). They can be large, and stay on the host until you delete them. Under F5 the debugger stops at the crash itself.
- A dump marked *compressed* (systemd's) must be unpacked first: choose it, and the status line has the command.

**Run on Host** works for any 64-bit Linux program built here. Otherwise a CMake project is sent and built on
the host: codetools picks the host in the Build Host toolbar for you, and it stays picked. A program for another CPU, or one that needs a newer glibc than the host has, is
refused before it is sent. **Launch Settings...** has the arguments and variables, and a list of files and folders of the project to send along. They
keep their place in the project, below the folder the program starts in.
