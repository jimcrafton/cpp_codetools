#pragma once

#include <scripting/idehosts.h>
#include <scripting/scriptmodule.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace scripting
{
    // The folder of the running executable.
    std::filesystem::path executableDirectory();

    // Where the Python to embed lives: claude/python next to the executable (the one bundled Python, shared with the Claude
    // panel's sidecar) when it holds a standard library, otherwise `developmentHome` (the one in the build tree). Never looks
    // at the PATH, the registry or PYTHONHOME.
    std::filesystem::path findPythonHome(const std::filesystem::path& executableDir, const std::filesystem::path& developmentHome);

    // What a run is given besides its code.
    struct ScriptContext
    {
        std::vector<std::string> arguments;   // the list scripts see as `args`
        // The code is this file's text (an absolute path): it runs as Python runs a script, in a scope of its own, can import
        // the modules beside it, and its earlier run's event handlers are gone.
        std::string file;
        // A file's run that an MCP client asked for (run_script): of the script's own folder only `modules` can be imported, with
        // these texts whatever is on disk by then, and its event handlers go when it ends.
        bool fromMcp = false;
        std::vector<ScriptFile> modules;
    };

    struct ScriptResult
    {
        bool ok = true;
        // What the code printed, then the repr of its value when it was an expression that is not None. Only the end of it when
        // it is longer than ScriptConsole::kMaxOutput.
        std::string output;
        std::string error;        // the error and where, when the code raised
        bool cancelled = false;   // stopped by cancel() or the time limit (ok is false and error says so)
        bool timedOut = false;    // stopped by the time limit (cancelled is true then too)
    };

    // Where Python refuses to compile a script: 1-based lines and columns.
    struct SyntaxProblem
    {
        std::size_t line = 1;
        std::size_t column = 1;
        std::size_t endLine = 1;
        std::size_t endColumn = 1;
        std::string message;
    };

    // What a console needs from its owner to run scripts in the background.
    class ScriptConsoleHost : public ScriptMainThreadHost
    {
    public:
        // A background run ended. On the main thread, inside a task the host was given.
        virtual void scriptFinished(const ScriptResult& result) = 0;
    };

    // The embedded Python interpreter and the one scope console input runs in (names persist from one run to the next). Create
    // it on the thread that runs scripts (the main thread) and destroy it there. One per process: CPython cannot be restarted.
    //
    // Scripts run either with run(), on the calling thread, which it blocks, or with runInBackground(), on a worker thread: the
    // window stays alive, and what a script calls in the IDE runs on the main thread. From curvy.
    class ScriptConsole
    {
    public:
        static constexpr std::size_t kMaxOutput = 128u << 10;   // of a run's output, the end that is kept
        // How long the destructor waits for a background script that does not stop (it is inside a long call into C).
        static constexpr std::chrono::milliseconds kStopLimit{2000};

        // `pythonHome` is the bundled Python folder. Throws std::runtime_error when it does not start.
        explicit ScriptConsole(const std::filesystem::path& pythonHome);
        // Aborts a background script. One that does not stop in kStopLimit is left, with the interpreter, to the process's end.
        ~ScriptConsole();

        ScriptConsole(const ScriptConsole&) = delete;
        ScriptConsole& operator=(const ScriptConsole&) = delete;

        // Null for none, which is when runInBackground() is unavailable. The host outlives the console or is set to null first;
        // not while a script runs.
        void setHost(ScriptConsoleHost* host);

        // Runs `code`. Never throws for a script error. Returns a failed result at once when a background script is running.
        ScriptResult run(const std::string& code, const ScriptContext& context = {});

        // As run(), on a worker thread, and returns at once: false when one already runs or there is no host, which otherwise
        // gets the result. Main thread only.
        bool runInBackground(const std::string& code, const ScriptContext& context = {});

        // As runInBackground(), for the handlers scripts gave codetools.on() for the event.
        bool handleInBackground(const ScriptEvent& event);

        // True from the start of either kind of run until its result is ready.
        bool running() const;
        // What the running script printed so far, and what it reported with codetools.progress().
        std::string outputSoFar() const;
        ScriptProgress progress() const;

        // Cancels a background script and waits for its thread; the host does not get the result. False when it did not stop in
        // `limit`: it still runs, and nothing more can be run. Main thread only, and not from a call the script made; true when
        // no background script runs.
        bool abort(std::chrono::milliseconds limit = kStopLimit);

        // Stops the running script (from any thread; nothing when none runs) by raising codetools.Cancelled, a BaseException,
        // in it at the next Python instruction. A long call into C (time.sleep, a socket) finishes first.
        void cancel();

        // Stops a script that runs longer than this, as cancel() does. Zero, the default, means no limit. For the runs that
        // start after the call.
        void setTimeout(std::chrono::seconds limit);

        // Compiles `code` without running it and returns the first syntax error, or nothing when it compiles or a script runs.
        // Main thread only.
        std::optional<SyntaxProblem> checkSyntax(const std::string& code);

        std::string version() const;

    private:
        bool startWorker(const std::string& code, const ScriptContext& context, const std::optional<ScriptEvent>& event);

        struct Impl;
        std::shared_ptr<Impl> impl_;   // shared so a task that arrives late can see that the console is gone
    };
}
