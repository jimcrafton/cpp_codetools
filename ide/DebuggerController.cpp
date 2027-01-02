#include "DebuggerController.h"

#include "CommandsController.h"
#include "DocumentsController.h"
#include "OutputController.h"

#include <CppEditor.h>
#include <DebugPanels.h>
#include <Settings.h>

#include <paths/paths.h>

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/dockcontroller.h>
#include <newui/frame.h>
#include <newui/layout.h>
#include <newui/runloop.h>
#include <newui/utils.h>
#include <newui/win32/nativehandles.h>

#include <commdlg.h>

#include <algorithm>
#include <cstdio>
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
        newui::View* loaded = newui::Bundle::instance().loadView("debugclaude");
        auto* column = dynamic_cast<newui::SubView*>(loaded);
        if (column == nullptr)
        {
            if (loaded != nullptr)
            {
                loaded->destroy();
                delete loaded;
            }
            panel->body().addChild(panels_->view());
        }
        else
        {
            column->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
            askClaude_ = column->findView<newui::Button>("debugAskClaude");
            if (askClaude_ != nullptr)
            {
                askClaude_->setEnabled(false);
                askClaude_->onClick.add([this](newui::Control&) {
                    if (onAskClaudeWhy)
                    {
                        onAskClaudeWhy();
                    }
                    return newui::SyncReturn::Handled;
                });
            }
            column->addChild(panels_->view());
            panel->body().addChild(column);
        }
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
            if (wasIdle_ && !idle && !(launched_ && launched_->options.terminalShown))
            {
                context_->docks->showPanel("debug");
            }
            wasIdle_ = idle;
            if (report.state != shownState_)
            {
                shownState_ = report.state;
                if (!debug_.active())
                {
                    launched_.reset();
                }
                if (report.state == dbg::SessionState::Exited)
                {
                    sayWhyItEnded();
                }
                context_->commands->invalidate();
            }
            panels_->update(report);
            if (askClaude_ != nullptr)
            {
                askClaude_->setEnabled(report.state == dbg::SessionState::Paused);
            }
            panels_->setConsole(debug_.session().console());
            current_ = report.current;
            showLocation(report.selected.line > 0 ? report.selected : report.current);
            refreshMarks();
            followProgram(report);
            if (report.newStop)
            {
                stopKind_ = report.stop.kind;
                scripting::DebugStop stop;
                stop.reason = stopReason(report.stop);
                stop.file = report.current.file.u8string();
                stop.line = report.current.line;
                stop.function = report.stack.empty() ? std::string() : report.stack.front().function;
                onStopped(*this, stop);
            }
        });

        applySettings();
        connect(Settings::instance().onChanged, [this](Settings&, const std::string& key) {
            if (key.rfind("CodeTools.debug.", 0) == 0)
            {
                applySettings();
            }
            return newui::SyncReturn::Handled;
        });

        CommandsController& commands = *context.commands;
        const auto notDebugging = [this]() { return !debug_.active(); };
        const auto debugging = [this]() { return debug_.active(); };
        const auto stopped = [this]() { return debug_.active() && paused(); };
        // A dump refuses to run.
        const auto step = [this](dbg::Result (DebugController::*how)()) {
            return [this, how]() { sayRefusal((debug_.*how)()); };
        };
        commands.add({"debug.start", [this]() { askLaunch(); }, notDebugging});
        commands.add(withIcon("Images/icons/toolbar/attach.svg", {"debug.attach", [this]() {
            DebugAttachDialog dialog;
            dialog.setContext(attachSymbols_);
            if (dialog.showModal(context_->frame) == newui::DialogResult::Ok && dialog.choice())
            {
                attachSymbols_ = dialog.choice()->symbolPath;
                begun("Attach", debug_.attach(dialog.choice()->pid, paths::SymbolPath::parse(attachSymbols_)));
            }
        }, notDebugging}));
        commands.add({"debug.openDump", [this]() {
            const std::filesystem::path dump = showOpenDialog(newui::win32::toHWND(context_->frame->frameHandle()));
            if (!dump.empty())
            {
                begun("Open dump", debug_.openDump(paths::CheckedPath::check(dump.wstring()), paths::SymbolPath::parse(attachSymbols_)));
            }
        }, notDebugging});
        // debug.continue and debug.stop are RunController's: F5 also builds and starts, Shift+F5 also stops a run program.
        commands.add(withIcon("Images/icons/toolbar/step-over.svg", mcpSafe({"debug.stepOver", step(&DebugController::stepOver), stopped, newui::vkF10})));
        commands.add(withIcon("Images/icons/toolbar/step-into.svg", mcpSafe({"debug.stepInto", step(&DebugController::stepInto), stopped, newui::vkF11})));
        commands.add(withIcon("Images/icons/toolbar/step-out.svg", mcpSafe({"debug.stepOut", step(&DebugController::stepOut), stopped, newui::vkF11, newui::kmShift})));
        commands.add(withIcon("Images/icons/toolbar/debug-break.svg", mcpSafe({"debug.break", [this]() { debug_.pause(); }, [this]() { return debug_.active() && !paused(); }})));
        commands.add(mcpSafe({"debug.detach", [this]() { report("Detach", debug_.detach()); }, debugging}));
        commands.add(withIcon("Images/icons/toolbar/breakpoint.svg", mcpSafe({"debug.toggleBreakpoint", [this]() {
            const std::uint32_t line = caretLine();
            if (line > 0)
            {
                debug_.toggleBreakpoint(std::filesystem::path(context_->documents->tabs().activePath()), line);
                refreshMarks();
            }
        }, [this]() { return dynamic_cast<CppEditor*>(context_->documents->tabs().activeEditor()) != nullptr; }, newui::vkF9})));
        commands.add(mcpSafe({"debug.toggleBreakpointEnabled", [this]() {
            const std::uint32_t line = caretLine();
            if (line > 0 && debug_.toggleBreakpointEnabled(std::filesystem::path(context_->documents->tabs().activePath()), line))
            {
                refreshMarks();
            }
        }, [this]() { return dynamic_cast<CppEditor*>(context_->documents->tabs().activeEditor()) != nullptr; }, newui::vkF9, newui::kmCtrl}));
    }

    void DebuggerController::askLaunch()
    {
        LaunchRequest request;
        request.choice = launch_;
        request.source.text = launch_.exe.empty() ? "" : "From the last launch";
        onLaunchWanted.syncCallFirst(*this, request);
        DebugLaunchDialog dialog;
        dialog.setContext(request.choice, request.source);
        dialog.setBrowseHandler([this]() { return showOpenDialog(newui::win32::toHWND(context_->frame->frameHandle())); });
        if (dialog.showModal(context_->frame) != newui::DialogResult::Ok || !dialog.choice())
        {
            return;
        }
        launch_ = *dialog.choice();
        if (request.target.empty() || !dialog.startsTarget())
        {
            startLaunch();
            return;
        }
        request.choice = launch_;
        request.buildFirst = dialog.buildFirst();
        request.saveSettings = dialog.saveSettings();
        onLaunchChosen(*this, request);
    }

    void DebuggerController::applySettings()
    {
        const Settings& settings = Settings::instance();
        dbg::ExceptionPolicy policy;
        policy.breakOnBobTraps = settings.getBool(Settings::kBreakOnBobTraps);
        policy.breakOnBobContracts = settings.getBool(Settings::kBreakOnBobContracts);
        debug_.setExceptionPolicy(policy);
        if (panels_)
        {
            panels_->setShowExternalCode(settings.getBool(Settings::kShowExternalCode));
        }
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

    dbg::Result DebuggerController::startLaunch()
    {
        dbg::LaunchOptions options;
        options.exe = launch_.exe;
        options.args = launch_.args;
        options.cwd = launch_.cwd;
        options.symbolPath = paths::SymbolPath::parse(launch_.symbolPath);
        return launch(options);
    }

    dbg::Result DebuggerController::launch(const dbg::LaunchOptions& options, const std::string& target)
    {
        return started(debug_.start(options), options, target);
    }

    void DebuggerController::resume()
    {
        const dbg::Result result = debug_.resume();
        sayRefusal(result);
        if (result.ok)
        {
            onContinued(*this);
        }
    }

    void DebuggerController::begun(const char* what, const dbg::Result& result)
    {
        report(what, result);
        shownState_ = result.ok ? dbg::SessionState::Launching : shownState_;   // one that fails at once has an end too
    }

    void DebuggerController::followProgram(const DebugController::Report& report)
    {
        if (program_ && report.processId != program_)
        {
            program_.reset();
            onProgramEnded(*this);
        }
        if (!program_ && report.processId)
        {
            program_ = report.processId;
            programPaused_ = false;
            onProgramStarted(*this, *program_);
        }
        const bool pausedNow = report.state == dbg::SessionState::Paused;
        if (program_ && programPaused_ && !pausedNow)
        {
            onProgramRuns(*this);
        }
        programPaused_ = pausedNow;
    }

    void DebuggerController::sayWhyItEnded()
    {
        const std::string error = debug_.session().snapshot().error;
        if (!error.empty())
        {
            OutputController::append("debugger: " + error);
            context_->status("The debugger ended: " + error.substr(0, error.find_first_of("\r\n")));
        }
    }

    void DebuggerController::sayRefusal(const dbg::Result& result)
    {
        if (!result.ok)
        {
            context_->status("Not continued: " + result.error);
        }
    }

    dbg::Result DebuggerController::launchOn(std::unique_ptr<dbg::IDebugSession> debugger, const dbg::LaunchOptions& options, const std::string& target)
    {
        const dbg::Result result = started(debug_.startOn(std::move(debugger), options), options, target);
        if (const std::size_t held = debug_.breakpointsHeldBack(); result.ok && held > 0)
        {
            OutputController::append("debugger: " + std::to_string(held) + (held == 1 ? " breakpoint with a condition is" : " breakpoints with conditions are") +
                                     " left out on " + options.host + ": its debugger's conditions can run commands there. Back on this computer you have " + (held == 1 ? "it" : "them") + " again.");
        }
        return result;
    }

    dbg::Result DebuggerController::started(const dbg::Result& result, const dbg::LaunchOptions& options, const std::string& target)
    {
        launched_ = result.ok && options.core.empty() ? std::optional<Launch>(Launch{options, target}) : std::nullopt;
        begun("Debug start", result);
        return result;
    }

    // The gutter's mark column in every open source tab (C++ and bob): its breakpoints and, while paused, the current line. A click in the column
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
            std::string on;
            std::string off;
            for (const DebugController::Mark& mark : debug_.breakpointMarks(path))
            {
                std::string& lines = mark.enabled ? on : off;
                lines += (lines.empty() ? "" : ",") + std::to_string(mark.line);
            }
            std::string spec = on.empty() ? "" : "b:" + on;
            if (!off.empty())
            {
                spec += (spec.empty() ? "d:" : ";d:") + off;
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

    std::string DebuggerController::stopReason(const dbg::StopInfo& stop)
    {
        switch (stop.kind)
        {
        case dbg::StopKind::Breakpoint:
            return "breakpoint " + std::to_string(stop.breakpointId);
        case dbg::StopKind::Step:
            return "step";
        case dbg::StopKind::Break:
            return "paused by the user";
        case dbg::StopKind::InitialBreak:
            return "the program's start";
        case dbg::StopKind::ProcessExited:
            return "the program exited";
        case dbg::StopKind::Trap:
            return "bob trap: " + stop.text;
        case dbg::StopKind::Exception:
        {
            if (stop.exceptionCode == 0 && !stop.text.empty())
            {
                return stop.text;   // a signal, or a throw that isn't Windows'
            }
            char code[16];
            std::snprintf(code, sizeof(code), "0x%08X", stop.exceptionCode);
            std::string name;
            switch (stop.exceptionCode)
            {
            case 0xC0000005u: name = " access violation"; break;
            case 0xE06D7363u: name = " C++ exception"; break;
            case 0xC0000094u: name = " integer divide by zero"; break;
            case 0xC00000FDu: name = " stack overflow"; break;
            case 0xC000001Du: name = " illegal instruction"; break;
            case 0x80000003u: name = " breakpoint instruction"; break;
            default: break;
            }
            return std::string("exception ") + code + name + (stop.firstChance ? " (first chance)" : " (second chance)");
        }
        case dbg::StopKind::None:
            break;
        }
        return "stopped";
    }

    std::optional<claudepanel::ContextChips::Stop> DebuggerController::claudeStop(bool withLocals, const std::string& folder) const
    {
        const dbg::Snapshot snap = const_cast<DebugController&>(debug_).session().snapshot();
        if (snap.state != dbg::SessionState::Paused)
        {
            return std::nullopt;
        }
        const std::filesystem::path base = std::filesystem::u8path(folder);
        auto shown = [&base, &folder](const std::filesystem::path& file) {
            if (file.empty())
            {
                return std::string();
            }
            if (!folder.empty() && paths::isUnder(file.wstring(), base.wstring()))
            {
                return file.lexically_relative(base).generic_u8string();
            }
            return file.u8string();
        };
        claudepanel::ContextChips::Stop stop;
        stop.reason = stopReason(snap.stop);
        if (snap.current.line > 0)
        {
            stop.location = shown(snap.current.file) + ":" + std::to_string(snap.current.line);
        }
        for (const dbg::StackFrame& frame : snap.stack)
        {
            stop.frames.push_back({frame.function, shown(frame.where.file), frame.where.line});
        }
        stop.selectedFrame = debug_.selectedFrame();
        stop.withLocals = withLocals;
        if (withLocals)
        {
            for (const DebugController::VarNode& node : debug_.locals())
            {
                stop.locals.push_back({node.var.name, node.var.type, node.error.empty() ? node.var.value : node.error});
            }
        }
        return stop;
    }

    std::uint32_t DebuggerController::caretLine() const
    {
        auto* cpp = dynamic_cast<CppEditor*>(context_->documents->tabs().activeEditor());
        if (cpp == nullptr || cpp->textControl() == nullptr)
        {
            return 0;
        }
        const newui::text::TextPosition position = cpp->textControl()->caret().position();
        return static_cast<std::uint32_t>(cpp->textControl()->model().snapshot().lineOfOffset(position.isValid() ? position.offset() : 0)) + 1;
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
