#include "HostTerminalSource.h"

#include <utility>

namespace codetools
{
    HostTerminalSource::HostTerminalSource(std::shared_ptr<remote::HostTerminal> terminal) : terminal_(std::move(terminal))
    {
    }

    HostTerminalSource::~HostTerminalSource()
    {
        terminal_->close();
    }

    bool HostTerminalSource::start(TerminalSize size, BytesHandler onBytes, ExitHandler onExit, std::string&)
    {
        terminal_->show({ size.columns, size.rows }, std::move(onBytes), std::move(onExit));
        return true;
    }

    void HostTerminalSource::write(std::string_view bytes)
    {
        terminal_->type(bytes);
    }

    void HostTerminalSource::resize(TerminalSize size)
    {
        terminal_->resize({ size.columns, size.rows });
    }

    void HostTerminalSource::close()
    {
        terminal_->close();
    }
}
