# Git

codetools runs your own `git.exe`, so your name, sign-in, hooks and settings are the ones you already have.

## See what changed

- **Bars in the margin** mark added, changed and deleted lines. Click one, or choose **Git > Show Change at Caret**, to see the old text.
- **Alt+F5** and **Shift+Alt+F5** jump between changes.
- **At the end of the caret's line** you see who last changed it, and when. Options can turn this off.
- **Git > Changes in This File** opens a comparison, in one column or side by side. **F7** and **Shift+F7** move between changes there.

## Commit

1. Open **View > Changes**, or choose **Git > Commit...**
2. Select a file to see what changed in it.
3. **Stage** the files you want, or **Stage All**. To commit only part of a file, stage single changes in the comparison.
4. Write a message, or click **Write with Claude** for a draft.
5. Click **Commit Staged**. With nothing staged, **Commit All** takes everything.

Tick **Amend last commit** to correct the last one. **Discard...** throws your changes to a file away.

Git works with saved files. Save first (Ctrl+Shift+S).

## Share and branch

**Fetch**, **Pull** and **Push** are in the Git menu, as are **Switch Branch...**, **Create Branch...** and **Delete Branch...** If git needs a
password, codetools asks for it. **Stop the Running Command** ends one that hangs.

**Git > Repository** shows branches, tags, stashes, remotes and worktrees in one place. **Git > SSH Keys...** helps you set up a key.

## History

**Git > History** shows the commits of the project, and **History of This File** those of one file. Select a commit to see what it changed.

## Resolve conflicts

When a merge conflicts, the files are listed under **Conflicts** in Changes.

- **In the editor:** each conflict has **Keep Mine**, **Keep Theirs** and **Keep Both**. F7 goes to the next one.
- **In the merge editor** (**Git > Merge Conflict > Open Merge Editor**): see both sides and the result together. Take whole sides or single
  lines, or type in the result. You can save halfway and come back.

When no conflicts are left, stage the file and commit. **Give Up the Merge...** goes back to where you were before it.

## A folder on a host

In a folder opened with **File > Open Folder on Host...**, git runs on the host while you are connected, and everything above works the same.

- It uses the host's git (2.26 or newer), with the name, email, sign-ins, hooks and SSH keys set up there. Yours on this computer aren't sent.
- What git or ssh asks there, such as a password or a key's passphrase, you answer here. The dialog's title names the host.
- Before git does something, your saves are sent. If a file was changed on both sides, merge it first (**Tools > Merge Changes on Host...**).
- Commits and branches made in a terminal on the host show up by themselves.
- Open the repository's top folder: in a folder below it, git isn't used.
- **Git > SSH Keys...** is for keys on this computer. Make one for the host in a terminal there. A worktree is another folder on the host: open it from
  the File menu.
- Claude and scripts can't use git there.

## Projects from other people

A repository can carry settings that name programs for git to run. For the things codetools does by itself, such as showing changes, it doesn't
run them. If you know the project and need them, choose **Git > Trust This Folder's Git Settings**.
