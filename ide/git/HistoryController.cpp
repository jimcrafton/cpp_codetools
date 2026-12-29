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
        model_ = createOwned<HistoryModel>();
        connect(model_->onSelected, [this](HistoryModel&) {
            readFiles();
            return newui::SyncReturn::Ignored;
        });
        for (auto* changed : { &git.onStatusRead, &git.onCommittedChanged })
        {
            connect(*changed, [this](GitController&) {
                refresh();
                return newui::SyncReturn::Ignored;
            });
        }
        context_->commands->add(mcpSafe({ "git.history", [this]() { show(); }, [this]() { return git_->model().ready(); } }));
    }

    void HistoryController::shutdown()
    {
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

    HistoryView* HistoryController::view() const
    {
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            if (const auto* editor = dynamic_cast<HistoryEditor*>(tabs.editorAt(i)))
            {
                return editor->view();
            }
        }
        return nullptr;
    }

    std::wstring HistoryController::tabPath() const
    {
        const std::filesystem::path& root = git_->model().root();
        return (root / (L"History of " + root.filename().wstring())).wstring();
    }

    void HistoryController::show(const std::string& branch)
    {
        if (!git_->model().ready())
        {
            return;
        }
        wantedBranch_ = branch;
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        if (view() != nullptr && tabs.find(tabPath()))
        {
            tabs.open(tabPath(), DocumentType::History);   // selects it
        }
        else
        {
            startOver();
            model_->setNote("Reading...");
            const bool folded = Settings::instance().getString(Settings::kHistoryShows) != L"every commit";
            model_->setFolded(folded);
            tabs.openNew(tabPath(), DocumentType::History, [this](CodeToolsVsix::NativeEditor& made) {
                auto* editor = dynamic_cast<HistoryEditor*>(&made);
                if (editor == nullptr || editor->view() == nullptr)
                {
                    return false;
                }
                HistoryView& view = *editor->view();
                view.bind(*model_);
                connect(view.onAction, [this](HistoryView& sender, HistoryView::Action action, const newui::Point& at) {
                    act(sender, action, at);
                    return newui::SyncReturn::Handled;
                });
                connect(view.onFoldChosen, [this](HistoryView&, bool folded) {
                    onFoldChosen(*this, folded);
                    return newui::SyncReturn::Handled;
                });
                return true;
            });
        }
        refresh();
    }

    void HistoryController::refresh()
    {
        if (view() == nullptr)
        {
            return;
        }
        if (!git_->model().ready())
        {
            startOver();
            model_->setNote("No repository is open");
            return;
        }
        if (reading_)   // one at a time, and it is let finish: the status may be read more often than a long history can be
        {
            again_ = true;
            return;
        }
        reading_ = true;
        struct Read
        {
            std::string stamp;
            std::optional<git::History> history;   // none: as it was
        };
        git_->read<std::shared_ptr<Read>>(this, [was = stamp_](git::Client& client) {
            auto read = std::make_shared<Read>();
            read->stamp = git::historyStamp(client);
            if (read->stamp != was || was.empty())
            {
                read->history = git::readHistory(client);
            }
            return read;
        }, [this, asked = readings_](std::shared_ptr<Read> read) {
            if (asked != readings_)
            {
                return;
            }
            reading_ = false;
            if (read->history)
            {
                stamp_ = read->stamp;
                model_->set(std::move(*read->history), static_cast<std::int64_t>(std::time(nullptr)));
            }
            if (!wantedBranch_.empty())
            {
                const git::Ref* ref = model_->history().refNamed(wantedBranch_);
                const std::size_t tip = ref != nullptr ? model_->graph().indexOf(ref->commit) : git::CommitGraph::kNone;
                if (tip != git::CommitGraph::kNone)
                {
                    model_->setBranch(wantedBranch_);
                    model_->select(tip);
                }
                wantedBranch_.clear();
            }
            if (std::exchange(again_, false))
            {
                refresh();
            }
        });
    }

    void HistoryController::startOver()
    {
        stamp_.clear();
        ++readings_;
        reading_ = false;
        again_ = false;
    }

    void HistoryController::readFiles()
    {
        const std::uint64_t asked = ++*filesWanted_;
        const std::optional<std::size_t> at = model_->selected();
        if (!at)
        {
            return;
        }
        git_->read<git::Comparison>(this, [commit = model_->history().commits[*at], asked, wanted = filesWanted_](git::Client& client) {
            return *wanted == asked ? git::filesOf(client, commit) : git::Comparison();
        }, [this, asked, at = *at](git::Comparison comparison) {
            if (*filesWanted_ == asked)
            {
                model_->setFiles(at, std::move(comparison.files));
            }
        });
    }

    void HistoryController::act(HistoryView& view, HistoryView::Action action, const newui::Point& at)
    {
        const git::Commit& commit = model_->history().commits[*model_->selected()];
        const std::string shown = commit.id.substr(0, HistoryModel::kShortId);
        switch (action)
        {
        case HistoryView::Action::ShowChanges:
            if (view.selectedFile() < model_->files().size())
            {
                diffs_->showCompared(model_->files()[view.selectedFile()], shown + " " + commit.subject);
            }
            else
            {
                git_->say(model_->filesRead() ? "The commit changed no files" : "Its files are still being read");
            }
            break;
        case HistoryView::Action::Compare:
            compare(commit);
            break;
        case HistoryView::Action::Branch:
            branches_->createFrom(commit.id, shown);
            break;
        case HistoryView::Action::CopyId:
            newui::ClipboardManager::setText(newui::utf8ToUtf16(commit.id), &view);
            git_->say("Copied " + commit.id);
            break;
        case HistoryView::Action::Menu:
            showMenu(view, at);
            break;
        }
    }

    void HistoryController::showMenu(HistoryView& view, const newui::Point& at)
    {
        using Action = HistoryView::Action;
        auto* menu = createOwned<newui::MenuItem>();
        for (const auto& [text, action] : { std::pair<const char*, Action>{ "&Show Changes", Action::ShowChanges }, { "&Compare With What Is Checked Out...", Action::Compare },
                                            { "&Branch From Here...", Action::Branch }, { "Copy &Id", Action::CopyId } })
        {
            auto* item = new newui::MenuItem(text);
            menu->addChild(item);
            item->onClick.add([this, action = action, at = &view](newui::MenuItem&) {
                newui::RunLoop::current().post(this, [this, action, at]() {   // after the menu has closed
                    if (HistoryController::view() == at && model_->selected())
                    {
                        act(*at, action, newui::Point());
                    }
                });
                return newui::SyncReturn::Handled;
            });
        }
        newui::ContextMenu popup;
        popup.show(context_->frame->rootView().windowHandle(), *menu, static_cast<int>(at.x), static_cast<int>(at.y));
        menu->free();
    }

    void HistoryController::compare(const git::Commit& commit)
    {
        const std::string& head = model_->history().head;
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
