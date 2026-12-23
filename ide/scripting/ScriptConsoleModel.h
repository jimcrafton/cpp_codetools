#pragma once

#include <scripting/scriptconsole.h>

#include <newui/models.h>
#include <newui/runloop.h>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // The Python console: the interpreter, what was run in it and what that printed. Python starts with the first line that is
    // run; when it cannot, the text says why. Scripts run in the background. onChanged: text() or running(). UI thread only.
    // Base: newui::Model. Owner: ScriptingController (createOwned).
    class ScriptConsoleModel : public newui::Model, private scripting::ScriptConsoleHost
    {
    public:
        static constexpr std::size_t kMaxText = 128u << 10;   // of the finished runs' text, the end that is kept
        static constexpr std::chrono::milliseconds kRefresh{100};

        explicit ScriptConsoleModel(std::filesystem::path pythonHome);

        // Runs `code` as if typed. False for blank code, while a script runs, and when Python cannot start.
        bool execute(const std::string& code);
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
        void append(const std::string& text);
        std::string status() const;
        void refresh();
        void stopTimer();

        std::filesystem::path pythonHome_;
        std::string finished_;
        std::string shown_;                     // text() as onChanged last told it
        std::vector<std::string> history_;
        std::size_t recallAt_ = 0;
        bool running_ = false;
        bool cancelling_ = false;
        bool closed_ = false;
        newui::RunLoop* loop_ = nullptr;        // the UI thread's
        newui::RunLoop::TimerHandle timer_ = newui::RunLoop::kInvalidTimerHandle;
        std::unique_ptr<scripting::ScriptConsole> console_;   // null until the first run; not a component
    };
}
