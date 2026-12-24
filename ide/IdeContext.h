#pragma once

#include <scripting/idehosts.h>

#include <functional>
#include <string>

namespace newui
{
    class DockController;
    class Frame;
}

namespace codetools
{
    class CommandsController;
    class DocumentsController;
    class OutputController;

    // The shell's shared parts, handed to every feature controller's bind(). It owns nothing; the root controller fills it in
    // before any bind() runs.
    struct IdeContext
    {
        newui::Frame* frame = nullptr;
        newui::DockController* docks = nullptr;
        CommandsController* commands = nullptr;
        DocumentsController* documents = nullptr;
        OutputController* output = nullptr;
        scripting::IdeHosts hosts;   // what MCP and Python both call (ide/hosts)
        // Shows a message in the status bar.
        std::function<void(const std::string&)> status;
    };
}
