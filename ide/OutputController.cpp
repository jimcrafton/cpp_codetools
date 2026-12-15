#include "OutputController.h"

#include <Logging.h>

#include <newui/controls.h>
#include <newui/dockcontroller.h>
#include <newui/fontmanager.h>
#include <newui/layout.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <mutex>

namespace codetools
{
    namespace
    {
        // Lines from any thread, waiting for the panel's next flush.
        std::mutex g_pendingMutex;
        std::wstring g_pending;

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

    void OutputController::bind(IdeContext& context)
    {
        auto* panel = new newui::Panel("output", "Output", newui::PanelBody::Fill);
        // A TextControl has no scrollbar of its own.
        auto* scroll = new newui::ScrollView();
        scroll->setName("outputScroll");
        scroll->vBar()->useFluentStyle(true);
        scroll->hBar()->useFluentStyle(true);
        scroll->setVisible(true);
        scroll->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        panel->body().addChild(scroll);
        text_ = new newui::TextControl();
        text_->setName("outputText");
        text_->setVisible(true);
        text_->setFont(newui::FontManager::monospaceFont(12.0f));
        text_->inputTraits().setReadOnly(true);
        scroll->addChild(text_);
        newui::PanelSpec spec;
        spec.id = "output";
        spec.title = "Output";
        spec.side = newui::DockSide::Bottom;
        spec.panel = panel;
        context.docks->add(spec);
        CodeToolsVsix::setManagedLogSink(&logSink);
    }

    void OutputController::start()
    {
        newui::RunLoop::current().postDelayed(this, std::chrono::milliseconds(kFlushMs), [this]() {
            flush();
            return false;   // repeats
        });
    }

    void OutputController::flush()
    {
        CodeToolsVsix::flushQueuedLogs();
        std::wstring lines;
        {
            std::lock_guard<std::mutex> lock(g_pendingMutex);
            lines.swap(g_pending);
        }
        if (lines.empty() || text_ == nullptr)
        {
            return;
        }
        std::wstring text = text_->text() + lines;
        if (text.size() > kMaxChars)
        {
            const std::size_t cut = text.find(L'\n', text.size() - kMaxChars);
            text.erase(0, cut == std::wstring::npos ? text.size() - kMaxChars : cut + 1);
        }
        text_->inputTraits().setReadOnly(false);
        text_->setText(text);
        text_->inputTraits().setReadOnly(true);
        text_->caret().setPosition(newui::text::TextPosition(text.size()));
    }

    std::string OutputController::tail(std::size_t maxChars)
    {
        flush();
        if (text_ == nullptr)
        {
            return std::string();
        }
        const std::wstring& text = text_->text();
        return newui::wideToUtf8(text.size() > maxChars ? text.substr(text.size() - maxChars) : text);
    }

    void OutputController::beforeDestruction()
    {
        CodeToolsVsix::setManagedLogSink(nullptr);
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
        text_ = nullptr;
        newui::Controller::beforeDestruction();
    }
}
