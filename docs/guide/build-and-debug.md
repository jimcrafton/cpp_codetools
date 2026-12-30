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

A program started with Ctrl+F5 has no keyboard input. If it needs some, run it in the Terminal panel.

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
