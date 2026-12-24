#pragma once

#include <scripting/scriptconsole.h>

#include <newui/models.h>
#include <newui/runloop.h>

#include <cstddef>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // The Python console: the interpreter, what was run in it and what that printed. Python starts with the first line that is
    // run; when it cannot, the text says why. Scripts run in the background. onChanged: text(), running() or handlers(). UI
    // thread only.
    // Base: newui::Model. Owner: ScriptingController (createOwned).
    class ScriptConsoleModel : public newui::Model, private scripting::ScriptConsoleHost
    {
    public:
        static constexpr std::size_t kMaxText = 128u << 10;   // of the finished runs' text, the end that is kept
        static constexpr std::chrono::milliseconds kRefresh{100};
        static constexpr std::size_t kMaxWaiting = 100;   // events, while a script runs; the oldest go first

        explicit ScriptConsoleModel(std::filesystem::path pythonHome);

        // Runs `code` as if typed. False for blank code, while a script runs, and when Python cannot start.
        bool execute(const std::string& code);
        // Runs a file's text as Python runs a script; context.file is its absolute path. Returns the run's id, or 0 as
        // execute()'s false.
        unsigned long long runFile(const std::string& source, const scripting::ScriptContext& context);
        // The last file run, when it is `id`.
        std::optional<scripting::ScriptRun> fileRun(unsigned long long id) const;
        // Something happened: the scripts' handlers for it run once no script does. Nothing when there are none.
        void raise(const scripting::ScriptEvent& event);
        // The event whose handlers run now; empty when none do.
        const std::string& handling() const { return handling_; }
        // What scripts gave codetools.on().
        std::vector<scripting::ScriptHandler> handlers() const { return scripting::scriptHandlers(); }
        // Removes the ones `which` picks, also while a script runs.
        void removeHandlers(const std::function<bool(const scripting::ScriptHandler&)>& which);
        // Asks the running script to stop.
        void cancel();
        bool running() const { return running_; }
        // The transcript, UTF-8: each run's code, what it printed, its error; for one that runs, how it is doing.
        std::string text() const;
        // The line run before (-1) or after (+1) the one last recalled; empty past the last, nothing before the first.
        std::optional<std::string> recall(int direction);
        // Stops the script and Python for good (the window is closing).
        void shutdown();

        newui::Delegate<ScriptConsoleModel, const scripting::ScriptResult&> onFinished;

    protected:
        void beforeDestruction() override;

    private:
        void postToMainThread(std::function<void()> task) override;   // any thread
        void scriptFinished(const scripting::ScriptResult& result) override;

        bool start();
        void started();   // a run is under way
        void postNextEvent();
        void append(const std::string& text);
        std::string status() const;
        void refresh();
        void stopTimer();

        std::filesystem::path pythonHome_;
        std::string finished_;
        std::string shown_;                     // text() as onChanged last told it
        unsigned long long handlersShown_ = 0;   // likewise: scriptHandlersVersion()
        std::vector<std::string> history_;
        std::size_t recallAt_ = 0;
        std::deque<scripting::ScriptEvent> waiting_;
        std::string handling_;
        scripting::ScriptRun fileRun_;          // the last one; its output only once it is over
        bool running_ = false;
        bool cancelling_ = false;
        bool closed_ = false;
        newui::RunLoop* loop_ = nullptr;        // the UI thread's
        newui::RunLoop::TimerHandle timer_ = newui::RunLoop::kInvalidTimerHandle;
        std::unique_ptr<scripting::ScriptConsole> console_;   // null until the first run; not a component
    };
}
