#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace scripting
{
    // What the IDE does for the MCP tools and for Python scripts, as plain data: both call these, so an operation is written
    // once (docs/feature-roadmap.md, feature 37). Std only; ide/hosts implements them. Text and paths are UTF-8, paths are
    // absolute, lines and columns 1-based, columns in UTF-16 units. On the main thread, except where a method says any thread.
    // Who may call what (the MCP policy, its questions to the user) is the caller's business, not the hosts'.

    // An operation could not be done; what() is for the user.
    class HostError : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

    struct DocumentInfo
    {
        std::string path;
        bool active = false;
        bool dirty = false;
        bool designer = false;   // open in the Designer, not as text
    };

    struct DocumentLines
    {
        std::size_t lineCount = 0;   // of the whole document
        std::size_t startLine = 1;
        std::size_t endLine = 0;
        bool dirty = false;
        std::string text;            // LF line ends
    };

    // Replaces oldText (exactly one place, or every one with replaceAll), or without it the range line:column to
    // endLine:endColumn (end exclusive).
    struct DocumentEdit
    {
        std::string newText;
        std::optional<std::string> oldText;
        bool replaceAll = false;
        long long line = 0;
        long long column = 1;
        std::optional<long long> endLine;     // default: line
        std::optional<long long> endColumn;   // default: column
    };

    struct DocumentEditResult
    {
        std::size_t replacements = 0;
        std::size_t startLine = 0;   // of the first one's new text
        std::size_t endLine = 0;
        std::size_t lineCount = 0;
        bool wasDirty = false;
        std::wstring before;   // the whole text, as the editor holds it
        std::wstring after;
    };

    // A document being formatted: `plan` is the slow part and may run on any thread; then `apply` on the UI thread makes the edit
    // (one undo step, not saved), unless the text changed meanwhile. Both throw HostError.
    struct DocumentFormat
    {
        std::function<void()> plan;
        std::function<DocumentEditResult()> apply;   // no replacements: it was formatted already
    };

    class DocumentHost
    {
    public:
        virtual ~DocumentHost() = default;
        virtual std::vector<DocumentInfo> documents() = 0;
        // Opens the file in a tab, or selects its tab; the caret goes to line:column unless line is 0.
        virtual DocumentInfo open(const std::string& path, std::size_t line, std::size_t column) = 0;
        // Lines of the text as the editor holds it, unsaved edits included; opens the file if needed. endLine: default the last.
        virtual DocumentLines read(const std::string& path, long long startLine, std::optional<long long> endLine, bool numbered) = 0;
        // Through the editor and its undo history; not saved. Shows the first change.
        virtual DocumentEditResult edit(const std::string& path, const DocumentEdit& edit) = 0;
        // With clang-format, the whole text or lines first..last (1-based). Opens the file if needed.
        virtual DocumentFormat format(const std::string& path, std::optional<std::pair<std::size_t, std::size_t>> lines) = 0;
        // The active document when `path` is empty. Returns where it was saved.
        virtual std::string save(const std::string& path) = 0;
        // Fails on unsaved edits unless `discard`.
        virtual void close(const std::string& path, bool discard) = 0;
    };

    struct CommandInfo
    {
        std::string id;
        bool enabled = false;
        bool safeForMcp = false;
        bool userOnly = false;   // MCP may not run it at any policy
    };

    class CommandHost
    {
    public:
        virtual ~CommandHost() = default;
        virtual std::vector<CommandInfo> commands() = 0;
        virtual std::optional<CommandInfo> findCommand(const std::string& id) = 0;
        // A command that opens a dialog returns when the dialog closes.
        virtual void runCommand(const std::string& id) = 0;
    };

    struct ProblemFix
    {
        std::string replace;
        std::string with;
        std::size_t line = 0;   // where, end exclusive, as DocumentEdit takes it; 0 when the tool didn't say
        std::size_t column = 0;
        std::size_t endLine = 0;
        std::size_t endColumn = 0;
    };

    struct Problem
    {
        std::string severity;   // error | warning | note
        std::string file;       // empty when the tool named none
        std::size_t line = 0;   // 0 when unknown
        std::size_t column = 0;
        std::string code;
        std::string message;
        std::string tool;
        std::vector<ProblemFix> fixes;
    };

    class ProblemHost
    {
    public:
        virtual ~ProblemHost() = default;
        // The open files' as typed (bob, libclang), then the last build's; at most `max`. Any thread.
        virtual std::vector<Problem> problems(std::size_t max, bool notes) = 0;
    };

    class OutputHost
    {
    public:
        virtual ~OutputHost() = default;
        // The end of the Output panel's IDE tab.
        virtual std::string output(std::size_t maxChars) = 0;
    };

    struct BuildState
    {
        bool running = false;
        std::string action;   // Configure | Build | Rebuild | Clean: the running one, else the last one
        std::string preset;   // the one it ran on
        std::string selected;
        std::string host;     // the remote host the user builds on; empty: this computer
        std::string buildDir; // on that host
        std::string target;   // empty: all
        bool hasRun = false;  // an action has finished since the folder was opened: the next four are about it
        bool succeeded = false;
        bool cancelled = false;
        int exitCode = 0;
        double seconds = 0.0;
        std::size_t errors = 0;
        std::size_t warnings = 0;
        std::string summary;
    };

    struct BuildPreset
    {
        std::string id;
        std::string name;
        std::string buildDir;
        // CMake's only.
        std::string configurePreset;
        std::string buildPreset;
        std::string generator;
        bool builtIn = false;
    };

    struct BuildTarget
    {
        std::string name;
        std::string type;
        std::string kind;
        std::string artifact;   // the built file; empty for none
    };

    struct BuildSetup
    {
        std::string folder;
        std::string kind;   // cmake, bob, ...; empty: nothing to build
        std::string selected;
        std::string selectedTarget;   // empty: all
        std::string note;
        std::vector<BuildPreset> presets;
        std::vector<BuildTarget> targets;   // the selected preset's, once it is configured
        std::vector<std::string> errors;
    };

    struct BuildLines
    {
        std::string text;
        std::size_t skipped = 0;   // lines before it that were left out
    };

    class BuildHost
    {
    public:
        virtual ~BuildHost() = default;
        // Any thread.
        virtual BuildState buildState() = 0;
        virtual BuildSetup buildSetup() = 0;
        virtual BuildLines buildOutput(std::size_t maxLines) = 0;   // the end of the running or last action's
        // Any thread but the main one. False when it still runs after `seconds`.
        virtual bool waitForBuild(long long seconds) = 0;
        virtual void cancelBuild() = 0;   // any thread; does not wait
        // Empty: left as it is.
        virtual void selectBuild(const std::string& preset, const std::string& target) = 0;
        // Saves the documents and starts configure, build, rebuild or clean. An empty preset or target: the selected one.
        virtual void startBuild(const std::string& action, const std::string& preset, const std::string& target) = 0;
    };

    struct CMakeEdit
    {
        enum class Kind
        {
            AddSource,
            RemoveSource,
            AddLink,
            RemoveLink
        };
        Kind kind = Kind::AddSource;
        std::string target;
        std::string item;    // a source file, or what is linked
        std::string scope;   // links: private (the default), public or interface
    };

    struct CMakeEditResult
    {
        std::string status;     // changed | unchanged | refused
        bool applied = false;
        std::string reason;     // why it is not changed, or not applied
        std::string file;
        std::size_t line = 0;   // 0: none
        bool open = false;      // the file is open in a tab
        std::wstring before;    // status changed: the file's text, and as the edit makes it
        std::wstring after;
    };

    class CMakeHost
    {
    public:
        virtual ~CMakeHost() = default;
        // A target's declaration, sources and links: a JSON object, as the cmake_target tool describes it.
        virtual std::string cmakeTarget(const std::string& name) = 0;
        // Not configured again. dryRun: nothing is written.
        virtual CMakeEditResult editCMake(const CMakeEdit& edit, bool dryRun) = 0;
    };

    // A file an edit changed: its text before and after.
    struct FileEdit
    {
        std::string path;
        std::wstring before;
        std::wstring after;
        bool wasDirty = false;   // it had unsaved edits before
        bool created = false;    // there was no such file
        std::string madeFolder;  // created: the outermost folder made for it; empty for none
    };

    struct NewFileSpec
    {
        static constexpr const char* kAutoTarget = "auto";
        std::string path;     // absolute, or below the open folder; its folder exists. Without an extension the kind gives it one
        std::string kind;     // pair (.h and .cpp), header, source, newui, json5, markdown or plain; empty: what the extension says
        std::string target;   // the CMake target that gets the .cpp; "auto": the one New File suggests, which has files in that
                              // folder already, if any; empty: none
    };

    struct NewTargetSpec
    {
        std::string kind;     // CMake: executable, static, shared, googletest; bob: exe, windows, uefi, lib, dll, bobdll
        std::string name;
        std::string folder;   // absolute, or below the open folder: a CMake target's own folder, named after it, is made in it, and
                              // a bob target's main file. Empty: beside the project's others of that kind
        // CMake: instead of the starter files. A path below the target's folder is a new file; an absolute one, in the project,
        // may be there already.
        std::vector<std::string> sources;
        std::vector<std::string> links;   // CMake: targets and libraries; bob: modules to import
    };

    struct NewProjectSpec
    {
        std::string projectTemplate;   // a ProjectTemplateInfo's id, or its name when only one has it
        std::string name;
        std::string folder;            // absolute and there: the project's own folder, named after it, is made in it
        std::vector<std::pair<std::string, bool>> options;         // by id; not named: off
        std::vector<std::pair<std::string, std::string>> fields;   // by id; not named: the default; empty: none
        bool open = true;        // in this window, instead of the open folder
        bool configure = true;   // with `open`, for a CMake project
    };

    struct ProjectTemplateOption
    {
        std::string id;
        std::string label;
    };

    struct ProjectTemplateField
    {
        std::string id;
        std::string label;
        std::string value;   // the default: the named folder (Options, Tools and Directories) of that id; empty for none
    };

    struct ProjectTemplateInfo
    {
        std::string id;
        std::string name;
        std::string description;
        std::vector<ProjectTemplateOption> options;
        std::vector<ProjectTemplateField> fields;
    };

    // New files, a new target or a new project: as planned, or as made.
    struct CreateResult
    {
        bool applied = false;           // false: a dry run, a question without its yes, or the user kept the open folder
        std::vector<FileEdit> files;    // the new ones, then the changed ones
        std::string open;               // the file shown after
        std::string target;             // the one added, or that gets the new file; empty for none
        std::string folder;             // newProject: the project's
        std::string question;           // for the user to say yes to first
        bool configuring = false;       // CMake was started
        std::string note;               // what was not done, and why
        std::string summary;            // what was done, for the status bar
    };

    // New File, Add Target and New Project (docs/ide-plan.md): the dialogs call these too. Nothing is ever overwritten.
    class CreateHost
    {
    public:
        virtual ~CreateHost() = default;
        // Written, added to the target, opened; configured when a target changed.
        virtual CreateResult newFile(const NewFileSpec& spec, bool dryRun) = 0;
        // All or nothing. A plan with a question is carried out only when `yes`.
        virtual CreateResult addTarget(const NewTargetSpec& spec, bool dryRun, bool yes) = 0;
        // The shipped templates and the user's own, never the open folder's.
        virtual std::vector<ProjectTemplateInfo> templates() = 0;
        virtual CreateResult newProject(const NewProjectSpec& spec, bool dryRun) = 0;
    };

    struct DiagramEditResult
    {
        std::vector<std::string> classes;   // the ones on the diagram now
        FileEdit edit;
    };

    struct ClassEditResult
    {
        unsigned long long id = 0;             // for classChecks()
        std::string undo;                      // the undo step's label
        std::vector<std::string> operations;   // what each did, in words
        std::vector<std::string> files;
    };

    struct ClassChecks
    {
        bool running = false;
        std::vector<Problem> problems;
    };

    // The class model and edits. Its trees are JSON objects, as the class_* tools describe them.
    class ClassHost
    {
    public:
        virtual ~ClassHost() = default;
        virtual std::string findClasses(const std::string& filter, std::size_t limit) = 0;
        virtual std::string classInfo(const std::string& name, bool inherited) = 0;
        virtual std::string classRelations(const std::string& name, std::size_t depth) = 0;
        // `request`: {"operations":[...]}, as class_edit's. All or nothing, one undo step that says `who` made it.
        virtual ClassEditResult editClasses(const std::string& request, const std::string& who) = 0;
        // What the edit's checks (it still compiles, ...) found so far.
        virtual ClassChecks classChecks(unsigned long long id) = 0;
        // `operations`: a JSON array, as the diagram_edit tool's. All or nothing. Opens the .ctdiagram.
        virtual DiagramEditResult editDiagram(const std::string& path, const std::string& operations) = 0;
    };

    // A place in a C++ or bob file, open or not: a line and column (1-based, in characters), or a name in it (the first
    // place it is a symbol, on `line` when that is given).
    struct SymbolQuery
    {
        std::string path;   // absolute, or relative to the open folder
        std::size_t line = 0;
        std::size_t column = 0;
        std::string name;
    };

    struct SymbolRenameResult
    {
        ClassEditResult edit;             // its id is for ClassHost::classChecks()
        std::vector<std::string> notes;   // what stays as it is and may need a look
    };

    // Find in Files, in the open folder; documents that are open as they are in their editors.
    struct TextSearch
    {
        std::string text;
        bool matchCase = false;
        bool wholeWord = false;
        bool regex = false;          // ECMAScript, a line at a time
        std::string files;           // "*.h; *.cpp; !tests/**"; "": all
        std::size_t limit = 200;     // matches listed, SymbolHost::kMaxListed at most
    };

    // Find References and Rename, Go to Symbol in Workspace, Find in Files. A question is asked, then waited for off the main thread with symbolReady().
    class SymbolHost
    {
    public:
        static constexpr std::size_t kMaxListed = 500;

        virtual ~SymbolHost() = default;
        virtual unsigned long long startReferences(const SymbolQuery& query) = 0;
        virtual unsigned long long startRename(const SymbolQuery& query, const std::string& newName) = 0;
        // The folder's symbols whose name fits `query` as Ctrl+T matches it, the best first, `limit` at most.
        virtual unsigned long long startWorkspaceSymbols(const std::string& query, std::size_t limit) = 0;
        virtual unsigned long long startFileSearch(const TextSearch& search) = 0;
        virtual bool symbolReady(unsigned long long id) = 0;
        // The answer, once: a JSON object, as the find_references, workspace_symbols or search_files tool's.
        virtual std::string answer(unsigned long long id) = 0;
        // Applies the rename worked out: one undo step that says `who` made it, under the open folder only.
        virtual SymbolRenameResult applyRename(unsigned long long id, const std::string& who) = 0;
    };

    struct GitQuery
    {
        enum class Kind
        {
            Status,
            Diff,
            Log,
            Blame,
            Commit
        };
        Kind kind = Kind::Status;
        std::string path;        // absolute, or relative to the open folder; empty: all of the folder
        bool staged = false;     // Diff: the staging area against the last commit, else the files against the staging area
        std::size_t count = 20;  // Log
        std::size_t line = 0;    // Blame
        std::string message;     // Commit
        bool all = false;        // Commit: every change in the folder, untracked files too, not only what is staged
        std::size_t maxChars = 60000;   // Diff
    };

    // What a commit would have in it, for the question about it.
    struct GitCommitPlan
    {
        std::string branch;
        std::vector<std::string> files;   // "modified src/a.cpp"
    };

    // git in the open folder. A question is asked, then waited for off the main thread with gitReady(). Nothing here talks to a
    // remote or changes branches.
    class GitHost
    {
    public:
        virtual ~GitHost() = default;
        virtual unsigned long long startGit(const GitQuery& query) = 0;
        virtual bool gitReady(unsigned long long id) = 0;
        // The answer, once: a JSON object, as the git_* tool's.
        virtual std::string gitAnswer(unsigned long long id) = 0;
        // Throws HostError when it can't be made.
        virtual GitCommitPlan commitPlan(const std::string& message, bool all) = 0;
    };

    struct DesignQuery
    {
        static constexpr std::size_t kMaxChars = 60000;   // unless asked otherwise
        std::string path;        // here and below: the .newui open in a Designer tab; empty: the active one, else the only one
        std::string component;   // empty: all of them
        bool allProperties = false;   // the ones at their defaults too
        std::size_t maxChars = kMaxChars;
    };

    struct DesignEditResult
    {
        std::string path;
        std::string undo;                 // the undo step's label
        std::vector<std::string> added;   // the names of what was added
        FileEdit edit;
    };

    struct DesignWiring
    {
        std::string path;
        std::string component;
        std::string delegate;
        std::string handler;   // empty: on<Component><Event>
        bool reuse = false;    // an existing handler of that name
    };

    struct DesignWireResult
    {
        std::string path;
        std::string handler;
        std::string descriptor;   // as the .newui has it
        FileEdit header;          // the controller's
        FileEdit design;
    };

    struct DesignControllerResult
    {
        std::string path;
        std::string component;   // the controller's name in the design
        bool created = false;    // the header; else it already defined the class
        FileEdit header;
        FileEdit design;
    };

    struct DesignFiles
    {
        std::string design;
        std::string header;   // the controller's; empty when there is none, or it is not on this computer
    };

    // The design in a Designer tab, changed through the Designer's own undoable steps, not saved. Its trees are JSON objects, as
    // the designer_* tools describe them. Never reads or writes a controller header that is not on this computer.
    class DesignerHost
    {
    public:
        virtual ~DesignerHost() = default;
        virtual std::string designState(const DesignQuery& query) = 0;
        // The Toolbox and the layouts, or one class's properties and delegates.
        virtual std::string designClasses(const std::string& path, const std::string& className) = 0;
        // `operations`: a JSON array, as designer_edit's. All or nothing, one undo step "<who>: <description>".
        virtual DesignEditResult editDesign(const std::string& path, const std::string& operations, const std::string& description,
                                            const std::string& who) = 0;
        virtual DesignWireResult wireDesign(const DesignWiring& wiring) = 0;
        // header: relative to the .newui's folder; empty: <className>.h.
        virtual DesignControllerResult createDesignController(const std::string& path, const std::string& className, const std::string& header) = 0;
        // What an edit would change. header: the one asked for; empty: the design's controller's.
        virtual DesignFiles designFiles(const std::string& path, const std::string& header) = 0;
    };

    struct DebugStart
    {
        std::string exe;   // empty: as F5, the selected target, built first
        std::string arguments;
        std::string folder;   // to run in; empty: the program's
    };

    // The debugger the Debug panel shows. MCP's debug_* tools go to the same dbg::DebugService commands.
    class DebuggerHost
    {
    public:
        virtual ~DebuggerHost() = default;
        // Doesn't wait: debug_status says "launching" until the program runs.
        virtual void startDebugging(const DebugStart& start) = 0;
        // Why the last start ended without a program to debug (the build failed, ...); empty when it didn't.
        virtual std::string debugStartError() = 0;
        // A debug_* command and its arguments, a JSON object. Never waits for the program: one that moves it answers "running".
        // Returns the command's JSON object.
        virtual std::string debugCommand(const std::string& name, const std::string& arguments) = 0;
    };

    // Told what a script does, not what MCP does: a run's edits become one undo step (Edit > Undo Last Class Edit).
    class ScriptUndoHost
    {
    public:
        virtual ~ScriptUndoHost() = default;
        virtual void scriptStarting(const std::string& code) = 0;
        virtual void scriptEdited(const FileEdit& edit) = 0;
        // The class edit just made was the script's. Returns its id from now on.
        virtual unsigned long long scriptEditedClasses() = 0;
    };

    // Where the debugger stopped.
    struct DebugStop
    {
        std::string reason;
        std::string file;   // empty when the place has no source
        std::size_t line = 0;
        std::string function;
    };

    // The Performance panel's numbers: the program that was started last. Main thread.
    class UsageHost
    {
    public:
        virtual ~UsageHost() = default;
        static constexpr std::size_t kDefaultPoints = 60;
        static constexpr std::size_t kMostPoints = 500;
        // A JSON object, as the usage_report tool's; the run in `points` steps at most.
        virtual std::string usageReport(std::size_t points) = 0;
    };

    // Something that happened in the IDE, for codetools.on()'s handlers. Its value is build, stop or else path.
    struct ScriptEvent
    {
        std::string name;   // file_saved, build_finished, debugger_stopped, folder_opened
        std::string path;
        std::optional<BuildState> build;
        std::optional<DebugStop> stop;
    };
    // Whether a script has a handler for it. Any thread.
    bool scriptListensTo(const std::string& event);

    // A handler given to codetools.on(), and who gave it.
    struct ScriptHandler
    {
        unsigned long long id = 0;
        std::string event;
        std::string function;         // its name
        std::string file;             // the script file that added it; empty for the console
        bool fromMcp = false;         // by a run_script run: gone when that run ends
        unsigned long long run = 0;   // the run that added it

        std::string source() const { return fromMcp ? "run_script" : file.empty() ? "console" : file; }
    };
    // In the order they were added; removing never waits for a script that runs. Any thread.
    std::vector<ScriptHandler> scriptHandlers();
    std::size_t removeScriptHandlers(const std::function<bool(const ScriptHandler&)>& which);
    // Another number each time the list changes.
    unsigned long long scriptHandlersVersion();

    // A .py file and its text.
    struct ScriptFile
    {
        std::string path;
        std::string text;
    };

    struct ScriptRun
    {
        unsigned long long id = 0;
        std::string file;
        bool running = false;
        bool succeeded = false;
        bool cancelled = false;
        std::string output;   // so far, while it runs
        std::string error;
    };

    // Running script files, for MCP.
    class ScriptHost
    {
    public:
        virtual ~ScriptHost() = default;
        virtual bool scriptRunning() = 0;   // any script, the console's included
        // Runs `source`, the text of the file `path`, in the background; returns the run's id. Of the script's own folder it can
        // import `modules` only, with exactly those texts, and the event handlers it adds go when it ends.
        virtual unsigned long long startScript(const std::string& path, const std::string& source, const std::vector<std::string>& arguments,
                                               const std::vector<ScriptFile>& modules) = 0;
        // Nothing for a run whose result is no longer kept: only the last script file's is.
        virtual std::optional<ScriptRun> scriptRun(unsigned long long id) = 0;
        // Asks that run to stop; nothing when it is over.
        virtual void cancelScript(unsigned long long id) = 0;
    };

    // A command as it would run, for the user to be asked about.
    struct TerminalPlan
    {
        std::string command;
        std::string profile;       // as the IDE spells it
        std::string folder;
        std::string program;       // the .exe it starts, when it is a plain command that needs no shell; else empty
        bool withoutShell = false;           // start `program` itself: what the user always allows must not be read by a shell
        std::size_t timeoutSeconds = 0;      // 0: none
    };

    struct TerminalRun
    {
        unsigned long long id = 0;
        std::string command;
        std::string profile;
        std::string folder;
        bool running = false;   // until the files it changed are known too
        int exitCode = 0;
        std::string stopped;    // why it did not end by itself: "cancelled", "timed out" or "stopped by the user"
    };

    // Commands in the Terminal panel's Claude tab, one at a time, for MCP. Main thread, unless said otherwise.
    class TerminalHost
    {
    public:
        virtual ~TerminalHost() = default;
        // Gets what a profile needs, which can take seconds (Visual Studio's environment). Any thread; call it before the others.
        virtual void prepareProfile(const std::string& profile) = 0;
        // `profile` empty: PowerShell. Throws for one that can't take a command, while a command runs, and with no local folder open.
        virtual TerminalPlan planCommand(const std::string& command, const std::string& profile) = 0;
        // Returns the run's id. Throws when the plan no longer holds (another folder is open) or it can't be started.
        virtual unsigned long long startCommand(const TerminalPlan& plan) = 0;
        // Nothing for a run that is no longer kept: only the last one is.
        virtual std::optional<TerminalRun> commandRun(unsigned long long id) = 0;
        // What it has written, as the terminal shows it; its first lines are gone when `cut`.
        virtual std::string commandOutput(unsigned long long id, bool& cut) = 0;
        // Ends that command and all it started; nothing when it is over.
        virtual void cancelCommand(unsigned long long id) = 0;
    };

    struct ProfileQuery
    {
        enum class Kind
        {
            List,
            Report
        };
        Kind kind = Kind::List;
        // Report
        std::string profile;                // a name from the list, or a .ctprofile in the open folder; empty: the newest kept one
        std::string function;               // empty: the whole program
        std::optional<double> fromSeconds;  // a part of the recording
        std::optional<double> toSeconds;
        bool system = false;                // system code on its own, not as time of what called it
        std::size_t rows = 20;              // of each list
    };

    struct ProfileStart
    {
        std::string target;     // of the open folder; empty: the selected one
        bool anyway = false;    // also a build whose numbers would mislead
        bool client = false;    // for an MCP client
    };

    // A recording: one that is asked for, being made, or made.
    struct ProfileRecording
    {
        unsigned long long id = 0;   // 0: there is none
        std::string state;           // building, starting, recording, finishing; then done or failed
        bool running = false;        // not done or failed yet
        bool client = false;         // as ProfileStart::client
        std::string program;         // its file name, once it is known
        std::string profile;         // done: the name of the kept profile
        std::string error;           // failed: why
    };

    // The CPU profiles of the open folder. A question is asked, then waited for off the main thread with profileReady(). A recording is
    // started without any dialog, one at a time; its end is waited for with profileRecording().
    class ProfileHost
    {
    public:
        virtual ~ProfileHost() = default;
        virtual unsigned long long startProfileQuery(const ProfileQuery& query) = 0;
        virtual bool profileReady(unsigned long long id) = 0;
        // The answer, once: a JSON object, as the profile_* tool's.
        virtual std::string profileAnswer(unsigned long long id) = 0;
        // Builds a target and records it from its first instruction to its end. Returns its id; throws when it can't, or when the build would
        // mislead and `anyway` isn't set.
        virtual unsigned long long startProfiling(const ProfileStart& start) = 0;
        // Ends the recording that is made now, whoever started it; the program goes on. While it is built or starting, nothing is made.
        virtual void stopProfiling() = 0;
        // 0: the one that is made now, else the last one. Throws for an id that is no longer known.
        virtual ProfileRecording profileRecording(unsigned long long id) = 0;
    };

    // The IDE's hosts; whoever fills this in keeps them alive while it is used.
    struct IdeHosts
    {
        DocumentHost* documents = nullptr;
        CommandHost* commands = nullptr;
        ProblemHost* problems = nullptr;
        OutputHost* output = nullptr;
        BuildHost* build = nullptr;
        CMakeHost* cmake = nullptr;
        ClassHost* classes = nullptr;
        SymbolHost* symbols = nullptr;
        GitHost* git = nullptr;
        ScriptUndoHost* undo = nullptr;
        ScriptHost* scripts = nullptr;
        DesignerHost* designer = nullptr;
        DebuggerHost* debugger = nullptr;
        CreateHost* create = nullptr;
        TerminalHost* terminal = nullptr;
        ProfileHost* profiles = nullptr;
        UsageHost* usage = nullptr;
    };

    // What the `codetools` module's calls go to; {} takes them away again (a script's calls then raise codetools.Error).
    // Main thread.
    void setIdeHosts(const IdeHosts& hosts);
}
