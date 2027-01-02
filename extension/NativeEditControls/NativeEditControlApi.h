#pragma once
#include <Windows.h>
#include <cpptools/diagnostic.h>
#include <cstddef>
#include <cstdint>

#include <vsshell.h>
#include <wil/com.h>

#include "HostEditorBridge.h"
#include "HostLocationOpener.h"
#include "HostServices.h"


typedef wil::com_ptr<IServiceProvider> IServiceProviderPtr;


#ifdef NATIVEEDITCONTROL_EXPORTS
#define NATIVEEDITCONTROL_API extern "C" __declspec(dllexport)
#else
#define NATIVEEDITCONTROL_API extern "C" __declspec(dllimport)
#endif

// The whole native<->managed boundary for this control: create it, tell it a path to load from
// or save to, ask if it's dirty, destroy it. No document content (text, symbols, or otherwise)
// ever crosses this boundary - the control owns its own file I/O and, for C/C++ source files,
// its own call into cpptools::Parser (see CppEditorControl.cpp) entirely on the native side.
// The managed host (NativeEditHost.cs) only ever sees an HWND and pass/fail booleans.
//
// filePath/filePathLength: filePathLength is the number of wchar_t characters in filePath, not
// counting a null terminator - required explicitly rather than relying on filePath being
// null-terminated. .NET's P/Invoke marshaler does null-terminate a `string` parameter, but this
// is an exported native entry point another caller could reach without that guarantee, so nothing
// here scans for a terminator in an untrusted buffer.

// Which concrete NativeEditor subclass NativeEditControl_Create should instantiate. VS itself
// never tells this DLL what kind of document is being opened - IVsEditorFactory selection is a
// pure filename-extension match resolved entirely on the managed side (see
// CodeToolsEditorPane's own DocumentTypeFromPath) before this call ever happens - so this is that
// decision, made explicit and carried across the ABI instead of being hardwired into
// NativeEditManager::createEditor picking one fixed editor type.
enum class DocumentType : int32_t
{
    UnrecognizedType = 0,
    CppSource = 1, // CppEditor - source text + cpptools-derived outline.
    Designer = 2,  // DesignerEditor - placeholder today; a future visual designer surface.
    ClassDiagram = 3, // ClassDiagramEditor - a .ctdiagram (the codetools IDE only).
    Diff = 4, // Two versions of a file, no file itself (the codetools IDE only: ide/git/DiffView).
    History = 5, // A repository's commits, no file (the codetools IDE only: ide/git/HistoryView).
    Merge = 6, // A file's merge conflicts being settled (the codetools IDE only: ide/git/MergeView).
    Profile = 7 // A .ctprofile (the codetools IDE only: ide/profile/ProfileView).
};

// Creates a new CppEditorControl - a real newui::RootView (standalone, no Application/Frame) -
// as a child of hwndParent, filling (x, y, width, height), hosting the NativeEditor subclass
// documentType selects (see DocumentType above). The returned HWND lives on this DLL's own
// dedicated background thread (see NativeEditManager::startRunLoop(), "win32 loop in VSIX.docx" (D:\code\newui)
// for the hosting model this follows), not the calling thread - this call blocks until that
// thread's RootView is actually constructed and ready. Returns the control's HWND, or nullptr on
// failure.
//
// The returned HWND must be closed via NativeEditControl_RequestClose(), never DestroyWindow()
// directly - DestroyWindow() must be called from the thread that created the window, which is no
// longer the caller's own thread once this returns.
NATIVEEDITCONTROL_API HWND __cdecl NativeEditControl_Create(
    HWND hwndParent, int x, int y, int width, int height, DocumentType documentType);

NATIVEEDITCONTROL_API BOOL __cdecl  NativeEditControl_SetServiceProvider(IUnknown* svcProviderPtr);

// Destroys the control behind hwnd - must be used instead of DestroyWindow() (see
// NativeEditControl_Create's own comment on why). Marshals the real teardown onto the dedicated
// thread that owns hwnd and blocks until it's done, so the window is genuinely gone by the time
// this returns, same as a direct DestroyWindow() call would have guaranteed. Returns FALSE if
// hwnd isn't one of ours.
NATIVEEDITCONTROL_API BOOL __stdcall NativeEditControl_RequestClose(HWND hwnd);

// Reads filePath from disk (UTF-8), parses it with cpptools::Parser if it looks like a C/C++
// source file, and populates the control's display - all in native code. Returns FALSE if the
// file couldn't be read; a parse failure alone doesn't fail this (it just means no outline).
NATIVEEDITCONTROL_API BOOL __stdcall NativeEditControl_Load(
    HWND hwnd, const wchar_t* filePath, size_t filePathLength);

// Writes the control's current text buffer to filePath (UTF-8). Returns FALSE on I/O failure.
NATIVEEDITCONTROL_API BOOL __stdcall NativeEditControl_Save(
    HWND hwnd, const wchar_t* filePath, size_t filePathLength);

// TRUE if the control's content has changed since the last Load/Save - tracks real edits now
// (backed by newui::TextControl's own text::TextModel::onChanged, see CppEditorControl.cpp),
// used by IVsPersistDocData.IsDocDataDirty (CodeToolsEditorPane.cs).
NATIVEEDITCONTROL_API BOOL __stdcall NativeEditControl_IsDirty(HWND hwnd);

// Generic dispatch for editor-level editing commands that VS's IOleCommandTarget world routes
// through - see CodeToolsEditorPane.Exec (managed) for where these actually come from. One shared
// entry point rather than a separate native export per command: the command set is expected to
// grow, and what differs between commands is mainly which of EditorCommandArgs's fields matter,
// not the call shape itself.
enum class EditorCommand : uint32_t
{
    Undo = 0,
    Redo = 1,
    Cut = 2,
    Copy = 3,
    Paste = 4,
    Find = 5,
    Replace = 6,
    GotoLine = 7,
    HighlightLines = 8,   // text1 "first:last" (1-based lines, inclusive): tint them until the next edit
    HighlightSpan = 9,    // text1 "line:column:endLine:endColumn" (1-based, end just past the last character): tint that text
    SetGutterMarks = 10,  // text1 "b:12,20;d:5;c:30" (1-based lines; b breakpoint, d disabled breakpoint, c current line): shows the mark column and sets its marks; empty text1 clears them
};

// A deliberately generic, fixed-shape payload - the closest a P/Invoke-crossable C ABI gets to
// something like std::any (which itself cannot cross this boundary at all: it has no fixed
// layout, so the managed side would have no way to know what's in it). Which fields are
// meaningful depends on command: Find uses text1(Length) (the search text); Replace uses both
// text1(Length) (search) and text2(Length) (replacement); GotoLine uses number (the target line,
// 1-based); Undo/Redo/Cut/Copy/Paste use none. text1/text2 are never assumed to be
// null-terminated - same contract as NativeEditControl_Load/Save's filePath - the length fields
// are authoritative.
struct EditorCommandArgs
{
    const wchar_t* text1;
    size_t text1Length;
    const wchar_t* text2;
    size_t text2Length;
    long long number;
};

// Dispatches command to the control behind hwnd. Returns FALSE if hwnd isn't one of ours;
// otherwise TRUE, regardless of whether the specific command has a real implementation yet - see
// CppEditorControl::execCommand, where today every command is a logged no-op stub. args may be
// null (equivalent to an all-zero EditorCommandArgs); flags is a reserved bitmask, currently
// unused by any command (a real future use: MatchCase/WholeWord modifiers on Find).
NATIVEEDITCONTROL_API BOOL __stdcall NativeEditControl_ExecCommand(
    HWND hwnd, EditorCommand command, uint32_t flags, const EditorCommandArgs* args);

// Connects (or, with nullptr, disconnects) everything the managed host offers this DLL, in one call: the
// log sink, reading/editing a file open in VS's own text editor, and opening a file at a line. See
// HostServices.h for the table itself and why it is versioned. The table is copied before this returns;
// the callbacks it points at must stay valid for as long as they are registered. Calling it again
// replaces the whole set.
NATIVEEDITCONTROL_API void __stdcall NativeEditControl_SetHost(const HostServices* services);

// Which tool-window pane NativeToolWindow_Create builds. A tool window (the project explorer) is not a
// document: it has no file, and VS keeps one of it for the whole session.
enum class ToolWindowType : int32_t
{
    Unknown = 0,
    ProjectExplorer = 1
};

// Creates a tool-window pane as a child of hwndParent (the window the managed tool window gives it),
// filling (x, y, width, height). Like NativeEditControl_Create the pane lives on this DLL's edit thread and
// must be closed with NativeToolWindow_RequestClose(), never DestroyWindow(). Returns its HWND, or null.
NATIVEEDITCONTROL_API HWND __cdecl NativeToolWindow_Create(
    HWND hwndParent, int x, int y, int width, int height, ToolWindowType type);

// Moves and sizes the pane within its parent - call it when the managed host window is resized.
NATIVEEDITCONTROL_API BOOL __stdcall NativeToolWindow_SetBounds(HWND hwnd, int x, int y, int width, int height);

NATIVEEDITCONTROL_API BOOL __stdcall NativeToolWindow_RequestClose(HWND hwnd);

// What the host has open: the workspace's root folders and the active build configuration, pushed whenever
// a solution or folder opens or closes. roots is the folders' paths separated by '\n' (empty: nothing is
// open); configuration may be empty. Both are null-terminated UTF-16, copied before this returns; from
// any thread.
NATIVEEDITCONTROL_API void __stdcall NativeEditControl_WorkspaceChanged(const wchar_t* roots, const wchar_t* configuration);

// The file in the host's active editor tab, pushed whenever it changes. path is null-terminated UTF-16 (null or
// empty: no document is active), copied before this returns; from any thread.
NATIVEEDITCONTROL_API void __stdcall NativeEditControl_ActiveFileChanged(const wchar_t* path);

// The host's own light/dark theme (non-zero: dark) and palette, which the native UI follows instead of the Windows
// setting. colors holds count 0xAARRGGBB values, one per newui::UIColorRole in its declaration order (WindowBackground,
// WindowText, ControlBackground, ControlText, ControlBorder, DisabledText, HighlightBackground, HighlightText, LinkText,
// LinkHoverText); 0 leaves that role to newui, and colors may be null. Push it before the first window is created, and
// again when the host's theme changes (a window already built keeps the colors it took when it was made); any thread.
NATIVEEDITCONTROL_API void __stdcall NativeEditControl_ThemeChanged(int dark, const unsigned int* colors, int count);

// The host's side of the options: a codetools++ setting (the CodeTools.* names in
// CodeToolsSettings.registration.json) and its value as text ("true"/"false" for booleans, decimal for
// numbers; the native side knows each key's type, so none is passed). Pushed once per setting after the
// host connects, then again on each change; from any thread. Both strings are null-terminated UTF-16 and
// copied before this returns.
NATIVEEDITCONTROL_API void __stdcall NativeEditControl_SettingChanged(const wchar_t* settingName, const wchar_t* value);

// How the host answers HostServices::getText / applyEdits requests (see HostEditorBridge.h and
// DocumentEditService.h): from any thread, never from inside the request callback itself (VS's UI thread
// can be mid-call into this DLL). Text is UTF-16 and offsets are UTF-16 indices. status is EditStatus
// (DocumentEditService.h): 0 Ok, 1 NotOpen (the file isn't open in VS's native editor - native then falls
// back to the file on disk), 2 NotFound, 3 VersionMismatch, 4 InvalidEdit, 5 IoError, 6 Rejected.
NATIVEEDITCONTROL_API void __stdcall NativeEditControl_HostGetTextReply(
    uint64_t requestId, int32_t status, const wchar_t* text, size_t textLength, uint64_t version);
NATIVEEDITCONTROL_API void __stdcall NativeEditControl_HostApplyEditsReply(uint64_t requestId, int32_t status);
