# Explorer, classes and diagrams

The Explorer (**View > Explorer**) shows the project in four ways.

| View | Shows |
|---|---|
| Files | The folders and files |
| Symbols | Namespaces, classes and their members, from the code |
| Products | What the project builds: programs and libraries, with their sources and links |
| Analysis | Which includes, macros and templates cost you build time |

The filter box narrows any of them. Choose the view to start with in Options.

## Add files and targets

- **A file:** **File > New File...** (Ctrl+N), or right-click a folder in Files. It can make a plain file, or a header and source pair, and add
  them to a target.
- **A target, source or link:** in Products, use the **+** on a row. codetools edits your `CMakeLists.txt`. If the
  new item doesn't show, choose **Build > Configure**.

codetools changes only the lines it must. If it can't do it safely, for example when the sources come from `file(GLOB)`, it tells you why and
leaves the file alone.

## Browse and change classes

In Symbols, buttons limit the tree to classes, add non-public or inherited members, or follow the caret. Double-click a row to go to the code.

Right-click a class or member to change it:

- Add a field or method
- Rename, or change a type or a signature
- Make it public, protected or private; make it `const`, `static` or `virtual`
- Override a base class's method
- Change how a member is held: by value, `unique_ptr`, shared, or a plain pointer

The change is made in the header and source at once, without a question. If it breaks something, you see the errors, and
**Edit > Undo Last Class Edit** takes it back. Nothing is saved until you save.

## Class diagrams

A diagram is a picture of your classes that stays true to the code. Editing it edits the code.

1. Choose **File > New > Class Diagram**.
2. Drag classes in from Symbols, or press **N** to add one by name.
3. Drag the boxes where you want them. Lines for inheritance and ownership are drawn from the code.

| Key | Does |
|---|---|
| N | Adds a class to the diagram |
| Enter | Opens the code |
| F2 | Renames |
| Delete | Deletes the selected member **from the code** |
| Alt+Up, Alt+Down | Changes a member's access |
| Alt+Shift+Up, Alt+Shift+Down | Changes the order of members |
| Arrows | Move |
| Ctrl+Z | Undoes the last class edit |

The `.ctdiagram` file holds only which classes are shown and where, so it is small and suits git.

## Find what slows your build

The Analysis view has three parts:

- **Includes:** headers by how many files a change to each one rebuilds, and includes that look unnecessary.
- **Macros:** where macros are defined and used, in this file or the folder.
- **Templates:** which templates are instantiated, and what they cost.

An include listed as removable is a suggestion. Build after taking one out.
