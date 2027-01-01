#include "TerminalController.h"

#include "../BuildController.h"
#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "../ExplorerController.h"
#include "CommandMatch.h"
#include "Shell.h"
#include "TerminalPanel.h"
#include "TerminalSource.h"
#include "TerminalView.h"

#include <CppEditor.h>
#include <Settings.h>

#include <newui/dockcontroller.h>
#include <newui/layout.h>
#include <newui/menus.h>
#include <newui/rootview.h>
#include <newui/utils.h>
#include <newui/win32/nativehandles.h>

#include <paths/paths.h>

#include <filesystem>
#include <system_error>
#include <thread>
#include <utility>

namespace codetools
{
    void TerminalController::bind(IdeContext& context, ExplorerController& explorer, BuildController& build)
    {
        context_ = &context;
        explorer_ = &explorer;
        build_ = &build;
        run_ = createOwned<CommandRun>(*context.documents);
        auto* dockPanel = new newui::Panel("terminal", "Terminal", newui::PanelBody::Fill);
        panel_ = new TerminalPanel();
        panel_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        dockPanel->body().addChild(panel_);
        newui::PanelSpec spec;
        spec.id = "terminal";
        spec.title = "Terminal";
        spec.side = newui::DockSide::Bottom;
        spec.panel = dockPanel;
        context.docks->add(spec);

        connect(panel_->onFreeing(), [this](newui::Component&) {
            panel_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(panel_->onAdded, [this](TerminalPanel&, TerminalView& view) {
            connectView(view);
            return newui::SyncReturn::Handled;
        });
        // These free views or run a menu: not inside the click.
        connect(panel_->onCloseWanted, [this](TerminalPanel& panel, std::size_t index) {
            const TerminalView* view = panel.view(index);
            newui::RunLoop::current().post(this, [this, view]() {
                const std::size_t now = panel_ != nullptr ? panel_->indexOf(view) : TerminalPanel::npos;
                if (now != TerminalPanel::npos)
                {
                    closeTab(now);
                }
            });
            return newui::SyncReturn::Handled;
        });
        connect(panel_->onNewWanted, [this](TerminalPanel&) {
            newui::RunLoop::current().post(this, [this]() { openTab(profiles().front()); });
            return newui::SyncReturn::Handled;
        });
        connect(panel_->onProfilesWanted, [this](TerminalPanel&, const newui::Point& at) {
            newui::RunLoop::current().post(this, [this, at]() { chooseProfile(at); });
            return newui::SyncReturn::Handled;
        });
        connect(context.docks->onVisibilityChanged, [this](newui::DockController& docks) {
            if (panel_ != nullptr && (untouched_ == nullptr || panel_->count() > 1) && !docks.panelShown("terminal"))
            {
                newui::RunLoop::current().post(this, [this]() {
                    if (!context_->docks->panelShown("terminal"))
                    {
                        closeAll();
                    }
                });
            }
            return newui::SyncReturn::Ignored;
        });
        untouched_ = &panel_->add(profiles().front());
        context.commands->add(userOnly({"view.terminal", [this]() { show(); }}));   // it starts a shell of the user's
    }

    std::vector<TerminalProfile> TerminalController::profiles()
    {
        using Settings = CodeToolsVsix::Settings;
        return terminalProfiles(newui::wideToUtf8(Settings::instance().getString(Settings::kTerminalProfiles)));
    }

    void TerminalController::connectView(TerminalView& view)
    {
        connect(view.onStartWanted, [this](TerminalView& sender) {
            startShell(sender);
            return newui::SyncReturn::Handled;
        });
        connect(view.onFindFile, [this](TerminalView&, const std::string& path, const std::string& directory, std::string& file) {
            file = findFile(path, directory);
            return newui::SyncReturn::Handled;
        });
        connect(view.onOpenLink, [this](TerminalView&, const TerminalLink& link) {
            open(link);
            return newui::SyncReturn::Handled;
        });
        connect(view.onCopyFailed, [this](TerminalView&) {
            context_->status("Not copied: another program is using the clipboard. The text is still selected; try again.");
            return newui::SyncReturn::Handled;
        });
        connect(view.model().onEnded, [this](TerminalModel& model, int code) {
            if (run_->runsIn(model))
            {
                run_->modelEnded(model, code);
                const std::string how = run_->run().stopped.empty() ? "exited with code " + std::to_string(code) : run_->run().stopped;
                if (claude_ != nullptr)
                {
                    claude_->setNotice("The command " + (run_->run().stopped.empty() ? how : "was " + how) + ". Claude's next one runs here.");
                }
                context_->status("Claude's command: " + how);
                return newui::SyncReturn::Handled;
            }
            if (program_ != nullptr && &program_->model() == &model)
            {
                const std::string how = code == build::Process::kKilledExitCode ? "was stopped" : "exited with code " + std::to_string(code);
                program_->setNotice("The program " + how + ". The next one runs here.");
                context_->status("The program in the terminal " + how);
                onProgramEnded(*this);
                return newui::SyncReturn::Handled;
            }
            context_->status(code == build::Process::kKilledExitCode ? std::string("terminal closed")
                                                                     : "the shell exited with code " + std::to_string(code));
            return newui::SyncReturn::Handled;
        });
    }

    void TerminalController::show()
    {
        if (panel_ == nullptr)
        {
            return;
        }
        context_->docks->showPanel("terminal");
        if (!isShell(panel_->current()) && !(&panel_->current() == program_ && program_->model().running()))
        {
            // The user wants a shell: another tab's, or a new one.
            std::size_t other = 0;
            while (other < panel_->count() && !isShell(*panel_->view(other)))
            {
                ++other;
            }
            if (other >= panel_->count())
            {
                openTab(profiles().front());
                return;
            }
            panel_->select(other);
        }
        startShell(panel_->current());
        panel_->current().takeFocus();
    }

    bool TerminalController::userIsInTerminal() const
    {
        const newui::RootView* root = panel_->rootView();
        for (const newui::View* at = root != nullptr ? root->focusedSubView() : nullptr; at != nullptr; at = at->parent())
        {
            if (at == panel_)
            {
                return true;
            }
        }
        return false;
    }

    unsigned long long TerminalController::runCommand(CommandRun::Request request)
    {
        if (panel_ == nullptr)
        {
            throw scripting::HostError("the Terminal panel is gone");
        }
        const bool front = !userIsInTerminal() || &panel_->current() == claude_;
        context_->docks->showPanel("terminal");
        if (claude_ == nullptr)
        {
            claude_ = &panel_->add({"Claude", TerminalProfile::Kind::Custom, ""}, front);
        }
        const std::size_t index = panel_->indexOf(claude_);
        panel_->setHeading(index, request.profile + "> " + shownCommand(request.command));
        if (front)
        {
            panel_->select(index);
        }
        claude_->setNotice("");
        claude_->closeFind();
        request.options.size = claude_->fittingSize().value_or(TerminalSize());   // not laid out yet: told when it is
        try
        {
            return run_->start(claude_->model(), request);
        }
        catch (const scripting::HostError& e)
        {
            claude_->setNotice(std::string("The command was not started: ") + e.what());
            throw;
        }
    }

    bool TerminalController::showProgram(const std::string& title, std::unique_ptr<TerminalSource> source, std::string& error)
    {
        if (panel_ == nullptr)
        {
            error = "the Terminal panel is gone";
            return false;
        }
        inFront_.clear();
        context_->docks->showPanel("terminal");
        if (program_ == nullptr)
        {
            program_ = &panel_->add({"Program", TerminalProfile::Kind::Custom, ""});
        }
        const std::size_t index = panel_->indexOf(program_);
        panel_->setHeading(index, title);
        panel_->select(index);
        program_->model().close();
        program_->setNotice("");
        program_->closeFind();
        const bool started = program_->model().start(std::move(source), program_->fittingSize().value_or(TerminalSize()), error);
        program_->takeFocus();
        return started;
    }

    void TerminalController::programPaused(const std::string& id)
    {
        if (panel_ == nullptr || program_ == nullptr || !program_->model().running())
        {
            return;
        }
        const newui::DockLayout& layout = context_->docks->layout();
        const newui::PanelInfo* ours = layout.find("terminal");
        const newui::PanelInfo* other = layout.find(id);
        // The panel's window remembers its focused view while an editor's window has the keyboard.
        const newui::RootView* root = panel_->rootView();
        const bool keyboard = userIsInTerminal() && &panel_->current() == program_ && root != nullptr && ::GetFocus() == newui::win32::toHWND(root->windowHandle());
        if (ours != nullptr && other != nullptr && !ours->floating && !other->floating && ours->side == other->side && layout.selected(ours->side) == "terminal")
        {
            inFront_ = id;
            hadKeyboard_ = keyboard;
            context_->docks->showPanel(id);
        }
        if (keyboard)
        {
            focusEditor(context_->documents->tabs().activeEditor());
        }
    }

    void TerminalController::programContinued()
    {
        const std::string id = std::exchange(inFront_, std::string());
        const newui::PanelInfo* other = id.empty() ? nullptr : context_->docks->layout().find(id);
        if (panel_ == nullptr || program_ == nullptr || other == nullptr || context_->docks->layout().selected(other->side) != id)
        {
            return;   // the user looks at something else now
        }
        context_->docks->showPanel("terminal");
        panel_->select(panel_->indexOf(program_));
        if (hadKeyboard_)
        {
            program_->takeFocus();
        }
    }

    void TerminalController::open(const TerminalProfile& profile)
    {
        if (panel_ != nullptr)
        {
            context_->docks->showPanel("terminal");
            openTab(profile);
        }
    }

    void TerminalController::openTab(const TerminalProfile& profile)
    {
        if (panel_ == nullptr)
        {
            return;
        }
        if (untouched_ != nullptr)
        {
            const std::size_t index = panel_->indexOf(untouched_);
            panel_->setProfile(index, profile);
            panel_->select(index);
            untouched_ = nullptr;
        }
        else
        {
            panel_->add(profile);
        }
        startShell(panel_->current());
        panel_->current().takeFocus();
    }

    void TerminalController::closeTab(std::size_t index)
    {
        if (panel_->count() == 1)
        {
            context_->docks->layout().setUserHidden("terminal", true);   // and closeAll()
            return;
        }
        TerminalView* view = panel_->view(index);
        preparing_.erase(view);
        untouched_ = untouched_ == view ? nullptr : untouched_;
        claude_ = claude_ == view ? nullptr : claude_;
        const bool ranProgram = program_ == view && view->model().running();
        program_ = program_ == view ? nullptr : program_;
        panel_->remove(index);
        if (ranProgram)
        {
            onProgramEnded(*this);
        }
        panel_->current().takeFocus();   // the click on the strip took it from the terminal
    }

    void TerminalController::closeAll()
    {
        if (panel_ == nullptr)
        {
            return;
        }
        preparing_.clear();
        claude_ = nullptr;
        program_ = nullptr;
        while (panel_->count() > 1)
        {
            panel_->remove(panel_->count() - 1);
        }
        panel_->current().model().close();
        panel_->current().setNotice("");
        panel_->current().closeFind();
        panel_->setHeading(0, "");
        panel_->setProfile(0, profiles().front());   // it may have been Claude's
        untouched_ = panel_->view(0);
        onProgramEnded(*this);
    }

    void TerminalController::chooseProfile(const newui::Point& screen)
    {
        if (context_->frame == nullptr)
        {
            return;
        }
        std::vector<newui::PopupMenuEntry> entries;
        std::vector<TerminalProfile> offered = profiles();
        std::vector<TerminalProfile> more;
        onMoreProfiles.syncCallFirst(*this, more);
        offered.insert(offered.end(), more.begin(), more.end());
        for (const TerminalProfile& profile : offered)
        {
            entries.push_back({profile.name, false, false, [this, profile]() { openTab(profile); }, ""});
        }
        newui::popupMenu(*context_->frame, entries, screen);
    }

    void TerminalController::startShell(TerminalView& view)
    {
        if (view.model().running() || preparing_.count(&view) != 0 || !isShell(view))
        {
            return;
        }
        if (&view == untouched_)
        {
            panel_->setProfile(panel_->indexOf(&view), profiles().front());   // the setting may have changed since the tab was made
            untouched_ = nullptr;
        }
        if (panel_->profile(panel_->indexOf(&view)).wantsDevEnvironment())
        {
            startInDevEnvironment(view);
            return;
        }
        launch(view, build::currentEnvironment());
    }

    void TerminalController::launch(TerminalView& view, const build::Environment& env)
    {
        const TerminalProfile& profile = panel_->profile(panel_->indexOf(&view));
        PtyOptions options;
        options.env = shellEnvironment(env);
        options.args = profileCommand(profile, *options.env);
        options.cwd = std::filesystem::u8path(explorer_->folder());
        options.size = view.fittingSize().value_or(TerminalSize());   // not laid out yet: told when it is
        std::string error;
        if (options.args.empty())
        {
            error = "its program was not found on PATH";
        }
        else
        {
            view.setNotice("");
            view.model().start(options, error);
        }
        if (!error.empty())
        {
            view.setNotice("Can't start " + profile.name + ": " + error + ". Press Enter to try again.");
            context_->status("terminal: " + error);
        }
    }

    // vcvars64.bat takes seconds the first time (it is kept after that): not on the UI thread.
    void TerminalController::startInDevEnvironment(TerminalView& view)
    {
        preparing_.insert(&view);
        view.setNotice("Getting the Visual Studio environment...");
        std::thread([this, view = &view, alive = alive_, source = build_->session().devEnvironment(), loop = &newui::RunLoop::current()]() {
            std::string error;
            const std::optional<build::DevEnvironment> found = source->get(error);
            const std::lock_guard<std::mutex> lock(alive->mutex);
            if (!alive->value)
            {
                return;
            }
            loop->post(this, [this, view, found, error]() {
                if (preparing_.erase(view) == 0 || panel_ == nullptr || panel_->indexOf(view) == TerminalPanel::npos)
                {
                    return;   // closed meanwhile
                }
                if (!found)
                {
                    view->setNotice(error + " Press Enter to try again.");
                    return;
                }
                launch(*view, found->apply(build::currentEnvironment()));
            });
        }).detach();
    }

    // Any program can print any path, and looking at one on a \\server sends that server the user's credentials: nothing
    // outside the open folder is touched, not even to see whether it is there.
    std::string TerminalController::findFile(const std::string& path, const std::string& directory) const
    {
        const std::wstring folder = newui::utf8ToWide(explorer_->folder());
        if (folder.empty())
        {
            return {};
        }
        const std::filesystem::path name(newui::utf8ToWide(path));
        for (const std::wstring& base : {newui::utf8ToWide(directory), folder})
        {
            if (base.empty())
            {
                continue;
            }
            const std::filesystem::path file = (std::filesystem::path(base) / name).lexically_normal().make_preferred();
            if (!paths::isUnder(file.wstring(), folder) ||
                !paths::isUnder(paths::CheckedPath::check(file.wstring()), paths::CheckedPath::check(folder)))
            {
                continue;
            }
            std::error_code ignored;
            if (std::filesystem::is_regular_file(file, ignored))
            {
                return newui::wideToUtf8(file.wstring());
            }
        }
        return {};
    }

    void TerminalController::open(const TerminalLink& link)
    {
        CodeToolsVsix::NativeEditor* editor = context_->documents->openAt(newui::utf8ToWide(link.file), link.line, link.column);
        if (editor == nullptr)
        {
            return;
        }
        DocumentsController::highlight(*editor, link.line, link.line);
        focusEditor(editor);   // the user goes on there: opening alone leaves the keyboard with the terminal
    }

    bool TerminalController::focusEditor(CodeToolsVsix::NativeEditor* editor)
    {
        const auto* text = dynamic_cast<CodeToolsVsix::CppEditor*>(editor);
        if (text != nullptr && text->textControl() != nullptr && text->textControl()->rootView() != nullptr)
        {
            newui::RootView* root = text->textControl()->rootView();
            root->takeKeyboard(text->textControl());
            return true;
        }
        return false;
    }

    void TerminalController::shutdown()
    {
        {
            const std::lock_guard<std::mutex> lock(alive_->mutex);
            alive_->value = false;
        }
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
        for (std::size_t i = 0; panel_ != nullptr && i < panel_->count(); ++i)
        {
            panel_->view(i)->model().close();
        }
    }

    void TerminalController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }
}
