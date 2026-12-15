#pragma once

#include "IdeContext.h"

#include <newui/controllers.h>

#include <string>

namespace newui
{
    class TextControl;
}

namespace codetools
{
    // The "output" panel: the editors' and services' log lines (Logging.h), and whatever the shell writes with append().
    class OutputController : public newui::Controller
    {
    public:
        static constexpr int kFlushMs = 100;
        static constexpr std::size_t kMaxChars = 1u << 20;   // older text is dropped past this

        OutputController();

        // Adds the panel and becomes the log sink.
        void bind(IdeContext& context);
        // Starts moving queued log lines into the panel (needs the run loop).
        void start();
        // One line; any thread.
        static void append(const std::string& line);
        // The last maxChars characters shown (lines still queued are moved in first).
        std::string tail(std::size_t maxChars);

    protected:
        void beforeDestruction() override;

    private:
        void flush();

        newui::TextControl* text_ = nullptr;   // owned by the panel
    };
}
