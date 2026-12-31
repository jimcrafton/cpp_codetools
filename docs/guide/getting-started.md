# Getting started

## Install

You need 64-bit Windows and, to build C++ projects, Visual Studio with the C++ tools and CMake support.

- **With an installer:** run `codetools-<version>.msi`.
- **From source:** follow [developing.md](../design/developing.md), then start `codetools.exe` from the build folder.

Some features need something more, and say so when it is missing:

| Feature | Needs |
|---|---|
| Git | `git.exe` |
| The Claude panel | A Claude Code login |
| newui projects | Python 3 |
| bob projects | A bob checkout, set in **Tools > Options** or by the `BOB_ROOT` variable |
| Building an installer | `winstaller.exe`, set in **Tools > Options** |

## Open a project

For a folder on a Linux host, see [Linux hosts](build-and-debug.md#linux-hosts).

Choose **File > Open Folder...** (Ctrl+Alt+O) and pick the folder with your `CMakeLists.txt`. There is no project file to create. Next time,
codetools opens the last folder by itself; others are under **File > Open Recent**.

The first time, codetools reads the whole project in the background. You can edit straight away. Symbols, references and class views fill
in as it goes.

## Or create one

1. Choose **File > New Project...**
2. Pick a template and a name.

   | Template | Makes |
   |---|---|
   | Console app | A C++20 program |
   | Static library, Shared library | A C++20 library; the shared one comes with a program that uses it |
   | newui app | A C++20 window |
   | C++ app + bob DLL | A C++20 program that calls a DLL written in bob |
   | bob program, bob library | A project built by bobc |

3. Pick where to put it. The project gets its own folder there.
4. The console app and the two library templates can include a GoogleTest project. It is downloaded on the first configure.

## Build and run

1. On the Build toolbar, choose a **preset** (such as Debug) and a **target** (your program).
2. Press **Ctrl+Shift+B** to build. The first build configures CMake too.
3. If there are errors, they are listed in **Problems**. Click one to go to it.
4. Press **Ctrl+F5** to run, or **F5** to run in the debugger. Both build first.

Without the debugger, what the program prints appears in the Output panel's **Program** tab.

## The window

| Area | What is there |
|---|---|
| Left | The Explorer: files, symbols, targets |
| Middle | Your files, in tabs |
| Bottom | Build, Problems, Output, References and Debug |
| Top | Menus and toolbars. Questions from Claude or another tool appear in a bar here |
| Bottom line | Status: what is running, the git branch, messages |

- Open any panel from the **View** menu.
- **Ctrl+B** hides or shows the left area, **Ctrl+J** the bottom one.
- **View > Reset Layout** puts everything back.

Panels, open tabs and the chosen preset are remembered per folder, in a `.codetools` folder inside the project. You may want to add it to
`.gitignore`, unless you want to share the scripts in it.
