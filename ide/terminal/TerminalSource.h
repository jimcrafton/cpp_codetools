#pragma once

#include "TerminalSize.h"

#include <functional>
#include <string>
#include <string_view>

namespace codetools
{
    // What a TerminalModel shows: a program with a terminal, here (PtySession) or on a host (remote/HostTerminalSource.h).
    // Plain, no component; its model owns it.
    class TerminalSource
    {
    public:
        // Bytes as read; drained: nothing more was waiting. On a thread of the source's, and it may block.
        using BytesHandler = std::function<void(std::string_view bytes, bool drained)>;
        using ExitHandler = std::function<void(int exitCode)>;   // after the last bytes

        virtual ~TerminalSource() = default;   // close()
        TerminalSource(const TerminalSource&) = delete;
        TerminalSource& operator=(const TerminalSource&) = delete;

        // Once. False, with `error`: no handler is called.
        virtual bool start(TerminalSize size, BytesHandler onBytes, ExitHandler onExit, std::string& error) = 0;
        virtual void write(std::string_view bytes) = 0;
        virtual void resize(TerminalSize size) = 0;
        // Ends the program and waits for the exit handler. Not from a handler.
        virtual void close() = 0;

    protected:
        TerminalSource() = default;
    };
}
