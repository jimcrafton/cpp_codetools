// A plain newui::Application/newui::Frame app with a File menu (Open Folder..., Open C++, Open
// Designer, Save, Close Tab) that loads and saves through real NativeEditors
// (CppEditor or DesignerEditor - whichever the menu item names), hosted in document tabs to the
// right of a directory tree pane (a stand-in for what a real IDE's Solution Explorer would show -
// testharness has no VS host providing that, but knowing what directory/project is being worked
// on is still useful here).
//
// Any number of documents can be open at once, one tab each (DocumentTabs). Each tab's editor has a
// RootView of its own in a child window, like VS hosts them - see DocumentTabs.h for why they
// don't share the frame's root. Open/Save call load()/save() directly on the NativeEditor, never
// NativeEditManager's HWND-keyed wrapper methods (loadFileForEditor/saveFileForEditor/
// closeEditor), which assume a run loop this harness never starts.

#include "newui/newui.h"
#include "newui/application.h"
#include "newui/dialogs.h"
#include "newui/frame.h"
#include "newui/layout.h"
#include "newui/menus.h"
#include "newui/rootview.h"
#include "newui/splitter.h"
#include "newui/subview.h"
#include "newui/uicolormanager.h"
#include "newui/utils.h"

#include "../CppEditor.h"
#include "../DebugController.h"
#include "../DebugDialogs.h"
#include "../DesignerEditor.h"
#include "../DocumentTabs.h"
#include "../NativeEditor.h"
#include "../ProjectExplorer.h"
#include "../ThemeEvents.h"

#ifdef CPPTOOLS_GUI_AUTOMATION
#include <newui/automation.h>
#endif
#include "../TextEncoding.h"

#include <algorithm>
#include <commdlg.h>
#include <cstdio>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

// Defined in the reflectgen-generated .cpp (compiled into the `newui` target, global namespace) -
// self-guarding at the source, so calling it here is harmless even though NativeEditManager's own
// constructor also calls it (NativeEditor.cpp) once an editor is actually opened. Every real newui
// example app calls this once at startup; testharness never needed to before because everything it
// built (Toolbox/DocumentOutline/PropertiesGrid) only ever painted after "Open C++"/"Open Designer"
// had already constructed a NativeEditManager first - the project explorer's tree is the first thing here
// that can paint (a plain newui::TreeController's own createItem(), which instantiates "TreeItem" via
// reflection) before any editor is ever opened, so it needs this registered unconditionally too.
extern void registerReflectionData();

using namespace CodeToolsVsix;

namespace
{
    // Starting width of the project explorer's pane; the divider is a real, user-draggable newui::Splitter.
    constexpr float kExplorerPaneWidth = 340.0f;
    constexpr float kDividerThickness = 4.0f;
    constexpr float kDebugPanelHeight = 220.0f;

    // Returns an empty string if the user cancels.
    std::wstring showFileDialog(HWND hwndOwner, bool forSave)
    {
        wchar_t path[MAX_PATH] = L"";

        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwndOwner;
        ofn.lpstrFilter = L"All Files\0*.*\0";
        ofn.lpstrFile = path;
        ofn.nMaxFile = static_cast<DWORD>(std::size(path));
        ofn.Flags = forSave ? (OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST)
                             : (OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST);

        BOOL ok = forSave ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
        return ok ? std::wstring(path) : std::wstring();
    }

    const wchar_t* documentTypeName(DocumentType type)
    {
        return type == DocumentType::Designer ? L"Designer" : L"C++";
    }

    // A new editor in a child window of `parent`, built here on the UI thread (not through
    // NativeEditManager::createEditor(), which hops to its own thread). Sized properly by its tab
    // page once that is laid out.
    std::unique_ptr<NativeEditor> makeEditor(DocumentType type, HWND parent)
    {
        constexpr int kInitialSize = 100;
        std::unique_ptr<NativeEditor> editor;
        if (type == DocumentType::Designer)
        {
            auto designer = std::make_unique<DesignerEditor>(parent, 0, 0, kInitialSize, kInitialSize);
            designer->installDialogPrompts();
            editor = std::move(designer);
        }
        else
        {
            editor = std::make_unique<CppEditor>(parent, 0, 0, kInitialSize, kInitialSize);
        }
        return editor->windowHandle() != nullptr ? std::move(editor) : nullptr;
    }

    std::wstring toWide(const std::string& utf8)
    {
        if (utf8.empty())
        {
            return std::wstring();
        }
        int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
        std::wstring wide(static_cast<std::size_t>(len), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), wide.data(), len);
        return wide;
    }

    // Which 1-based line the caret of a C++ editor is on; 0 if it is not one.
    std::uint32_t caretLineOf(NativeEditor* editor)
    {
        auto* cpp = dynamic_cast<CppEditor*>(editor);
        if (cpp == nullptr || cpp->textControl() == nullptr)
        {
            return 0;
        }
        const newui::text::TextPosition position = cpp->textControl()->caret().position();
        const std::wstring& text = cpp->textControl()->text();
        const std::size_t offset = position.isValid() ? std::min(position.offset(), text.size()) : 0;
        return static_cast<std::uint32_t>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(offset), L'\n')) + 1;
    }
}

int main(int argc, char** argv)
{
    registerReflectionData();

    newui::Frame frame;
    // The editors build their root views with the module handle NativeEditManager holds (set by
    // DllMain in the VSIX); here it is the exe itself.
    NativeEditManager::setModuleHandle(::GetModuleHandleW(nullptr));
    DocumentTabs* tabs = nullptr;   // owned by the frame's view tree, built below
    std::unique_ptr<ProjectExplorer> explorer;   // its views belong to the frame; reset before they go

    newui::Application& app = newui::Application::instance();
    app.setName("codetools++ testharness");
    app.setFrame(&frame);

    frame.setTitle("codetools++ NativeEditor test harness");
    frame.setBounds(newui::Rect(100, 100, 1000, 700));

    frame.onClosed += [&tabs, &explorer](newui::Frame& frame) {
        explorer.reset();
        // The editors' windows are children of the frame's: close them while those still exist.
        if (nullptr != tabs)
        {
            tabs->closeAll();
        }
        printf("Frame (%p, hwnd: %p) closed, exiting application.\n", &frame, frame.frameHandle());
        return newui::SyncReturn::Handled;
    };

    newui::RootView& root = frame.rootView();
    root.style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::WindowBackground));

    auto rootLayout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
    rootLayout->setSpacing(0.0f);
    rootLayout->setPadding(0.0f);
    root.setLayout(std::move(rootLayout));

    // mainRow: project explorer | document tabs, a horizontal split - fixedPane(First) is Splitter's
    // own default (the explorer pinned at kExplorerPaneWidth, the tabs grow), matching the
    // standard docking-IDE convention (Workspace::mainRow, Workspace.cpp, follows the same
    // convention for its own Toolbox pane).
    auto* explorerHost = new newui::SubView();
    explorerHost->setName("testharnessExplorerHost");
    explorerHost->setVisible(true);
    auto explorerLayout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
    explorerLayout->setSpacing(0.0f);
    explorerLayout->setPadding(0.0f);
    explorerHost->setLayout(std::move(explorerLayout));
    explorer = std::make_unique<ProjectExplorer>(*explorerHost);

    tabs = new DocumentTabs([&tabs](DocumentType type, HWND parent) {
        std::unique_ptr<NativeEditor> editor = makeEditor(type, parent);
#ifdef CPPTOOLS_GUI_AUTOMATION
        // Each tab's editor has a RootView of its own; a driver finds its views only if it is exposed too
        // (expose() only records the window; nothing listens unless --automation was given).
        if (editor && editor->automationRootView() != nullptr)
        {
            newui::Automation::expose(*editor->automationRootView());
        }
#endif
        // A problem in the Designer's controller header opens that header in a tab of its own, at the line.
        if (auto* designer = dynamic_cast<DesignerEditor*>(editor.get()))
        {
            designer->setOpenLocationHandler([&tabs](const std::wstring& path, std::size_t line, std::size_t column) {
                return tabs->openAt(path, DocumentType::CppSource, line, column) != nullptr;
            });
        }
        return editor;
    });
    tabs->setName("testharnessDocumentTabs");
    tabs->setChangedOnDiskHandler([&root](const std::wstring& path) {
        const std::string text = newui::wideToUtf8(path) + "\n\nThis file was changed outside the editor and you have unsaved edits.\n"
                                 "Reload it and lose your edits?";
        return newui::Dialog::showMessageBox(root.windowHandle(), text, "codetools++ testharness",
                                             newui::MessageBoxButtons::YesNo, newui::MessageBoxIcon::Warning) == newui::DialogResult::Yes;
    });
    tabs->style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::WindowBackground));

    // Debug panel under the editors: state, call stack and locals as plain text, fed by the DebugController.
    auto* debugHost = new newui::SubView();
    debugHost->setName("testharnessDebugHost");
    debugHost->setVisible(false);
    debugHost->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(0.0f));
    debugHost->setBounds(newui::Rect(0, 0, 100, kDebugPanelHeight));
    auto debugLayout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
    debugLayout->setSpacing(0.0f);
    debugLayout->setPadding(0.0f);
    debugHost->setLayout(std::move(debugLayout));
    auto* debugScroll = new newui::ScrollView();
    debugScroll->setName("testharnessDebugScroll");
    debugScroll->vBar()->useFluentStyle(true);
    debugScroll->hBar()->useFluentStyle(true);
    debugScroll->setVisible(true);
    debugScroll->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
    debugHost->addChild(debugScroll);
    auto* debugText = new newui::TextControl();
    debugText->setName("testharnessDebugText");
    debugText->setVisible(true);
    debugText->inputTraits().setReadOnly(true);
    debugText->style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBackground));
    debugScroll->addChild(debugText);

    DebugController debug;
    auto showDebugText = [debugText](const std::string& text) {
        debugText->inputTraits().setReadOnly(false);
        debugText->setText(toWide(text));
        debugText->inputTraits().setReadOnly(true);
    };

    // The gutter's mark column: every open tab shows its file's breakpoints and, when paused, the current-line arrow.
    // Clicking the column toggles a breakpoint. Marks are re-sent on a change, and when the set of tabs changes.
    struct MarkState
    {
        dbg::SourceLocation current;
        std::size_t tabCount = static_cast<std::size_t>(-1);
        std::function<void()> refresh;
    };
    auto marks = std::make_shared<MarkState>();
    marks->refresh = [&tabs, &debug, marks]() {
        for (std::size_t i = 0; i < tabs->count(); ++i)
        {
            NativeEditor* editor = tabs->editorAt(i);
            if (editor == nullptr)
            {
                continue;
            }
            const std::filesystem::path path = tabs->pathAt(i);   // CppEditor has no currentPath()
            if (path.empty() || path.extension() == L".newui")
            {
                continue;   // only C++ sources have the column
            }
            editor->setMarginClickedHandler([&debug, marks, path](std::size_t line) {
                debug.toggleBreakpoint(path, static_cast<std::uint32_t>(line));
                marks->refresh();
            });
            std::string spec;
            for (std::uint32_t line : debug.breakpointLines(path))
            {
                spec += (spec.empty() ? "b:" : ",") + std::to_string(line);
            }
            std::error_code ec;
            if (marks->current.line > 0 && std::filesystem::equivalent(marks->current.file, path, ec) && !ec)
            {
                spec += (spec.empty() ? "" : ";") + std::string("c:") + std::to_string(marks->current.line);
            }
            const std::wstring wideSpec = toWide(spec);
            EditorCommandArgs args{};
            args.text1 = wideSpec.c_str();
            args.text1Length = wideSpec.size();
            editor->execCommand(EditorCommand::SetGutterMarks, 0, &args);
        }
        marks->tabCount = tabs->count();
    };

    // A pause shows the line it stopped on: that file in a tab, the line tinted.
    debug.setChangedHandler([&tabs, debugHost, showDebugText, marks](const DebugController::Report& report) {
        debugHost->setVisible(report.state != dbg::SessionState::Idle);
        showDebugText(report.text);
        marks->current = report.current;
        if (report.current.line > 0 && !report.current.file.empty())
        {
            NativeEditor* editor = tabs->openAt(report.current.file.wstring(), DocumentType::CppSource, report.current.line, 1);
            if (editor != nullptr)
            {
                const std::wstring span = std::to_wstring(report.current.line) + L":" + std::to_wstring(report.current.line);
                EditorCommandArgs args{};
                args.text1 = span.c_str();
                args.text1Length = span.size();
                editor->execCommand(EditorCommand::HighlightLines, 0, &args);
            }
        }
        marks->refresh();
    });
    // postDelayed needs the loop running, so the timer is posted from an idle task.
    app.runLoop().postIdle([&debug, &tabs, marks]() {
        newui::RunLoop::current().postDelayed(std::chrono::milliseconds(50), [&debug, &tabs, marks]() {
            debug.poll();
            if (tabs->count() != marks->tabCount)
            {
                marks->refresh();   // a tab was opened or closed
            }
            return false;   // repeats
        });
        return true;
    });

    auto* mainRow = new newui::Splitter(newui::Orientation::Horizontal);
    mainRow->setName("testharnessMainRow");
    mainRow->setSplitPosition(kExplorerPaneWidth);
    mainRow->setDividerThickness(kDividerThickness);
    mainRow->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
    mainRow->addChild(explorerHost);
    mainRow->addChild(tabs);

    // Shared by the Open menu items and by the explorer's own double-click: a new tab, or the one
    // that already shows the file.
    auto openPath = [&root, &tabs](const std::wstring& path, DocumentType type) {
        if (path.empty())
        {
            return;
        }
        if (nullptr == tabs->open(path, type))
        {
            printf("testharness: couldn't open %ls as a %ls document\n", path.c_str(), documentTypeName(type));
            MessageBoxW(root.windowHandle(), (L"Couldn't open " + path).c_str(), L"codetools++ testharness",
                        MB_OK | MB_ICONWARNING);
        }
    };

    auto openAs = [&frame, openPath](DocumentType type) {
        std::wstring path = showFileDialog(frame.frameHandle(), false);
        openPath(path, type);
    };

    // Saves the selected tab to its own file.
    auto saveActive = [&tabs]() {
        NativeEditor* editor = tabs->activeEditor();
        if (nullptr == editor)
        {
            printf("testharness: nothing open yet\n");
            return;
        }
        const std::wstring& path = tabs->activePath();
        if (!editor->save(path.c_str(), path.size()))
        {
            printf("testharness: save failed\n");
        }
        tabs->editorSaved(editor);
    };

    // The explorer's Macros view follows the C++ file in the selected tab.
    tabs->setActiveSourceHandler([&explorer](const std::wstring& path) {
        if (explorer) explorer->setActiveFile(wideToUtf8(path));
    });

    // What a row of the explorer opens: a tab, at the line when the row names one. A .newui file is a design.
    explorer->setOpenHandler([&tabs](const std::string& path, std::size_t line, std::size_t endLine, std::size_t column,
                                 std::size_t endColumn) {
        const std::wstring wide = toWide(path);
        const std::size_t dot = wide.rfind(L'.');
        const bool design = dot != std::wstring::npos && wide.substr(dot) == L".newui";
        NativeEditor* editor = tabs->openAt(wide, design ? DocumentType::Designer : DocumentType::CppSource, line, 1);
        const bool exact = line > 0 && column > 0 && endColumn > 0 && endLine >= line;
        const bool lines = line > 0 && endLine >= line;
        if (editor != nullptr && !design && lines) {
            const std::wstring span = exact
                ? std::to_wstring(line) + L":" + std::to_wstring(column) + L":" + std::to_wstring(endLine) + L":" + std::to_wstring(endColumn)
                : std::to_wstring(line) + L":" + std::to_wstring(endLine);
            EditorCommandArgs args{};
            args.text1 = span.c_str();
            args.text1Length = span.size();
            editor->execCommand(exact ? EditorCommand::HighlightSpan : EditorCommand::HighlightLines, 0, &args);
        }
        return editor != nullptr;
    });

    std::vector<std::unique_ptr<newui::MenuItem>> menuItems;

    auto fileMenu = std::make_unique<newui::MenuItem>("File");
    fileMenu->addChild(std::make_unique<newui::MenuItem>("Open Folder..."))->onClick.add(
        [&frame, &explorer](newui::MenuItem&) {
            newui::FileDialogOptions options;
            options.title = "Select a project folder";
            std::string selectedPath;
            if (newui::Dialog::showBrowseForFolder(frame.frameHandle(), options, selectedPath))
            {
                explorer->setRoot(selectedPath);
                // "we need to know what directory/project we're working on" even without a real
                // IDE host to show it - the frame's own title is the simplest place testharness
                // has for that.
                frame.setTitle("codetools++ NativeEditor test harness - " + selectedPath);
            }
            return newui::SyncReturn::Handled;
        });
    fileMenu->addChild(std::make_unique<newui::MenuItem>("Open C++"))->onClick.add(
        [openAs](newui::MenuItem&) {
            openAs(DocumentType::CppSource);
            return newui::SyncReturn::Handled;
        });
    fileMenu->addChild(std::make_unique<newui::MenuItem>("Open Designer"))->onClick.add(
        [openAs](newui::MenuItem&) {
            openAs(DocumentType::Designer);
            return newui::SyncReturn::Handled;
        });
    fileMenu->addChild(std::make_unique<newui::MenuItem>("Save"))->onClick.add(
        [saveActive](newui::MenuItem&) {
            saveActive();
            return newui::SyncReturn::Handled;
        });
    // Stands in for the host's live theme switch: overrides a few roles (or clears them) and fires the same event.
    fileMenu->addChild(std::make_unique<newui::MenuItem>("Toggle Test Theme"))->onClick.add(
        [](newui::MenuItem&) {
            static bool on = false;
            on = !on;
            using newui::UIColorRole;
            const std::pair<UIColorRole, unsigned> roles[] = {
                {UIColorRole::WindowBackground, 0x203040u}, {UIColorRole::ControlBackground, 0x304050u},
                {UIColorRole::HighlightBackground, 0x40A060u}};
            for (const auto& role : roles) {
                newui::UIColorManager::setColorOverride(role.first,
                    on ? std::optional<newui::Color>(newui::Color(role.second, false)) : std::nullopt);
            }
            CodeToolsVsix::ThemeEvents::instance().onChanged(CodeToolsVsix::ThemeEvents::instance());
            return newui::SyncReturn::Handled;
        });
    fileMenu->addChild(std::make_unique<newui::MenuItem>("Close Tab"))->onClick.add(
        [&tabs](newui::MenuItem&) {
            tabs->closeActive();
            return newui::SyncReturn::Handled;
        });
    menuItems.push_back(std::move(fileMenu));

    auto debugMenu = std::make_unique<newui::MenuItem>("Debug");
    // Remembered between uses (in memory for now).
    auto launchChoice = std::make_shared<DebugLaunchChoice>();
    auto attachSymbols = std::make_shared<std::string>();
    auto startLaunch = [&debug, launchChoice]() {
        dbg::LaunchOptions options;
        options.exe = launchChoice->exe;
        options.args = launchChoice->args;
        options.cwd = launchChoice->cwd;
        options.symbolPath = launchChoice->symbolPath;
        const dbg::Result result = debug.start(options);
        if (!result.ok)
        {
            printf("testharness: debug start failed: %s\n", result.error.c_str());
        }
    };
    debugMenu->addChild(std::make_unique<newui::MenuItem>("Start Debugging..."))->onClick.add(
        [&frame, launchChoice, startLaunch](newui::MenuItem&) {
            DebugLaunchDialog dialog;
            dialog.setContext(*launchChoice);
            dialog.setBrowseHandler([&frame]() { return std::filesystem::path(showFileDialog(frame.frameHandle(), false)); });
            if (dialog.showModal(&frame) == newui::DialogResult::Ok && dialog.choice())
            {
                *launchChoice = *dialog.choice();
                startLaunch();
            }
            return newui::SyncReturn::Handled;
        });
    debugMenu->addChild(std::make_unique<newui::MenuItem>("Attach to Process..."))->onClick.add(
        [&frame, &debug, attachSymbols](newui::MenuItem&) {
            DebugAttachDialog dialog;
            dialog.setContext(*attachSymbols);
            if (dialog.showModal(&frame) == newui::DialogResult::Ok && dialog.choice())
            {
                *attachSymbols = dialog.choice()->symbolPath;
                const dbg::Result result = debug.attach(dialog.choice()->pid, *attachSymbols);
                if (!result.ok)
                {
                    printf("testharness: debug attach failed: %s\n", result.error.c_str());
                }
            }
            return newui::SyncReturn::Handled;
        });
    debugMenu->addChild(std::make_unique<newui::MenuItem>("Open Crash Dump..."))->onClick.add(
        [&frame, &debug, attachSymbols](newui::MenuItem&) {
            const std::wstring dump = showFileDialog(frame.frameHandle(), false);
            if (!dump.empty())
            {
                const dbg::Result result = debug.openDump(dump, *attachSymbols);
                if (!result.ok)
                {
                    printf("testharness: open dump failed: %s\n", result.error.c_str());
                }
            }
            return newui::SyncReturn::Handled;
        });
    // Hotkey actions are non-owning in MenuItem, so they live here (the run loop outlives main's scope use).
    auto hotkeyActions = std::make_shared<std::vector<std::unique_ptr<newui::Action>>>();
    auto addRun = [&debugMenu, hotkeyActions](const char* label, std::function<void()> action,
                                              newui::VirtualKeyCode key = newui::vkUndefined,
                                              std::uint32_t mask = newui::kmUndefined,
                                              const char* keyText = "") {
        auto* item = debugMenu->addChild(std::make_unique<newui::MenuItem>(label));
        item->onClick.add([action](newui::MenuItem&) {
            action();
            return newui::SyncReturn::Handled;
        });
        if (key != newui::vkUndefined)
        {
            auto act = std::make_unique<newui::Action>(label);
            act->setHotkey(key, mask);
            act->onActionPerformed.add([action](newui::Action&) {
                action();
                return newui::SyncReturn::Handled;
            });
            item->setShortcutText(keyText);
            item->setAction(act.get());
            hotkeyActions->push_back(std::move(act));
        }
    };
    // Not debugging: F5 starts the last launch (the dialog's, or --debug-exe); otherwise it continues.
    addRun("Continue", [&debug, launchChoice, startLaunch]() {
        const dbg::SessionState state = debug.state();
        if ((state == dbg::SessionState::Idle || state == dbg::SessionState::Exited) && !launchChoice->exe.empty())
        {
            startLaunch();
        }
        else
        {
            debug.resume();
        }
    }, newui::vkF5, newui::kmUndefined, "F5");
    addRun("Step Over", [&debug]() { debug.stepOver(); }, newui::vkF10, newui::kmUndefined, "F10");
    addRun("Step Into", [&debug]() { debug.stepInto(); }, newui::vkF11, newui::kmUndefined, "F11");
    addRun("Step Out", [&debug]() { debug.stepOut(); }, newui::vkF11, newui::kmShift, "Shift+F11");
    addRun("Break", [&debug]() { debug.pause(); });
    addRun("Detach", [&debug]() { debug.detach(); });
    addRun("Stop Debugging", [&debug]() { debug.stop(); }, newui::vkF5, newui::kmShift, "Shift+F5");
    // Also toggled by clicking the gutter's mark column; the panel lists them too.
    addRun("Toggle Breakpoint (caret line)", [&tabs, &debug, showDebugText, marks]() {
        const std::uint32_t line = caretLineOf(tabs->activeEditor());
        if (line > 0)
        {
            debug.toggleBreakpoint(std::filesystem::path(tabs->activePath()), line);
            std::string text = "Breakpoints\n";
            for (const dbg::BreakpointInfo& bp : debug.session().snapshot().breakpoints)
            {
                text += "   " + bp.requested.file.filename().string() + ":" + std::to_string(bp.requested.line) + "\n";
            }
            showDebugText(text);
            marks->refresh();
        }
    }, newui::vkF9, newui::kmUndefined, "F9");
    menuItems.push_back(std::move(debugMenu));

    auto* menuBar = new newui::MenuBar();
    menuBar->setName("testharnessMenuBar");
    menuBar->setMenuItems(std::move(menuItems));
    menuBar->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(0.0f));
    root.addChild(menuBar);
    root.addChild(mainRow);
    root.addChild(debugHost);

    // A watchdog on the UI thread: it ticks every 50 ms, and a tick that comes much later means something held the
    // thread (whatever it was) for about that long. Says so in the log.
    app.runLoop().postIdle([]() {
        using Clock = std::chrono::steady_clock;
        auto last = std::make_shared<Clock::time_point>(Clock::now());
        newui::RunLoop::current().postDelayed(std::chrono::milliseconds(50), [last]() {
            const Clock::time_point now = Clock::now();
            const auto gap = std::chrono::duration_cast<std::chrono::milliseconds>(now - *last).count();
            *last = now;
            if (gap > 250) log(cpptools::Severity::Warning, "UI thread unresponsive: " + std::to_string(gap) + " ms between ticks");
            return false;   // repeats
        });
        return true;
    });

    // Arguments: [folder] [--automation <pipe>] [--debug-exe <exe>]  (the exe F5 launches when not debugging)
    std::string folder;
    std::string automationPipe;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--automation" && i + 1 < argc)
        {
            automationPipe = argv[++i];
        }
        else if (arg == "--debug-exe" && i + 1 < argc)
        {
            launchChoice->exe = argv[++i];
        }
        else if (folder.empty())
        {
            folder = arg;
        }
    }

    // A folder given on the command line is open from the start.
    if (!folder.empty())
    {
        // From the loop, so the explorer's background work has one to deliver to.
        app.runLoop().postIdle([&explorer, folder]() {
            explorer->setRoot(folder);
            return true;
        });
        frame.setTitle(std::string("codetools++ NativeEditor test harness - ") + folder);
    }

#ifdef CPPTOOLS_GUI_AUTOMATION
    if (!automationPipe.empty())
    {
        newui::Automation::expose(root);
        if (!newui::Automation::start(automationPipe, app.runLoop()))
        {
            printf("Could not start automation on pipe '%s'.\n", automationPipe.c_str());
        }
    }
#endif

    app.run();

#ifdef CPPTOOLS_GUI_AUTOMATION
    newui::Automation::stop();
#endif

    return 0;
}
