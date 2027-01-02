#include "OutputController.h"

#include <Logging.h>

#include <cpptools/log.h>
#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/dockcontroller.h>
#include <newui/fontmanager.h>
#include <newui/layout.h>
#include <newui/runloop.h>
#include <newui/segmentedcontrol.h>
#include <newui/utils.h>

#include <algorithm>
#include <mutex>

namespace codetools
{
    namespace
    {
        // Lines from any thread, waiting for the panel's next flush.
        std::mutex g_pendingMutex;
        std::wstring g_pending;
        std::wstring g_pendingProgram;

        const wchar_t* severityTag(cpptools::Severity severity)
        {
            switch (severity)
            {
            case cpptools::Severity::Error:
            case cpptools::Severity::Fatal:
                return L"error: ";
            case cpptools::Severity::Warning:
                return L"warning: ";
            default:
                return L"";
            }
        }

        void __stdcall logSink(cpptools::Severity severity, const wchar_t* message, std::size_t length)
        {
            std::lock_guard<std::mutex> lock(g_pendingMutex);
            g_pending += severityTag(severity);
            g_pending.append(message, length);
            g_pending += L'\n';
        }
    }

    OutputController::OutputController() = default;

    void OutputController::append(const std::string& line)
    {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        g_pending += newui::utf8ToWide(line);
        g_pending += L'\n';
    }

    void OutputController::appendProgram(const std::string& line)
    {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        g_pendingProgram += newui::utf8ToWide(line);
        g_pendingProgram += L'\n';
        if (g_pendingProgram.size() > 2 * kMaxChars)   // a program printing faster than the panel takes it
        {
            g_pendingProgram.erase(0, g_pendingProgram.size() - kMaxChars);
        }
    }

    void OutputController::bind(IdeContext& context)
    {
        context_ = &context;
        auto* panel = new newui::Panel("output", "Output", newui::PanelBody::Fill);
        newui::View* loaded = newui::Bundle::instance().loadView("outputpanel");
        if (auto* body = dynamic_cast<newui::SubView*>(loaded))
        {
            body->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
            panel->body().addChild(body);
            tabs_ = body->findView<newui::SegmentedControl>("outputTabs");
            textScroll_ = body->findView<newui::ScrollView>("outputScroll");
            programScroll_ = body->findView<newui::ScrollView>("programScroll");
            text_ = body->findView<newui::TextControl>("outputText");
            program_ = body->findView<newui::TextControl>("programText");
        }
        for (newui::ScrollView* scroll : {textScroll_, programScroll_})
        {
            if (scroll != nullptr)
            {
                scroll->vBar()->useFluentStyle(true);
                scroll->hBar()->useFluentStyle(true);
            }
        }
        for (newui::TextControl* text : {text_, program_})
        {
            if (text != nullptr)
            {
                text->setFont(newui::FontManager::monospaceFont(12.0f));
                text->inputTraits().setReadOnly(true);
            }
        }
        if (tabs_ != nullptr)
        {
            tabs_->onSelectionChanged.add([this](newui::SegmentedControl&) {
                selectTab();
                return newui::SyncReturn::Handled;
            });
        }
        newui::PanelSpec spec;
        spec.id = "output";
        spec.title = "Output";
        spec.side = newui::DockSide::Bottom;
        spec.panel = panel;
        context.docks->add(spec);
        CodeToolsVsix::setManagedLogSink(&logSink);
        // An editor does this too, but the index parses before the first one opens.
        cpptools::setLogSink([](cpptools::Severity severity, const std::string& message) { CodeToolsVsix::log(severity, message); });
    }

    void OutputController::start()
    {
        newui::RunLoop::current().postDelayed(this, std::chrono::milliseconds(kFlushMs), [this]() {
            flush();
            return false;   // repeats
        });
    }

    void OutputController::selectTab()
    {
        if (tabs_ == nullptr || textScroll_ == nullptr || programScroll_ == nullptr)
        {
            return;
        }
        textScroll_->setVisible(tabs_->selectedIndex() == kIdeTab);
        programScroll_->setVisible(tabs_->selectedIndex() == kProgramTab);
    }

    void OutputController::showProgram()
    {
        context_->docks->showPanel("output");
        selectProgram();
    }

    void OutputController::selectProgram()
    {
        if (tabs_ != nullptr)
        {
            tabs_->setSelectedIndex(kProgramTab);
            selectTab();
        }
    }

    void OutputController::clearProgram()
    {
        {
            std::lock_guard<std::mutex> lock(g_pendingMutex);
            g_pendingProgram.clear();
        }
        programLines_ = 0;
        programDropped_ = 0;
        if (program_ != nullptr)
        {
            program_->inputTraits().setReadOnly(false);
            program_->setText(u"");
            program_->inputTraits().setReadOnly(true);
        }
    }

    void OutputController::flush()
    {
        CodeToolsVsix::flushQueuedLogs();
        std::wstring lines;
        std::wstring programLines;
        {
            std::lock_guard<std::mutex> lock(g_pendingMutex);
            lines.swap(g_pending);
            programLines.swap(g_pendingProgram);
        }
        if (text_ != nullptr)
        {
            appendTo(*text_, lines);
        }
        if (program_ != nullptr)
        {
            programDropped_ += appendTo(*program_, programLines);
        }
        if (!programLines.empty())
        {
            const std::size_t first = programLines_;
            programLines_ += static_cast<std::size_t>(std::count(programLines.begin(), programLines.end(), L'\n'));
            onProgramLines(*this, programLines, first);
        }
    }

    void OutputController::showProgramLine(std::size_t line)
    {
        flush();
        showProgram();
        if (program_ == nullptr || line < programDropped_)
        {
            return;
        }
        const std::u16string& text = program_->text();
        std::size_t start = 0;
        for (std::size_t at = programDropped_; at < line && start != std::u16string::npos; ++at)
        {
            start = text.find(u'\n', start);
            start += start != std::u16string::npos ? 1 : 0;
        }
        if (start == std::u16string::npos || start >= text.size())
        {
            return;
        }
        const std::size_t end = text.find(u'\n', start);
        program_->caret().setPosition(newui::text::TextPosition(start));
        program_->selection().setRange(newui::text::TextRange(start, (end == std::u16string::npos ? text.size() : end) - start));
    }

    std::size_t OutputController::appendTo(newui::TextControl& view, const std::wstring& lines)
    {
        if (lines.empty())
        {
            return 0;
        }
        std::size_t dropped = 0;
        std::wstring text = newui::toWideString(view.text()) + lines;
        if (text.size() > kMaxChars)
        {
            const std::size_t cut = text.find(L'\n', text.size() - kMaxChars);
            const std::size_t gone = cut == std::wstring::npos ? text.size() - kMaxChars : cut + 1;
            dropped = static_cast<std::size_t>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(gone), L'\n'));
            text.erase(0, gone);
        }
        view.inputTraits().setReadOnly(false);
        view.setText(newui::fromWide(text));
        view.inputTraits().setReadOnly(true);
        view.caret().setPosition(newui::text::TextPosition(text.size()));
        return dropped;
    }

    std::string OutputController::tail(std::size_t maxChars)
    {
        flush();
        if (text_ == nullptr)
        {
            return std::string();
        }
        const std::wstring text = newui::toWideString(text_->text());
        return newui::wideToUtf8(text.size() > maxChars ? text.substr(text.size() - maxChars) : text);
    }

    void OutputController::beforeDestruction()
    {
        CodeToolsVsix::setManagedLogSink(nullptr);
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
        tabs_ = nullptr;
        textScroll_ = nullptr;
        programScroll_ = nullptr;
        text_ = nullptr;
        program_ = nullptr;
        newui::Controller::beforeDestruction();
    }
}
