#pragma once

// Drives a newui app from outside: real input through SendInput, and questions answered over the
// app's automation pipe (newui's Automation; protocol in 3rdparty/newui/automation.md). Win32 only,
// no newui dependency - the protocol is the only coupling.

#include <chrono>
#include <string>
#include <vector>

#include <windows.h>

namespace guitest {

// One reply line from the app. The replies are flat objects the app writes itself, so fields are
// read by key rather than through a JSON parser.
struct TreeRowInfo {
    std::string text;
    int depth = 0;
    bool expanded = false;
    bool hasChildren = false;
    bool selected = false;
    double x = 0, y = 0, w = 0, h = 0;   // screen pixels
};

// One thing a custom-painted view draws (View::automationItems): a diagram box, band, row or edge.
struct DrawnItem {
    std::string kind;
    std::string text;
    std::string detail;
    std::string parent;
    bool selected = false;
    bool folded = false;
    bool muted = false;
    double x = 0, y = 0, w = 0, h = 0;   // screen pixels
    POINT center() const { return POINT{ static_cast<LONG>(x + w / 2), static_cast<LONG>(y + h / 2) }; }
};

class Reply {
public:
    explicit Reply(std::string line) : line_(std::move(line)) {}

    bool ok() const;
    std::string error() const;
    std::string text(const std::string& key) const;
    double number(const std::string& key, double fallback = 0.0) const;
    bool flag(const std::string& key) const;
    // For a tree reply: each row's text, top to bottom.
    std::vector<std::string> rowTexts() const;
    // The objects of an array field, each as a Reply of its own (fields read the same way).
    std::vector<Reply> objects(const std::string& key) const;
    // For a tree reply: each row with its depth, state and screen rect.
    std::vector<TreeRowInfo> rows() const;
    const std::string& raw() const { return line_; }

private:
    // The JSON string starting at line_[at] (a quote), unescaped to UTF-8; empty if there is none
    std::string stringAt(size_t at) const;

    // The text after "key": in the line, or npos
    size_t valueStart(const std::string& key) const;

    std::string line_;
};

struct ScreenRect {
    double x = 0, y = 0, w = 0, h = 0;
    bool visible = false;
    bool enabled = true;   // false: a disabled control
    POINT center() const { return POINT{ static_cast<LONG>(x + w / 2), static_cast<LONG>(y + h / 2) }; }
};

struct MenuEntry {
    std::string text;            // mnemonic marker and shortcut text removed
    bool separator = false;
    bool enabled = true;
    bool checked = false;
    bool hasSubmenu = false;
    ScreenRect box;
};

class App {
public:
    static constexpr std::chrono::milliseconds kConnectTimeout{ 20000 };
    static constexpr std::chrono::milliseconds kReplyTimeout{ 30000 };   // how long one request may go unanswered

    // SendInput shares the real mouse and keyboard, so the driver stays out of the way of a person
    // using the machine: before injecting input it waits until nobody has touched the mouse or
    // keyboard for kQuietPeriod (up to kQuietTimeout, then throws), and while it injects, any input
    // that is not its own stops the test with an error (a held mouse button is released first).
    // Turn off only for an unattended session (a VM or a build machine).
    static constexpr std::chrono::milliseconds kQuietPeriod{ 1500 };
    static constexpr std::chrono::milliseconds kQuietTimeout{ 30000 };
    static inline bool userInputGuard = true;

    // Starts exe with args plus --automation <random pipe>, and connects. Throws std::runtime_error
    // when it can't (the message says why). The process dies with the App (job object), even if
    // the test crashes.
    App(const std::string& exe, const std::vector<std::string>& args = {});

    // A Visual Studio Experimental instance running a NativeEditControls.dll built with CPPTOOLS_VS_AUTOMATION.
    // The driver puts a random pipe name into the CodeTools.automation.pipe option of that instance's
    // settings.json (restored on destruction), starts devenv.exe /rootsuffix <rootSuffix> with `openPath` (a
    // folder or solution; may be empty) and connects once the DLL is listening. The explorer pane is exposed
    // as soon as it exists. Throws if VS or the pipe does not come up; the instance dies with the App.
    struct VisualStudio {
        std::string devenv = "C:/Program Files/Microsoft Visual Studio/18/Community/Common7/IDE/devenv.exe";
        std::string hiveFolder;                  // under %LOCALAPPDATA%/Microsoft/VisualStudio, e.g. 18.0_926deec6Exp; empty = the newest 18.0_*Exp with a settings.json
        std::string rootSuffix;                  // devenv /rootsuffix value; empty = what follows the instance id in hiveFolder (Exp)
        std::string openPath;
    };
    explicit App(const VisualStudio& vs);
    ~App();
    App(const App&) = delete;
    App& operator=(const App&) = delete;

    // One request line; the reply. Throws if the pipe is gone.
    Reply ask(const std::string& requestJson);

    // Blocks until the app has nothing pending (use instead of sleeping after input).
    void waitIdle();

    // Where a named view is, in screen pixels. Throws if there is no such view.
    ScreenRect find(const std::string& name);
    std::string textOf(const std::string& name);
    std::string focusedName();

    // Whether the app has a newui popup (a topmost layered WS_POPUP window; native menus don't count) on
    // screen, and whether the OS foreground window is that popup / the app's main window.
    bool popupOpen() const;
    bool popupIsForeground() const;
    bool mainWindowIsForeground() const;

    // The color actually on screen just inside a named view's top-left corner, as 0xRRGGBB. Real pixels, so only
    // meaningful while nothing covers the window.
    unsigned colorOf(const std::string& name);

    // A ScrollView's bars (see scrollInfo in newui's automation.md): vValue/vMax/vPage and the
    // thumb's screen rect vx/vy/vw/vh, same with an h prefix. Throws if it isn't a ScrollView.
    Reply scrollInfo(const std::string& name);

    // One segment of a SegmentedControl: count, selected, label and the segment's screen rect x/y/w/h.
    Reply segment(const std::string& name, int index);
    void clickSegment(const std::string& name, int index);

    // One reflected property of a view, as the app reports it (JSON literal text: numbers as-is,
    // strings in quotes); see `describe`/`get` in newui's automation.md.
    std::string property(const std::string& name, const std::string& property);

    // Menus: opens a menu bar's top-level menu by clicking its button and returns the dropdown's items. The dropdown
    // is a native modal menu, so nothing else can be asked while it is open except popupMenu (and this).
    std::vector<MenuEntry> openMenu(const std::string& bar, const std::string& menu);
    // Opens the menu and clicks the item with that text; throws if it is missing or disabled.
    void chooseMenuItem(const std::string& bar, const std::string& menu, const std::string& item);
    // Opens the menu, then the submenu of its item `item`, and returns the submenu's items.
    std::vector<MenuEntry> openSubmenu(const std::string& bar, const std::string& menu, const std::string& item);
    // The same, then clicks `entry` in it; throws if it is missing or disabled.
    void chooseSubmenuItem(const std::string& bar, const std::string& menu, const std::string& item, const std::string& entry);
    // Closes an open menu (and, with levels = 2, the submenu open in it) with Escape.
    void closeMenu(int levels = 1);

    // A text editor's caret: line and column (1-based) and offset.
    Reply caret(const std::string& name);
    // Where character `offset` of a text editor is on screen: x, y (top of its line) and h.
    POINT textPoint(const std::string& name, std::size_t offset);
    // A TextControl's styled ranges (objects("ranges"): start, length, style) and folds (objects("folds"): start, length,
    // collapsed).
    Reply textStyles(const std::string& name);

    // A TreeView's visible rows: count, and rows (see Reply::rowTexts) - the first `limit`.
    Reply tree(const std::string& name, int limit = 50);

    // What a custom-painted view draws (the "items" request), in drawing order.
    std::vector<DrawnItem> items(const std::string& name);

    // The first visible tree row whose text contains `text` (throws if none); clicking it clicks
    // its middle, double-clicking opens/toggles it like a user would.
    TreeRowInfo findRow(const std::string& tree, const std::string& text, int limit = 200);
    void clickRow(const std::string& tree, const std::string& text);
    void doubleClickRow(const std::string& tree, const std::string& text);
    // Opens or closes the row by clicking its toggle triangle, at the row's depth indent.
    void toggleRow(const std::string& tree, const std::string& text);

    // A TableView's rows: rowCount, columnCount, activeRow (-1: none) and rows, the first `limit`, each with its
    // cells' text (tab-joined in "text") and screen rect.
    Reply table(const std::string& name, int limit = 50);
    // Clicks the middle of the first row whose text contains `text`, wheeling it into view first (throws if none).
    void clickTableRow(const std::string& table, const std::string& text);
    static constexpr int kMaxRowScrolls = 100;
    static constexpr int kHoverInset = 3;   // pixels into the character hoverText() points at

    // Input. Each brings the app's window to the front first and throws if something else covers the
    // target point; each ends with waitIdle().
    void click(const std::string& name);
    void doubleClick(const std::string& name);
    // toFront=false inside an open menu (taking the foreground would close it); settle=false when the click opens
    // a modal loop that idle cannot answer in.
    void clickAt(POINT screen, bool toFront = true, bool settle = true);
    // Right-clicks at `screen`, waits for the context menu and clicks `item` (its text without '&').
    void chooseContextMenuItem(POINT screen, const std::string& item);
    // Right-clicks at `screen`, opens the submenu `item` and clicks `entry` in it.
    void chooseContextSubmenuItem(POINT screen, const std::string& item, const std::string& entry);
    // Clicks the view `name` (a button that pops up a menu) and returns the menu's items; the menu stays open for
    // choosePopupItem() or closeMenu().
    std::vector<MenuEntry> openPopupBy(const std::string& name);
    // The same for a menu a key opens (Ctrl+. in an editor): presses it without waiting for idle, then reads the menu.
    std::vector<MenuEntry> openPopupByKey(WORD virtualKey, bool ctrl = false, bool shift = false);
    // Clicks `item` (its text without '&') in the open popup menu; throws if it is missing or disabled. Pass
    // waitForIdle false when the item may raise a native message box: idle is never answered while one is up.
    void choosePopupItem(const std::string& item, bool waitForIdle = true);
    void doubleClickAt(POINT screen);                          // both clicks in one batch, so they are a real double-click
    void modifiedClickAt(POINT screen, bool ctrl, bool shift, bool alt);   // a click with the modifiers held, in one batch
    void type(const std::wstring& text);
    void key(WORD virtualKey, bool ctrl = false, bool shift = false, bool alt = false);
    // key() without the wait for idle at the end: for a key that opens a message box, or closes the app.
    void pressKey(WORD virtualKey, bool ctrl = false, bool shift = false, bool alt = false);
    // Rests the pointer on character `offset` of a text editor (no click).
    void hoverAt(POINT screen);   // moves the pointer there
    void hoverText(const std::string& name, std::size_t offset);
    // The text of the native message box the app is showing; "" when none is. Its buttons answer to their letters (key('Y')).
    std::string messageBoxText() const;
    // The IDE under test, to find what it started.
    unsigned long processId() const { return pid_; }
    // Asks the main window to close, as its X does, without waiting: for an app that asks something first.
    void requestClose();
    // Asks the app what Windows asks before a shutdown or sign-out (WM_QUERYENDSESSION, to its main window only; nothing
    // is shut down). True when it agrees; else `reason` is what it gave Windows to show.
    bool agreesToShutdown(std::wstring& reason) const;
    // Tells it the shutdown was cancelled.
    void cancelShutdown() const;
    // The text of the tooltip the app is showing; "" when none is.
    std::string tooltipText() const;
    // Holds the key down for `repeats` key-down events (the first is the press, the rest auto-repeats), then
    // releases it. The events go out intervalMs apart, like a keyboard's auto-repeat; intervalMs <= 0 sends
    // them in one batch, which Windows folds into a single message with a repeat count.
    void holdKey(WORD virtualKey, int repeats, int intervalMs = 40);
    void wheel(const std::string& name, int notches);          // positive = up
    // shift: Shift held for the drop (pressed before the button goes up, released after).
    // settle=false when the drop opens a modal loop (a menu) that idle cannot answer in.
    void drag(POINT from, POINT to, bool shift = false, bool settle = true);
    void drag(const std::string& name, int dx, int dy);        // from the view's center
    // A drag that starts an OLE drag-and-drop (its own modal loop, which `idle` can't answer in): paced with sleeps.
    void dragAndDrop(POINT from, POINT to, bool shift = false);

    bool running() const;
    unsigned long exitCode() const;   // STILL_ACTIVE (259) while it runs
    // What the app's process holds now: private and working-set bytes, kernel handles, USER and GDI objects.
    struct ProcessUse {
        std::size_t privateBytes = 0;
        std::size_t workingSet = 0;
        unsigned long handles = 0;
        unsigned long userObjects = 0;
        unsigned long gdiObjects = 0;
    };
    ProcessUse processUse() const;
    // Asks the app's main window to close, as its X does, and waits for the process to end. False if it is still running
    // after the timeout. Nothing else can be asked afterwards.
    bool closeWindow(std::chrono::milliseconds timeout = std::chrono::seconds(20));

    // The app's main window as the OS sees it: its DPI, its outer rect in screen pixels, and moving it so its
    // top-left corner lands at the given screen point (size unchanged; Windows may resize it on a DPI change).
    unsigned windowDpi() const;
    RECT windowRect() const;
    void moveWindowTo(POINT topLeft);
    // Puts the window at its monitor's work area's top-left at width x height pixels, smaller if the work area is.
    void resizeWindow(int width, int height);
    // Drags the window by its title bar with the real mouse, so Windows runs its own move loop and DPI change.
    void dragWindowBy(int dx, int dy);
    // The same with its bottom right corner: Windows' own resize loop.
    void dragCornerBy(int dx, int dy);

private:
    void dragFrame(POINT from, int dx, int dy);
    void waitForQuietUser();       // start of every input operation; sets the baseline
    void requireNoInterruption();  // during one: throws if someone else used the mouse/keyboard
    static DWORD lastInputTick();
    void bringToFront();
    void requireVisibleAt(POINT screen);
    void moveTo(POINT screen);
    void send(INPUT* inputs, UINT count);
    HWND mainWindow() const;

    HANDLE process_ = nullptr;
    HANDLE job_ = nullptr;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    DWORD pid_ = 0;
    DWORD ownInput_ = 0;          // GetLastInputInfo time right after our last injection (or the baseline)
    bool haveOwnInput_ = false;
    std::string settingsPath_;       // VS case: the settings.json we edited
    std::string settingsOriginal_;   // ...and its original text, put back by the destructor
    bool settingsEdited_ = false;

    std::vector<MenuEntry> popupEntries();   // of the top popup menu; empty when none is open
    void launch(const std::string& commandLine, const std::string& pipeName, std::chrono::milliseconds timeout);
};

}
