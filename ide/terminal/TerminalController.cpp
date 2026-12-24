#include "TerminalController.h"

#include "../BuildController.h"
#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "../ExplorerController.h"
#include "Shell.h"
#include "TerminalPanel.h"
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

namespace codetools
{
    void TerminalController::bind(IdeContext& context, ExplorerController& explorer, BuildController& build)
    {
        context_ = &context;
        explorer_ = &explorer;
        build_ = &build;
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
            if (panel_ != nullptr && !untouched_ && !docks.panelShown("terminal"))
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
        panel_->add(profiles().front());
        context.commands->add({"view.terminal", [this]() { show(); }});   // not mcpSafe: it starts a shell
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
        connect(view.model().onEnded, [this](TerminalModel&, int code) {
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
        startShell(panel_->current());
        panel_->current().takeFocus();
    }

    void TerminalController::openTab(const TerminalProfile& profile)
    {
        if (panel_ == nullptr)
        {
            return;
        }
        if (untouched_)
        {
            panel_->setProfile(0, profile);
            untouched_ = false;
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
        preparing_.erase(panel_->view(index));
        panel_->remove(index);
        panel_->current().takeFocus();   // the click on the strip took it from the terminal
    }

    void TerminalController::closeAll()
    {
        if (panel_ == nullptr)
        {
            return;
        }
        preparing_.clear();
        while (panel_->count() > 1)
        {
            panel_->remove(panel_->count() - 1);
        }
        panel_->current().model().close();
        panel_->current().setNotice("");
        panel_->current().closeFind();
        untouched_ = true;
    }

    void TerminalController::chooseProfile(const newui::Point& screen)
    {
        if (context_->frame == nullptr)
        {
            return;
        }
        std::vector<newui::PopupMenuEntry> entries;
        for (const TerminalProfile& profile : profiles())
        {
            entries.push_back({profile.name, false, false, [this, profile]() { openTab(profile); }, ""});
        }
        newui::popupMenu(*context_->frame, entries, screen);
    }

    void TerminalController::startShell(TerminalView& view)
    {
        if (view.model().running() || preparing_.count(&view) != 0)
        {
            return;
        }
        if (untouched_)
        {
            panel_->setProfile(0, profiles().front());   // the setting may have changed since the tab was made
            untouched_ = false;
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
        // The user goes on there: opening alone leaves the keyboard with the terminal.
        const auto* text = dynamic_cast<CodeToolsVsix::CppEditor*>(editor);
        if (text != nullptr && text->textControl() != nullptr && text->textControl()->rootView() != nullptr)
        {
            newui::RootView* root = text->textControl()->rootView();
            root->setFocusedSubView(text->textControl());
            ::SetFocus(newui::win32::toHWND(root->windowHandle()));
        }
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
