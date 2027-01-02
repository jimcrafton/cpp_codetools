# Shortcuts and settings

## Shortcuts

**Files and window**

| Command | Keys |
|---|---|
| Command palette | Ctrl+Shift+P |
| New file | Ctrl+N |
| Open file, open folder | Ctrl+O, Ctrl+Alt+O |
| Save, save all | Ctrl+S, Ctrl+Shift+S |
| Close tab | Ctrl+W |
| Left area, bottom area | Ctrl+B, Ctrl+J |
| Exit | Alt+F4 |

**Editing**

| Command | Keys |
|---|---|
| Undo, redo | Ctrl+Z, Ctrl+Y |
| Complete | Ctrl+Space |
| Quick fix | Ctrl+. |
| Comment lines | Ctrl+/ |
| Format document, selection | Shift+Alt+F; Ctrl+K Ctrl+F |
| Rename | F2 |

**Finding**

| Command | Keys |
|---|---|
| Find, replace | Ctrl+F, Ctrl+H |
| Find in files | Ctrl+Shift+F |
| Go to file | Ctrl+P |
| Go to symbol in file, in workspace | Ctrl+Shift+O, Ctrl+T |
| Go to line | Ctrl+G |
| Go to definition | F12, Ctrl+click |
| Find all references | Shift+F12 |
| Next, previous reference | F8, Shift+F8 |
| Switch header and source | Alt+O |

**Build and debug**

| Command | Keys |
|---|---|
| Build | Ctrl+Shift+B |
| Start or continue | F5 |
| Start without debugging | Ctrl+F5 |
| Stop, restart | Shift+F5, Ctrl+Shift+F5 |
| Step over, into, out | F10, F11, Shift+F11 |
| Toggle breakpoint | F9 |
| Enable or disable breakpoint | Ctrl+F9 |
| CPU and memory of the program | View > Performance (no key) |
| Record where it spends its time | Alt+F2; Shift+Alt+F2 stops |

**Git**

| Command | Keys |
|---|---|
| Next, previous change in the file | Alt+F5, Shift+Alt+F5 |
| Next, previous change in a diff, or conflict | F7, Shift+F7 |

**Profiles**

| Command | Keys |
|---|---|
| All of the time again | Escape |
| Flame graph: caller, hottest call, neighbors | Up, Down, Left and Right |
| Flame graph: zoom in, back, all the way out | Space, Backspace, Home |
| Open the source | Enter |

In the Terminal, Ctrl with a letter goes to the shell instead. Keys for [class diagrams](explorer-and-diagrams.md#class-diagrams) and
[the Designer](designer.md) are on their own pages.

## Settings

**Tools > Options...** has them all. They are stored in `%APPDATA%\codetools++\settings.json5`, which you can also edit by hand. codetools notices when you save it.
Only what you changed needs to be there:

```json5
{
  editor: { wordWrap: true, formatOnSave: true },
  mcp: { policy: "read-only" },
}
```

| Key | Default | What it does |
|---|---|---|
| `editor.wordWrap` | `false` | Wraps long lines |
| `editor.semanticHighlighting` | `true` | Colors names by what they are |
| `editor.inactiveNotes` | `true` | Says what skipped code depends on |
| `editor.fadeInactive`, `editor.fadeStrength` | `true`, `70` | Fades skipped code, by this percentage |
| `editor.highlightDelayMs` | `50` | Wait before coloring, in ms |
| `editor.diagnosticsDelayMs` | `600` | Wait before checking for errors, in ms |
| `editor.completionUnits` | `2` | Files kept ready for completion, 1 to 8. More uses more memory |
| `editor.formatOnSave` | `false` | Formats when you save |
| `editor.formatFallbackStyle` | `"none"` | Style for projects without a `.clang-format` |
| `editor.gitBlame` | `true` | Shows who last changed the line |
| `editor.largeFileAnalysisMB` | `8` | No error checking above this size |
| `editor.largeFileColorsMB` | `64` | No colors above this size |
| `editor.peekTabWidth`, `editor.minimapWidth` | `4`, `28` | Tab width in peeks; width of the overview strip |
| `search.maxFileMB` | `16` | Find in Files skips larger files; 0 for no limit |
| `git.diffLayout` | `"unified"` | Or `"side by side"` |
| `git.mergeLayout` | `"below"` | Where the result is: that, or `"in the middle"` |
| `git.historyShows` | `"branches and merges"` | Or `"every commit"` |
| `explorer.defaultView` | `"Symbols"` | The view the Explorer starts with |
| `build.toolFolders`, `build.includeFolders`, `build.libraryFolders`, `build.namedFolders` | Empty | Extra folders for builds |
| `build.winstaller` | Empty | Path to `winstaller.exe` |
| `bob.root`, `bob.qemu`, `bob.ovmf` | Empty | Where bob, QEMU and its firmware are |
| `bob.analysis` | `"in process"` | Or a separate process |
| `bob.analysisTimeLimit` | `30` | Seconds before a bob check is given up |
| `debug.breakOnBobTraps`, `debug.breakOnBobContracts` | `true` | Stops the debugger there |
| `debug.showExternalCode` | `false` | Shows library functions in the call stack |
| `performance.openAtStart` | `false` | Shows the Performance panel when a program starts |
| `performance.countObjects` | `false` | Counts threads, handles, GDI and USER objects there. From the next start |
| `performance.markOutput` | Empty | A regular expression: output lines that match get a mark there. From the next start |
| `performance.readingsPerSecond` | `4` | How often the Performance panel measures, 1 to 10. From the next start |
| `performance.longestProfileMinutes` | `5` | Debug > Profile stops recording after this, 1 to 60 |
| `performance.profileSamplesPerSecond` | `1000` | How often Debug > Profile looks at a busy thread: `250`, `500` or `1000` |
| `performance.heatInEditors` | `true` | While a profile is open, shows in the margin what lines and loops cost |
| `remote.copies` | Empty | Where copies of folders on hosts go. Empty: `%LOCALAPPDATA%\codetools\hosts` |
| `remote.coreDumps` | `false` | A program run on a host without the debugger may leave a core dump when it crashes |
| `remote.programsInTerminal` | `true` | A program on a host runs in the Terminal panel, where you can type to it. `false`: its output goes to Output or the Debug console |
| `remote.toolFolders` | Empty | Where a host has its tools, such as `Mac = /opt/homebrew/bin:/usr/local/bin; Dev box = /opt/cmake-4/bin`. Looked in before the PATH of your login shell there. From the next connection |
| `terminal.profiles` | The three shells | `Name = command line`, separated by `;` |
| `mcp.policy` | `"standard"` | Or `"read-only"`, `"full"` |
| `claude.maxTurns` | `40` | Steps Claude may take for one prompt |
| `claude.models` | `"opus, sonnet, haiku"` | The models offered |
| `claude.alwaysAllow` | Empty | What Claude may do without a card |

Sizes in the Designer are under `designer`. Fonts and colors are easiest to change in Options; the file format is in
[fonts-and-colors.md](../fonts-and-colors.md).

If the file has a mistake, codetools says so in Output, keeps the settings it had and doesn't touch your file.

## Where things are kept

| What | Where |
|---|---|
| Settings, your own project templates | `%APPDATA%\codetools++\` |
| Recent folders, window position, what you always allow | `%LOCALAPPDATA%\codetools\` |
| The project's symbol cache; safe to delete | `%LOCALAPPDATA%\codetools++\index\` |
| Open tabs, launch settings, scripts of one project | `.codetools\` in the project |

### Your own project templates

Put a folder in `%APPDATA%\codetools++\templates\` with the files of the project and a `template.json5` that gives its `name` and `description`. In files and
file names, `{{name}}` becomes the project's name. The templates that ship with codetools, in `Resources\templates` beside `codetools.exe`, are good
examples.
