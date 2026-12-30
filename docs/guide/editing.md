# Editing and finding your way

## As you type

- **Completion** opens by itself; Ctrl+Space opens it anywhere. Up and Down choose, Enter or Tab accepts, Esc closes.
- **Parameter help** appears inside a call's parentheses. Up and Down show other overloads.
- **Errors and warnings** are underlined shortly after you stop typing. Rest the pointer on one to read it.
- **Hover** over a name to see its type and comment.
- **Inactive code**, skipped by `#if`, is faded, with a note saying what it depends on.

When a problem has a known fix, a light bulb appears in the margin. Click it or press **Ctrl+.**

| Do this | Keys |
|---|---|
| Comment or uncomment the lines | Ctrl+/ |
| Format the file | Shift+Alt+F |
| Format the selection | Ctrl+K, then Ctrl+F |
| Switch between header and source | Alt+O |

Formatting follows the project's `.clang-format`. Without one nothing happens, unless you choose a fallback style in Options. **Format on
save** is also there, off by default.

## Go to

| To get to | Keys |
|---|---|
| A file, by part of its name | Ctrl+P |
| A symbol in this file | Ctrl+Shift+O |
| A symbol anywhere in the project | Ctrl+T |
| Where a name is defined | F12, or Ctrl+click |
| A line | Ctrl+G; `120` or `120:8` |
| A command | Ctrl+Shift+P |

You don't have to type names in full: `docctl` finds `DocumentsController`.

## Find and replace in a file

Ctrl+F finds and Ctrl+H replaces. The search starts with the selection or the word at the caret.

- Enter goes to the next match, Shift+Enter to the previous one.
- **Alt+Enter** puts a cursor on every match, so you can edit them all at once.
- Chips limit the search to code, comments or strings, or to the current function.

## Find in all files

Press **Ctrl+Shift+F**. Unsaved changes are searched too, and results appear in the References panel. **F8** and **Shift+F8** step through them.

- Buttons switch on match case, whole word and regular expressions.
- The files box limits where to look: `*.h; *.cpp; !tests/**`.
- To replace, fill in the replacement. **Enter** replaces everywhere; **Shift+Enter** lists the changes first.

A search stops at 10,000 matches, or 2,000 in one file. Files over 16 MB are skipped; you can change that in Options.

## Find every use, and rename

**Shift+F12** lists all uses of the name at the caret. If some files could not be searched, the list says so.

**F2** renames it everywhere in the project:

1. Type the new name.
2. Press **Enter** to rename, or **Shift+Enter** to see the changes first.
3. Look at the result. Nothing is saved yet, and new errors are listed.
4. Save with **Ctrl+Shift+S**, or take it all back with **Edit > Undo Last Class Edit**.

That command undoes any change that touches several files: renames, replacements, class edits and scripts.

## Large files

Files over 8 MB open without error checking, and files over 64 MB without colors. A line above the text tells you and lets you turn it back on
for that file. Both limits are in Options.

## What works in which language

| | C++ | bob | CMake, Python |
|---|---|---|---|
| Colors | Yes | Yes | Yes |
| Errors as you type | Yes | Yes | No |
| Completion, hover, go to definition | Yes | Yes | No |
| Find uses, rename | Yes | Yes | No |
| Format | Yes | No | No |

Other files open as plain text.
