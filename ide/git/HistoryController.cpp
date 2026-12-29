#include "HistoryController.h"

#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "BranchController.h"
#include "GitController.h"
#include "GitDiffController.h"
#include "GitModel.h"

#include <Settings.h>

#include <newui/clipboardmgr.h>
#include <newui/frame.h>
#include <newui/menus.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <ctime>
#include <optional>
#include <utility>

namespace codetools
{
    using CodeToolsVsix::Settings;

    HistoryController::HistoryController() : picker_(diffs_) {}

    void HistoryController::bind(IdeContext& context, GitController& git, GitDiffController& diffs, BranchController& branches, QuickPickController& quickPick)
    {
        context_ = &context;
        git_ = &git;
        diffs_ = &diffs;
        branches_ = &branches;
        quickPick_ = &quickPick;
        for (auto* changed : { &git.onStatusRead, &git.onCommittedChanged })
        {
            connect(*changed, [this](GitController&) {
                for (const std::unique_ptr<Tab>& tab : tabs_)
                {
                    refresh(*tab);
                }
                return newui::SyncReturn::Ignored;
            });
        }
        context_->commands->add(mcpSafe({ "git.history", [this]() { show(); }, [this]() { return git_->model().ready(); } }));
        context_->commands->add(mcpSafe({ "git.fileHistory", [this]() {
            const std::string relative = git_->model().relative(newui::wideToUtf8(context_->documents->tabs().activePath()));
            if (relative.empty())
            {
                git_->say("This file isn't in the repository");
                return;
            }
            showFile(relative);
        }, [this]() {
            const auto type = context_->documents->tabs().activeType();   // none: no tab
            return git_->model().ready() && (type == DocumentType::CppSource || type == DocumentType::Designer || type == DocumentType::ClassDiagram);
        } }));
    }

    void HistoryController::shutdown()
    {
        closing_ = true;
        if (context_ != nullptr)
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void HistoryController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    HistoryController::Tab* HistoryController::tabOf(std::uint64_t id)
    {
        for (const std::unique_ptr<Tab>& tab : tabs_)
        {
            if (tab->id == id)
            {
                return tab.get();
            }
        }
        return nullptr;
    }

    HistoryController::Tab* HistoryController::tabOf(const HistoryView& view)
    {
        for (const std::unique_ptr<Tab>& tab : tabs_)
        {
            if (tab->model == view.model())
            {
                return tab.get();
            }
        }
        return nullptr;
    }

    HistoryView* HistoryController::viewOf(const Tab& tab) const
    {
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            const auto* editor = dynamic_cast<HistoryEditor*>(tabs.editorAt(i));
            HistoryView* view = editor != nullptr ? editor->view() : nullptr;
            if (view != nullptr && view->model() == tab.model)
            {
                return view;
            }
        }
        return nullptr;
    }

    std::wstring HistoryController::tabPath(const std::string& file) const
    {
        const std::filesystem::path& root = git_->model().root();
        const std::filesystem::path of = file.empty() ? root / root.filename() : std::filesystem::u8path(git_->model().absolute(file));
        return (of.parent_path() / (L"History of " + of.filename().wstring())).wstring();
    }

    void HistoryController::forgetClosed()
    {
        for (std::size_t i = tabs_.size(); i-- > 0;)
        {
            if (viewOf(*tabs_[i]) == nullptr)
            {
                ++*tabs_[i]->filesWanted;
                tabs_[i]->model->free();
                tabs_.erase(tabs_.begin() + static_cast<std::ptrdiff_t>(i));
            }
        }
    }

    HistoryController::Tab& HistoryController::openTab(const std::string& file)
    {
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        const std::wstring path = tabPath(file);
        for (const std::unique_ptr<Tab>& tab : tabs_)
        {
            if (tab->model->file() == file && viewOf(*tab) != nullptr && tabs.find(path))
            {
                tabs.open(path, DocumentType::History);   // selects it
                return *tab;
            }
        }
        tabs_.push_back(std::make_unique<Tab>());
        Tab& tab = *tabs_.back();
        tab.id = ++lastId_;
        tab.model = createOwned<HistoryModel>(file);
        tab.model->setNote("Reading...");
        tab.model->setFolded(file.empty() && Settings::instance().getString(Settings::kHistoryShows) != L"every commit");
        connect(tab.model->onSelected, [this, id = tab.id](HistoryModel&) {
            if (Tab* changed = tabOf(id))
            {
                readFiles(*changed);
            }
            return newui::SyncReturn::Ignored;
        });
        tabs.openNew(path, DocumentType::History, [this, &tab](CodeToolsVsix::NativeEditor& made) {
            auto* editor = dynamic_cast<HistoryEditor*>(&made);
            if (editor == nullptr || editor->view() == nullptr)
            {
                return false;
            }
            HistoryView& view = *editor->view();
            view.bind(*tab.model);
            connect(view.onAction, [this](HistoryView& sender, HistoryView::Action action, const newui::Point& at) {
                act(sender, action, at);
                return newui::SyncReturn::Handled;
            });
            connect(view.onFoldChosen, [this](HistoryView&, bool folded) {
                onFoldChosen(*this, folded);
                return newui::SyncReturn::Handled;
            });
            connect(view.onFreeing(), [this](newui::Component&) {
                if (!closing_)
                {
                    newui::RunLoop::current().post(this, [this]() { forgetClosed(); });   // once it is gone
                }
                return newui::SyncReturn::Ignored;
            });
            return true;
        });
        return tab;
    }

    void HistoryController::show(const std::string& branch)
    {
        if (git_->model().ready())
        {
            Tab& tab = openTab({});
            tab.wantedBranch = branch;
            refresh(tab);
        }
    }

    void HistoryController::showFile(const std::string& relative)
    {
        if (git_->model().ready() && !relative.empty())
        {
            refresh(openTab(relative));
        }
    }

    void HistoryController::refresh(Tab& tab)
    {
        if (!git_->model().ready())
        {
            tab.stamp.clear();
            tab.model->setNote("No repository is open");
            tab.reading = false;   // what is being read is of a folder that was closed, and is dropped
            return;
        }
        if (tab.reading)   // one at a time, and it is let finish: the status may be read more often than a long history can be
        {
            tab.again = true;
            return;
        }
        tab.reading = true;
        struct Read
        {
            std::string stamp;
            std::optional<git::History> history;   // none: as it was
        };
        git_->read<std::shared_ptr<Read>>(this, [was = tab.stamp, file = tab.model->file()](git::Client& client) {
            auto read = std::make_shared<Read>();
            read->stamp = "read " + (file.empty() ? git::historyStamp(client) : git::headOf(client));
            if (read->stamp != was)
            {
                read->history = file.empty() ? git::readHistory(client) : git::readFileHistory(client, file);
            }
            return read;
        }, [this, id = tab.id](std::shared_ptr<Read> read) {
            Tab* at = tabOf(id);
            if (at == nullptr)
            {
                return;
            }
            at->reading = false;
            HistoryModel& model = *at->model;
            if (read->history)
            {
                at->stamp = read->stamp;
                model.set(std::move(*read->history), static_cast<std::int64_t>(std::time(nullptr)));
            }
            const std::string branch = std::exchange(at->wantedBranch, {});
            const git::Ref* ref = branch.empty() ? nullptr : model.history().refNamed(branch);
            const std::string commit = ref != nullptr ? ref->commit : std::exchange(at->wantedCommit, {});
            const std::size_t wanted = commit.empty() ? git::CommitGraph::kNone : model.graph().indexOf(commit);
            if (wanted != git::CommitGraph::kNone)
            {
                model.setBranch(branch);
                model.select(wanted);
            }
            if (std::exchange(at->again, false))
            {
                refresh(*at);
            }
        });
    }

    void HistoryController::readFiles(Tab& tab)
    {
        const std::uint64_t asked = ++*tab.filesWanted;
        const std::optional<std::size_t> at = tab.model->selected();
        if (!at)
        {
            return;
        }
        git_->read<git::Comparison>(this, [commit = tab.model->history().commits[*at], asked, wanted = tab.filesWanted](git::Client& client) {
            return *wanted == asked ? git::filesOf(client, commit) : git::Comparison();
        }, [this, asked, id = tab.id, at = *at](git::Comparison comparison) {
            Tab* tab = tabOf(id);
            if (tab != nullptr && *tab->filesWanted == asked)
            {
                tab->model->setFiles(at, std::move(comparison.files));
            }
        });
    }

    void HistoryController::act(HistoryView& view, HistoryView::Action action, const newui::Point& at)
    {
        using Action = HistoryView::Action;
        Tab* tab = tabOf(view);
        if (tab == nullptr || !tab->model->selected())
        {
            return;
        }
        const HistoryModel& model = *tab->model;
        const git::Commit commit = model.history().commits[*model.selected()];
        const std::string shown = commit.id.substr(0, HistoryModel::kShortId);
        const git::ComparedFile* file = view.selectedFile() < model.files().size() ? &model.files()[view.selectedFile()] : model.change();
        switch (action)
        {
        case Action::ShowChanges:
            if (file != nullptr)
            {
                diffs_->showCompared(*file, shown + " " + commit.subject);
            }
            else
            {
                git_->say(model.filesRead() ? "The commit changed no files" : "Its files are still being read");
            }
            break;
        case Action::Compare:
            if (model.isOfFile())
            {
                compareFile(model);
            }
            else
            {
                compare(model);
            }
            break;
        case Action::Branch:
            branches_->createFrom(commit.id, shown);
            break;
        case Action::Graph:
        {
            Tab& graph = openTab({});
            graph.wantedCommit = commit.id;
            refresh(graph);
            break;
        }
        case Action::FileHistory:
            if (file != nullptr)
            {
                showFile(file->path);
            }
            break;
        case Action::CopyId:
            newui::ClipboardManager::setText(newui::utf8ToUtf16(commit.id), &view);
            git_->say("Copied " + commit.id);
            break;
        case Action::Menu:
            showMenu(view, { { "&Show Changes", Action::ShowChanges }, { "&Compare With What Is Checked Out", Action::Compare },
                             model.isOfFile() ? std::pair<std::string, Action>{ "Show in &Graph", Action::Graph } : std::pair<std::string, Action>{ "&Branch From Here...", Action::Branch },
                             { "Copy &Id", Action::CopyId } }, at);
            break;
        case Action::FileMenu:
            showMenu(view, { { "&Show Changes", Action::ShowChanges }, { "&History of This File", Action::FileHistory } }, at);
            break;
        }
    }

    void HistoryController::showMenu(HistoryView& view, const std::vector<std::pair<std::string, HistoryView::Action>>& entries, const newui::Point& at)
    {
        const std::uint64_t id = tabOf(view)->id;
        auto* menu = createOwned<newui::MenuItem>();
        for (const auto& [text, action] : entries)
        {
            auto* item = new newui::MenuItem(text);
            menu->addChild(item);
            item->onClick.add([this, action = action, id](newui::MenuItem&) {
                newui::RunLoop::current().post(this, [this, action, id]() {   // after the menu has closed
                    const Tab* tab = tabOf(id);
                    HistoryView* shown = tab != nullptr ? viewOf(*tab) : nullptr;
                    if (shown != nullptr)
                    {
                        act(*shown, action, newui::Point());
                    }
                });
                return newui::SyncReturn::Handled;
            });
        }
        newui::ContextMenu popup;
        popup.show(context_->frame->rootView().windowHandle(), *menu, static_cast<int>(at.x), static_cast<int>(at.y));
        menu->free();
    }

    void HistoryController::compareFile(const HistoryModel& model)
    {
        const git::ComparedFile& change = *model.change();
        if (*model.selected() == 0)
        {
            git_->say("Nothing has changed the file since");
            return;
        }
        git::ComparedFile file;
        file.state = git::FileState::Modified;
        file.path = model.file();
        file.oldPath = change.path != model.file() ? change.path : std::string();
        file.from = change.state == git::FileState::Deleted ? std::string() : change.to;
        file.to = model.history().changes.front().state == git::FileState::Deleted ? std::string() : model.history().head;
        const git::Commit& commit = model.history().commits[*model.selected()];
        diffs_->showCompared(file, "Changed since " + commit.id.substr(0, HistoryModel::kShortId) + " " + commit.subject);
    }

    void HistoryController::compare(const HistoryModel& model)
    {
        const git::Commit& commit = model.history().commits[*model.selected()];
        const std::string& head = model.history().head;
        if (head.empty() || head == commit.id)
        {
            git_->say("That is the commit that is checked out");
            return;
        }
        git_->read<git::Comparison>(this, [from = commit.id, head](git::Client& client) { return git::compareCommits(client, from, head); },
                                    [this, title = "Changed since " + commit.id.substr(0, HistoryModel::kShortId) + " " + commit.subject](git::Comparison comparison) {
            if (!comparison.ok || comparison.files.empty())
            {
                git_->say(comparison.ok ? "There are no differences" : "git can't compare them");
                return;
            }
            picker_.set(title, std::move(comparison.files));
            quickPick_->open(picker_);
        });
    }
}
