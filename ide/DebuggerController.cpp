#include "DebuggerController.h"

#include "CommandsController.h"
#include "DocumentsController.h"
#include "OutputController.h"

#include <CppEditor.h>
#include <DebugPanels.h>

#include <newui/dockcontroller.h>
#include <newui/frame.h>
#include <newui/layout.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <commdlg.h>

#include <algorithm>
#include <filesystem>

using namespace CodeToolsVsix;

namespace codetools
{
    namespace
    {
        std::filesystem::path showOpenDialog(HWND owner)
        {
            wchar_t path[MAX_PATH] = L"";
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = owner;
            ofn.lpstrFilter = L"All Files\0*.*\0";
            ofn.lpstrFile = path;
            ofn.nMaxFile = static_cast<DWORD>(std::size(path));
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            return GetOpenFileNameW(&ofn) ? std::filesystem::path(path) : std::filesystem::path();
        }

        void report(const char* what, const dbg::Result& result)
        {
            if (!result.ok)
            {
                OutputController::append(std::string(what) + " failed: " + result.error);
            }
        }
    }

    DebuggerController::DebuggerController() = default;

    DebuggerController::~DebuggerController() = default;

    void DebuggerController::bind(IdeContext& context)
    {
        context_ = &context;
        auto* panel = new newui::Panel("debug", "Debug", newui::PanelBody::Fill);
        panels_ = std::make_unique<DebugPanels>(debug_);
        panels_->view()->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        panel->body().addChild(panels_->view());
        newui::PanelSpec spec;
        spec.id = "debug";
        spec.title = "Debug";
        spec.side = newui::DockSide::Bottom;
        spec.panel = panel;
        context.docks->add(spec);

        panels_->onShowSource = [this](const dbg::SourceLocation& where) { showLocation(where); };
        // A pause shows the selected frame's line (the stopped frame unless the user picked another).
        debug_.setChangedHandler([this](const DebugController::Report& report) {
            const bool idle = report.state == dbg::SessionState::Idle;
            if (wasIdle_ && !idle)
            {
                context_->docks->showPanel("debug");
            }
            wasIdle_ = idle;
            panels_->update(report);
            panels_->setConsole(debug_.session().console());
            current_ = report.current;
            showLocation(report.selected.line > 0 ? report.selected : report.current);
            refreshMarks();
        });

        CommandsController& commands = *context.commands;
        const auto notDebugging = [this]() { return !debug_.active(); };
        const auto debugging = [this]() { return debug_.active(); };
        commands.add({"debug.start", [this]() {
            DebugLaunchDialog dialog;
            dialog.setContext(launch_);
            dialog.setBrowseHandler([this]() { return showOpenDialog(context_->frame->frameHandle()); });
            if (dialog.showModal(context_->frame) == newui::DialogResult::Ok && dialog.choice())
            {
                launch_ = *dialog.choice();
                startLaunch();
            }
        }, notDebugging, newui::vkF5, newui::kmCtrl});
        commands.add({"debug.attach", [this]() {
            DebugAttachDialog dialog;
            dialog.setContext(attachSymbols_);
            if (dialog.showModal(context_->frame) == newui::DialogResult::Ok && dialog.choice())
            {
                attachSymbols_ = dialog.choice()->symbolPath;
                report("Attach", debug_.attach(dialog.choice()->pid, paths::SymbolPath::parse(attachSymbols_)));
            }
        }, notDebugging});
        commands.add({"debug.openDump", [this]() {
            const std::filesystem::path dump = showOpenDialog(context_->frame->frameHandle());
            if (!dump.empty())
            {
                report("Open dump", debug_.openDump(paths::CheckedPath::check(dump.wstring()), paths::SymbolPath::parse(attachSymbols_)));
            }
        }, notDebugging});
        // Not debugging: F5 starts the last launch; otherwise it continues.
        commands.add({"debug.continue", [this]() {
            if (!debug_.active())
            {
                if (launch_.exe.empty())
                {
                    context_->commands->run("debug.start");
                }
                else
                {
                    startLaunch();
                }
                return;
            }
            debug_.resume();
        }, {}, newui::vkF5});
        commands.add(mcpSafe({"debug.stepOver", [this]() { debug_.stepOver(); }, debugging, newui::vkF10}));
        commands.add(mcpSafe({"debug.stepInto", [this]() { debug_.stepInto(); }, debugging, newui::vkF11}));
        commands.add(mcpSafe({"debug.stepOut", [this]() { debug_.stepOut(); }, debugging, newui::vkF11, newui::kmShift}));
        commands.add(mcpSafe({"debug.break", [this]() { debug_.pause(); }, debugging}));
        commands.add(mcpSafe({"debug.detach", [this]() { report("Detach", debug_.detach()); }, debugging}));
        commands.add(mcpSafe({"debug.stop", [this]() { debug_.stop(); }, debugging, newui::vkF5, newui::kmShift}));
        commands.add(mcpSafe({"debug.toggleBreakpoint", [this]() {
            const std::uint32_t line = caretLine();
            if (line > 0)
            {
                debug_.toggleBreakpoint(std::filesystem::path(context_->documents->tabs().activePath()), line);
                refreshMarks();
            }
        }, {}, newui::vkF9}));
    }

    void DebuggerController::start()
    {
        newui::RunLoop::current().postDelayed(this, std::chrono::milliseconds(kPollMs), [this]() {
            debug_.poll();
            if (context_->documents->tabs().count() != markedTabs_)
            {
                refreshMarks();   // a tab was opened or closed
            }
            return false;   // repeats
        });
    }

    std::string DebuggerController::stateText() const
    {
        switch (debug_.state())
        {
        case dbg::SessionState::Idle:
            return "";
        case dbg::SessionState::Running:
            return "Running";
        case dbg::SessionState::Paused:
            return "Paused";
        case dbg::SessionState::Exited:
            return "Exited";
        case dbg::SessionState::Launching:
            return "Launching";
        }
        return "";
    }

    void DebuggerController::shutdown()
    {
        debug_.setChangedHandler(nullptr);
        debug_.stop();
        panels_.reset();
    }

    void DebuggerController::startLaunch()
    {
        dbg::LaunchOptions options;
        options.exe = launch_.exe;
        options.args = launch_.args;
        options.cwd = launch_.cwd;
        options.symbolPath = paths::SymbolPath::parse(launch_.symbolPath);
        report("Debug start", debug_.start(options));
    }

    // The gutter's mark column in every open C++ tab: its breakpoints and, while paused, the current line. A click in the column
    // toggles a breakpoint.
    void DebuggerController::refreshMarks()
    {
        DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            NativeEditor* editor = tabs.editorAt(i);
            const std::filesystem::path path = tabs.pathAt(i);
            if (editor == nullptr || path.empty() || DocumentsController::typeFor(path.wstring()) != DocumentType::CppSource)
            {
                continue;
            }
            editor->setMarginClickedHandler([this, path](std::size_t line) {
                debug_.toggleBreakpoint(path, static_cast<std::uint32_t>(line));
                refreshMarks();
            });
            std::string spec;
            for (std::uint32_t line : debug_.breakpointLines(path))
            {
                spec += (spec.empty() ? "b:" : ",") + std::to_string(line);
            }
            std::error_code ec;
            if (current_.line > 0 && std::filesystem::equivalent(current_.file, path, ec) && !ec)
            {
                spec += (spec.empty() ? "" : ";") + std::string("c:") + std::to_string(current_.line);
            }
            const std::wstring wideSpec = newui::utf8ToWide(spec);
            EditorCommandArgs args{};
            args.text1 = wideSpec.c_str();
            args.text1Length = wideSpec.size();
            editor->execCommand(EditorCommand::SetGutterMarks, 0, &args);
        }
        markedTabs_ = tabs.count();
    }

    void DebuggerController::showLocation(const dbg::SourceLocation& where)
    {
        // No local source (CRT/system frames from a PDB): leave the current tab alone.
        if (where.line == 0 || where.file.empty() || !std::filesystem::exists(where.file))
        {
            return;
        }
        if (NativeEditor* editor = context_->documents->openAt(where.file.wstring(), where.line, 1))
        {
            DocumentsController::highlight(*editor, where.line, where.line);
        }
    }

    std::uint32_t DebuggerController::caretLine() const
    {
        auto* cpp = dynamic_cast<CppEditor*>(context_->documents->tabs().activeEditor());
        if (cpp == nullptr || cpp->textControl() == nullptr)
        {
            return 0;
        }
        const newui::text::TextPosition position = cpp->textControl()->caret().position();
        const std::wstring& text = cpp->textControl()->text();
        const std::size_t offset = position.isValid() ? (std::min)(position.offset(), text.size()) : 0;
        return static_cast<std::uint32_t>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(offset), L'\n')) + 1;
    }

    void DebuggerController::beforeDestruction()
    {
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
        shutdown();
        newui::Controller::beforeDestruction();
    }
}
