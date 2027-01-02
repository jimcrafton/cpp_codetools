#pragma once

#include <newui/delegate.h>

#include <map>
#include <mutex>
#include <string>

namespace newui { class RunLoop; }

namespace CodeToolsVsix
{
    // The user's codetools++ options, as the host (VS Tools > Options) last pushed them. Keys are the
    // CodeTools.* names in CodeToolsSettings.registration.json; a key never pushed reads as its default.
    // set() may be called from any thread (the managed host's). onChanged fires on the run loop given to
    // setRunLoop() - the edit thread in the DLL - so UI code can apply a change directly.
    class Settings
    {
    public:
        struct Def
        {
            const char* key;
            const char* defaultValue;
        };

        // C++ editor
        static constexpr Def kHighlightDelayMs{ "CodeTools.editor.highlightDelayMs", "50" };
        static constexpr Def kDiagnosticsDelayMs{ "CodeTools.editor.diagnosticsDelayMs", "600" };
        static constexpr Def kWordWrap{ "CodeTools.editor.wordWrap", "false" };
        static constexpr Def kInactiveNotes{ "CodeTools.editor.inactiveNotes", "true" };   // "inactive: depends on X" after skipped code
        static constexpr Def kSemanticHighlighting{ "CodeTools.editor.semanticHighlighting", "true" };   // names colored by what they stand for (C++, bob)
        static constexpr Def kGitBlame{ "CodeTools.editor.gitBlame", "true" };   // who last changed the caret's line, at its end
        static constexpr Def kDiffLayout{ "CodeTools.git.diffLayout", "unified" };   // how a diff tab opens (codetools IDE): "unified", "side by side"
        static constexpr Def kMergeLayout{ "CodeTools.git.mergeLayout", "below" };   // where the merge editor has the result: "below", "in the middle"
        static constexpr Def kHistoryShows{ "CodeTools.git.historyShows", "branches and merges" };   // a History tab's rows: that, or "every commit"
        static constexpr Def kFadeInactive{ "CodeTools.editor.fadeInactive", "true" };   // skipped code keeps its colors, faded
        static constexpr Def kFadeStrength{ "CodeTools.editor.fadeStrength", "70" };   // percent, 0..100
        static constexpr Def kCompletionUnits{ "CodeTools.editor.completionUnits", "2" };   // files kept parsed for completion, 1..8
        // Larger files (MB of text, 0: no limit) open without analysis by libclang or bob (the project index too), and without colors and folds.
        static constexpr Def kLargeFileAnalysisMb{ "CodeTools.editor.largeFileAnalysisMB", "8" };
        static constexpr Def kLargeFileColorsMb{ "CodeTools.editor.largeFileColorsMB", "64" };
        static constexpr int kMaxLargeFileMb = 1024;
        static constexpr Def kSearchMaxFileMb{ "CodeTools.search.maxFileMB", "16" };   // Find in Files skips larger ones; 0: none
        // Formatting (CodeFormat.h): the style without a .clang-format (cpptools_codegen::fallbackStyles()), and whether a save formats.
        static constexpr Def kFormatFallbackStyle{ "CodeTools.editor.formatFallbackStyle", "none" };
        static constexpr Def kFormatOnSave{ "CodeTools.editor.formatOnSave", "false" };
        static constexpr Def kPeekTabWidth{ "CodeTools.editor.peekTabWidth", "4" };
        static constexpr Def kMinimapWidth{ "CodeTools.editor.minimapWidth", "28" };   // DIP

        // Designer. Pane widths and the blank canvas size take effect for designers opened afterward.
        static constexpr Def kToolboxWidth{ "CodeTools.designer.toolboxWidth", "220" };
        static constexpr Def kPropertiesWidth{ "CodeTools.designer.propertiesWidth", "300" };
        static constexpr Def kCanvasWidth{ "CodeTools.designer.canvasWidth", "640" };
        static constexpr Def kNewControlWidth{ "CodeTools.designer.newControlWidth", "120" };
        static constexpr Def kHandleSize{ "CodeTools.designer.handleSize", "7" };

        // Project explorer
        static constexpr Def kExplorerDefaultView{ "CodeTools.explorer.defaultView", "Symbols" };

        // The user's folders for every project's CMake builds, separated by ';' (build/directories.h). Named: name=folder.
        static constexpr Def kToolFolders{ "CodeTools.build.toolFolders", "" };
        static constexpr Def kIncludeFolders{ "CodeTools.build.includeFolders", "" };
        static constexpr Def kLibraryFolders{ "CodeTools.build.libraryFolders", "" };
        static constexpr Def kNamedFolders{ "CodeTools.build.namedFolders", "" };
        // winstaller.exe, for Build Installer (build/installer.h). Empty: beside codetools.exe, then PATH.
        static constexpr Def kWinstaller{ "CodeTools.build.winstaller", "" };

        // bob (codetools IDE, B-2): a bob checkout whose out/build/x64-release (or x64-debug)/bin has bobc.exe, used when
        // bob.json5 names no bobc (then BOB_ROOT, then PATH); QEMU and OVMF firmware for running uefi targets.
        static constexpr Def kBobRoot{ "CodeTools.bob.root", "" };
        // Where bob's front end runs for the editor ("in process", "separate process"), and how many seconds it gets per request.
        static constexpr Def kBobAnalysis{ "CodeTools.bob.analysis", "in process" };
        static constexpr Def kBobTimeLimit{ "CodeTools.bob.analysisTimeLimit", "30" };
        static constexpr Def kBobQemu{ "CodeTools.bob.qemu", "" };
        static constexpr Def kBobOvmf{ "CodeTools.bob.ovmf", "" };

        // The terminal's shells (codetools IDE), ';'-separated, the default first: ide/terminal/TerminalProfiles.h.
        static constexpr Def kTerminalProfiles{ "CodeTools.terminal.profiles", "PowerShell; Command Prompt; Developer PowerShell" };

        // The hosts the codetools IDE can connect to, ';'-separated: remote/host.h. Only ever from here, never from a project.
        static constexpr Def kRemoteHosts{ "CodeTools.remote.hosts", "" };
        // Where the copies of folders on hosts go (codetools IDE, File > Open Folder on Host). Empty: %LOCALAPPDATA%\codetools\hosts.
        static constexpr Def kRemoteCopies{ "CodeTools.remote.copies", "" };
        // The debugger on a host, by the host's name: remote/debuggers.h. A host that isn't in it: the best one it has.
        static constexpr Def kRemoteDebuggers{ "CodeTools.remote.debuggers", "" };
        // Folders on a host where its tools are looked for first, by the host's name: remote/debuggers.h, toolFolders(). Only ever from here.
        static constexpr Def kRemoteToolFolders{ "CodeTools.remote.toolFolders", "" };
        // A program on a host runs in the Terminal panel, where it can be typed to; false: its output goes to Output, without input.
        static constexpr Def kRemoteInTerminal{ "CodeTools.remote.programsInTerminal", "true" };
        // A program run on a host without the debugger may leave a core dump when it crashes.
        static constexpr Def kRemoteCoreDumps{ "CodeTools.remote.coreDumps", "false" };

        // The codetools IDE's toolbars as the user arranged them (ide/ToolbarsController.h, ToolbarLayout); empty: the default.
        static constexpr Def kToolbarsLayout{ "CodeTools.toolbars.layout", "" };

        // The debugger (codetools IDE): stop where a bob program traps or breaks a contract; every frame in the call stack.
        static constexpr Def kBreakOnBobTraps{ "CodeTools.debug.breakOnBobTraps", "true" };
        static constexpr Def kBreakOnBobContracts{ "CodeTools.debug.breakOnBobContracts", "true" };
        static constexpr Def kShowExternalCode{ "CodeTools.debug.showExternalCode", "false" };

        // The Performance panel (codetools IDE): it also counts threads, handles, GDI and USER objects; lines of the program's output that match
        // this regular expression get a mark (empty: none); it comes to the front when a program starts.
        static constexpr Def kPerformanceCounts{ "CodeTools.performance.countObjects", "false" };
        static constexpr Def kPerformanceMarks{ "CodeTools.performance.markOutput", "" };
        static constexpr Def kPerformanceOpens{ "CodeTools.performance.openAtStart", "false" };

        // The Performance panel (codetools IDE): readings a second of the running program's CPU and memory, 1..10.
        static constexpr Def kPerformanceReadings{ "CodeTools.performance.readingsPerSecond", "4" };
        // Debug > Profile (codetools IDE): a recording ends by itself after this many minutes, 1..60.
        static constexpr Def kLongestProfile{ "CodeTools.performance.longestProfileMinutes", "5" };
        // The same: samples for each second of a thread's CPU time, 250, 500 or 1000.
        static constexpr Def kProfileRate{ "CodeTools.performance.profileSamplesPerSecond", "1000" };

        // The open profile's heat in the margin of the editors (codetools IDE, Debug > Heat in Editors).
        static constexpr Def kProfileHeat{ "CodeTools.performance.heatInEditors", "true" };

        // GUI test automation. Only a DLL built with CPPTOOLS_VS_AUTOMATION acts on it; empty = off.
        static constexpr Def kAutomationPipe{ "CodeTools.automation.pipe", "" };

        // The codetools IDE's MCP server: read-only, standard or full (docs/ide-mcp-security.md §3).
        static constexpr Def kMcpPolicy{ "CodeTools.mcp.policy", "standard" };

        // The Claude panel's tool groups the user always allows ("build, debug"); set by the cards' Always allow too.
        static constexpr Def kClaudeAlwaysAllow{ "CodeTools.claude.alwaysAllow", "" };
        // The engine's steps (model calls) per prompt before it stops and the panel offers Continue.
        static constexpr Def kClaudeMaxTurns{ "CodeTools.claude.maxTurns", "40" };
        // The Claude panel's model picker: names or aliases, comma-separated; the picker adds Default (the engine's own).
        static constexpr Def kClaudeModels{ "CodeTools.claude.models", "opus, sonnet, haiku" };

        static Settings& instance();

        // Fires with the key that changed, only when its value did.
        newui::Delegate<Settings, std::string> onChanged;

        // Where onChanged runs. Unset: on the thread that called set(). Must outlive this object.
        void setRunLoop(newui::RunLoop* loop);

        // Any thread.
        void set(const std::string& key, const std::wstring& value);
        // Back to the default (onChanged fires when the key had a value). Any thread.
        void reset(const std::string& key);

        std::wstring getString(const Def& def) const;
        // Clamped to [minValue, maxValue]; an unparsable value reads as the default.
        int getInt(const Def& def, int minValue, int maxValue) const;
        bool getBool(const Def& def) const;
        // Every set key that starts with prefix, with its value.
        std::map<std::string, std::wstring> valuesWithPrefix(const std::string& prefix) const;

    private:
        std::wstring valueOrDefault(const Def& def) const;
        void notify(newui::RunLoop* loop, const std::string& key);

        mutable std::mutex mutex_;
        std::map<std::string, std::wstring> values_;
        newui::RunLoop* loop_ = nullptr;
    };
}
