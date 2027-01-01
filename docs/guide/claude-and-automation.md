# Claude, the terminal and scripts

## The Claude panel

Open it with **View > Claude** and type what you want. Claude can read and edit your files, build, debug and run commands, all inside the IDE where
you can see it.

It uses your Claude Code login. Sign in with Claude Code once before the first use.

- **Enter** sends, **Shift+Enter** starts a new line, **Stop** interrupts.
- Type **@** to point at a file or symbol.
- Chips above the box show what is sent along, such as the open file or the selection. Remove what you don't want to send.
- The **Claude** menu has shortcuts: ask about or fix the selection, fix build errors, ask why the program stopped.

### You stay in control

Claude's edits appear in the editor as it makes them, like your own typing. They are unsaved until you or Claude saves, and a build saves all files first.
**Undo this turn** takes back the edits it made in that turn.

For actions such as building or debugging, a card asks first:

| Answer | Means |
|---|---|
| Allow once | This time only |
| Allow for this conversation | Until you start a new one |
| Always allow | From now on; you can take it back in Options |
| Deny | No |

Running a shell command, running a script, committing and creating a project are asked about in the bar at the top of the window. Claude has no
tool to fetch, pull, push or switch branches; it could only do so with a shell command, which you would be asked about.

### Usage

**View > Claude Usage** shows how much of your plan's limits you have used and how full the conversation is. At a limit Claude stops; codetools never
goes on with paid usage. A new conversation (**Claude > New Conversation**) uses less than a long one. Earlier conversations are kept
per folder.

## The terminal

**View > Terminal** opens a shell in the project folder: PowerShell, Command Prompt, or Developer PowerShell, which has the compiler on its path. Add your
own under **Options > Terminal**, as `Name = command line`.

| Do this | Keys |
|---|---|
| Copy | Ctrl+C with text selected, or Ctrl+Shift+C |
| Paste | Ctrl+V |
| Find | Ctrl+Shift+F |
| Scroll | Shift+PgUp, Shift+PgDn |
| Next or previous tab | Ctrl+PgDn, Ctrl+PgUp |

Click a file name with a line number, as compilers print it, to open it. Commands Claude runs have a tab of their own.

## Python scripts

**View > Python Console** runs Python that can drive the IDE. Nothing needs to be installed.

```python
import codetools

state = codetools.build()
for p in codetools.problems():
    print(p.file, p.line, p.message)
```

To keep a script, save it in `.codetools\scripts\` in the project. It is then listed under **Tools > Scripts**. **Run Active File** runs the one you are
editing.

A script can do anything you can, except use a remote host, and it isn't asked about. Read a script from someone else before you run it. codetools never starts one just because
you opened a folder.

Everything a script can call is in [the `codetools` module](../py-codetools-module.md).

## Other tools, through MCP

Any MCP client on your computer can use the IDE. Register this program, installed beside `codetools.exe`, as a stdio server:

```json
{
  "mcpServers": {
    "codetools": { "command": "C:\\path\\to\\codetools_mcp.exe" }
  }
}
```

It connects to the running IDE, or starts it. Only programs running as you can connect.

Choose how much clients may do under **Options > Claude > MCP Server**:

| Policy | Allows |
|---|---|
| Read-only | Looking: files, problems, symbols, git status, CPU profiles |
| Standard (default) | Also editing, building, debugging, recording CPU profiles, and commands marked safe |
| Full | Also every other command, except the few that only you can run |

At every level, codetools asks you before a client runs a script or a shell command, commits, creates a project, or changes files outside the open folder.
The one exception is an exact shell command you chose to always allow.

Every call is listed in Output. To start codetools without this server, use `codetools.exe --no-mcp`; the Claude panel needs it and won't work then.
