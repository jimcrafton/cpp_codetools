#pragma once

#include "PtySession.h"
#include "TerminalGrid.h"
#include "TerminalSource.h"

#include <newui/models.h>

#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace newui
{
    class RunLoop;
}

namespace codetools
{
    // One terminal: a shell and the screen it has drawn. Output is read on the session's thread and reaches the grid, and
    // onChanged, on the UI thread, a part at a time so a flood of it leaves the IDE usable. UI thread only.
    // Base: newui::Model. Owner: its TerminalView (createOwned).
    class TerminalModel : public newui::Model
    {
    public:
        static constexpr std::size_t kMaxPending = 1u << 20;   // unread output past this makes the program wait, as a console does
        static constexpr std::size_t kPartBytes = 128u << 10;  // taken in per turn of the run loop

        TerminalModel();

        // Starts a shell on an empty screen of options.size. False, with `error`, when one runs already or can't be started.
        bool start(const PtyOptions& options, std::string& error);
        // The same with a program from elsewhere.
        bool start(std::unique_ptr<TerminalSource> source, TerminalSize size, std::string& error);
        // Ends the shell and everything it started.
        void close();
        bool running() const { return running_; }
        const TerminalGrid& grid() const { return *grid_; }
        void resize(TerminalSize size);
        // Bytes as typed; nothing while no shell runs.
        void send(const std::string& bytes);

        // A new shell runs, on a new grid.
        newui::Delegate<TerminalModel> onStarted;
        // The shell ended: by itself, with its exit code, or by close() (build::Process::kKilledExitCode).
        newui::Delegate<TerminalModel, int> onEnded;

    protected:
        void beforeDestruction() override;

    private:
        void receive(std::string_view bytes);   // the session's thread
        void ended(int exitCode);               // the session's thread
        void post();                            // with mutex_ held
        void takePart();

        std::unique_ptr<TerminalGrid> grid_;    // a new one per shell; not a component
        bool running_ = false;
        newui::RunLoop* loop_ = nullptr;        // the UI thread's

        std::mutex mutex_;                      // the four below
        std::condition_variable room_;
        std::string pending_;
        std::optional<int> exitCode_;
        bool posted_ = false;
        bool closing_ = false;                  // what still comes is thrown away
        std::unique_ptr<TerminalSource> source_;   // the running or the last one; last: destroyed first
    };
}
