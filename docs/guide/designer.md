# The Designer

The Designer edits `.newui` files, which describe the windows and panels of programs made with newui. Open one and it appears as it will look.
To start a program with a window, use the **newui app** template in **File > New Project...**

| Part | Use |
|---|---|
| Toolbox | Drag a control from here onto the canvas |
| Canvas | Select, move and resize |
| Outline | The controls as a tree; good for selecting one behind another |
| Properties | Everything you can set on the selected control, and its events |

The toolbar aligns controls, spaces them evenly, makes them the same size, and changes which is in front. **Design** and **Source** switch between
the picture and the text.

| Do this | Keys |
|---|---|
| Copy, cut, paste, duplicate | Ctrl+C, Ctrl+X, Ctrl+V, Ctrl+D |
| Undo, redo | Ctrl+Z, Ctrl+Y |
| Delete | Delete |
| Bring forward, send back | Ctrl+PgUp, Ctrl+PgDn |
| Bring to the front, send to the back | Ctrl+Shift+PgUp, Ctrl+Shift+PgDn |

## Make a button do something

1. If the window has no controller class yet, use **Create Controller**. It writes the class for you.
2. Select the button and find the event in Properties.
3. Choose a method of the controller, or have a new one written.
4. Write what it should do in the C++ file.

The C++ changes are ordinary edits in the editor. Save them with **Ctrl+Shift+S**.
