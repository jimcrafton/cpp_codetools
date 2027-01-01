#pragma once

#include "../terminal/TerminalSource.h"

#include <remote/terminal.h>

#include <memory>

namespace codetools
{
    // A program's terminal on a host, for a tab of the Terminal panel. Plain, no component; the tab's TerminalModel owns it.
    class HostTerminalSource : public TerminalSource
    {
    public:
        explicit HostTerminalSource(std::shared_ptr<remote::HostTerminal> terminal);
        ~HostTerminalSource() override;

        bool start(TerminalSize size, BytesHandler onBytes, ExitHandler onExit, std::string& error) override;
        void write(std::string_view bytes) override;
        void resize(TerminalSize size) override;
        void close() override;

    private:
        std::shared_ptr<remote::HostTerminal> terminal_;   // shared with who starts the program: HostWorkController, or the debugger
    };
}
