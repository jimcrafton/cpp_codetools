// A program under a pseudoconsole (ConPTY): it sees a real terminal, and what it draws arrives as raw VT bytes on a
// worker thread. The program and everything it starts share one kill-on-close job object, as build::Process's do.
// Not build::Process itself: that redirects the std handles and delivers whole lines, and a console child needs neither.
#pragma once

#include "TerminalSize.h"

#include <build/process.h>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace codetools
{
    struct PtyOptions
    {
        std::vector<std::string> args;           // args[0] is the program
        std::string rawCommandLine;              // used as is instead of args when set (cmd.exe's own quoting)
        std::filesystem::path cwd;               // empty: this process's
        std::optional<build::Environment> env;   // empty: this process's
        TerminalSize size;
    };

    class PtySession
    {
    public:
        // Bytes as read (a sequence or a UTF-8 character may be split between calls); drained: nothing more was waiting.
        using BytesHandler = std::function<void(std::string_view bytes, bool drained)>;   // reader thread
        using ExitHandler = std::function<void(int exitCode)>;                            // after the last bytes; worker thread

        PtySession() = default;
        ~PtySession();   // close()
        PtySession(const PtySession&) = delete;
        PtySession& operator=(const PtySession&) = delete;

        // False, with `error`, when it is running already or cannot be started (no handler is called then).
        bool start(const PtyOptions& options, BytesHandler onBytes, ExitHandler onExit, std::string& error);
        // Sends bytes as if typed. False once the program is gone.
        bool write(std::string_view bytes);
        // Ctrl+C, as the keyboard sends it: the console turns it into a CTRL_C_EVENT for what runs in it.
        bool interrupt() { return write("\x03"); }
        bool resize(TerminalSize size, std::string& error);
        // Ends the program and everything it started, and waits for the exit handler (exit code build::Process::kKilledExitCode).
        // Not from a handler.
        void close();
        bool running() const;

    private:
        static constexpr std::size_t kReadBytes = 16u << 10;

        struct HandleCloser
        {
            void operator()(void* handle) const;
        };
        struct PseudoConsoleCloser
        {
            void operator()(void* console) const;   // blocks until the output has been read
        };
        using Handle = std::unique_ptr<void, HandleCloser>;
        using PseudoConsole = std::unique_ptr<void, PseudoConsoleCloser>;

        static void readOutput(void* pipe, const BytesHandler& onBytes);
        void waitForExit(const ExitHandler& onExit);

        mutable std::mutex mutex_;   // console_, job_, running_
        PseudoConsole console_;
        Handle job_;
        bool running_ = false;
        std::mutex inputMutex_;      // its own: a blocked write must not stop close()
        Handle input_;
        Handle process_;             // the worker's while it runs
        Handle output_;              // the reader's while it runs
        std::thread reader_;         // joined by the worker
        std::thread worker_;
    };
}
