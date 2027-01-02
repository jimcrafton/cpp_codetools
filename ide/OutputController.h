#pragma once

#include "IdeContext.h"

#include <newui/controllers.h>
#include <newui/delegate.h>

#include <cstddef>
#include <string>

namespace newui
{
    class ScrollView;
    class SegmentedControl;
    class TextControl;
}

namespace codetools
{
    // The "output" panel (outputpanel.newui). Its IDE tab has the editors' and services' log lines (Logging.h) and whatever the
    // shell writes with append(); its Program tab, what a program run with Ctrl+F5 prints.
    class OutputController : public newui::Controller
    {
    public:
        static constexpr int kFlushMs = 100;
        static constexpr std::size_t kMaxChars = 1u << 20;   // older text is dropped past this (each tab)
        static constexpr std::size_t kIdeTab = 0;
        static constexpr std::size_t kProgramTab = 1;

        OutputController();

        // Adds the panel and becomes the log sink.
        void bind(IdeContext& context);
        // Starts moving queued log lines into the panel (needs the run loop).
        void start();
        // One line; any thread.
        static void append(const std::string& line);
        // One line for the Program tab; any thread.
        static void appendProgram(const std::string& line);
        void clearProgram();
        // Brings the panel up with the Program tab.
        void showProgram();
        // The Program tab is the one the panel has when it is next looked at.
        void selectProgram();
        // Lines that were added to the Program tab; `first` counts those since clearProgram() (0: the command line).
        newui::Delegate<OutputController, const std::wstring&, std::size_t> onProgramLines;
        // Brings that line of the Program tab up, selected; only the tab when it has been dropped.
        void showProgramLine(std::size_t line);
        // The last maxChars characters of the IDE tab (lines still queued are moved in first).
        std::string tail(std::size_t maxChars);

    protected:
        void beforeDestruction() override;

    private:
        void flush();
        static std::size_t appendTo(newui::TextControl& view, const std::wstring& lines);   // how many were dropped for them
        void selectTab();

        IdeContext* context_ = nullptr;
        std::size_t programLines_ = 0;     // since clearProgram()
        std::size_t programDropped_ = 0;   // the first of them, no longer in the tab
        // Owned by the panel's view tree.
        newui::SegmentedControl* tabs_ = nullptr;
        newui::ScrollView* textScroll_ = nullptr;
        newui::ScrollView* programScroll_ = nullptr;
        newui::TextControl* text_ = nullptr;
        newui::TextControl* program_ = nullptr;
    };
}
