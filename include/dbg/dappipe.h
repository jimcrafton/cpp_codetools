// The standard input and output of a debugger that speaks DAP (lldb-dap, gdb -i dap): on this computer or on a host (remote/debugpipe.h).
#pragma once

#include <cstddef>
#include <functional>
#include <string>

namespace dbg {

class DapPipe {
public:
    // Plain data; called on the pipe's own thread, and they must not block.
    struct Events {
        std::function<void(const char* data, std::size_t size)> data;
        std::function<void(const std::string& problem)> ended;   // the last one. problem: what is known about why
    };

    virtual ~DapPipe() = default;   // close()
    DapPipe(const DapPipe&) = delete;
    DapPipe& operator=(const DapPipe&) = delete;

    // Once. False, with `error`: the debugger can't be started, and no event comes.
    virtual bool start(Events events, std::string& error) = 0;
    // May block. False: the debugger is gone.
    virtual bool write(const std::string& data) = 0;
    // Ends the debugger and what it started. No event is running or comes after it.
    virtual void close() = 0;

protected:
    DapPipe() = default;
};

} // namespace dbg
