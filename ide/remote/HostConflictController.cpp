#include "HostConflictController.h"

#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "../OutputController.h"
#include "../git/GitDiffController.h"
#include "../git/MergeFile.h"
#include "HostFolderController.h"

#include <CppEditor.h>
#include <DocumentTabs.h>

#include <git/changes.h>

#include <newui/dialogs.h>
#include <newui/frame.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace codetools
{
    using CodeToolsVsix::CppEditor;

    void HostConflictController::bind(IdeContext& context, HostFolderController& folders)
    {
        context_ = &context;
        folders_ = &folders;
        context.commands->add(hostCommand({ "remote.conflicts", [this]() { openNext(); }, [this]() { return !folders_->conflicts().empty(); } }));
        // Posted: the folder's work goes on first.
        connect(folders.onConflicts, [this](HostFolderController&, const std::vector<std::string>&) {
            newui::RunLoop::current().post(this, [this]() { openNext(); });
            return newui::SyncReturn::Handled;
        });
        connect(folders.onSettled, [this](HostFolderController&) {
            newui::RunLoop::current().post(this, [this]() { openNext(); });
            return newui::SyncReturn::Handled;
        });
        connect(context.documents->onSaved, [this](DocumentsController&, const std::string& file) {
            // It isn't sent until the user has decided.
            const std::string relative = folders_->relativeOf(file);
            if (!relative.empty() && folders_->conflict(relative) && viewOf(relative) == nullptr)
            {
                newui::RunLoop::current().post(this, [this, relative]() { open(relative); });
            }
            return newui::SyncReturn::Ignored;
        });
    }

    void HostConflictController::shutdown()
    {
        if (worker_.joinable())
        {
            worker_.join();
        }
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void HostConflictController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    std::wstring HostConflictController::tabPath(const std::string& relative) const
    {
        return folders_->local(relative).wstring() + L" (merge with " + newui::utf8ToWide(folders_->hostName()) + L")";
    }

    MergeView* HostConflictController::viewOf(const std::string& relative) const
    {
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        const std::optional<std::size_t> at = tabs.find(tabPath(relative));
        const auto* editor = at ? dynamic_cast<MergeEditor*>(tabs.editorAt(*at)) : nullptr;
        return editor != nullptr ? editor->view() : nullptr;
    }

    void HostConflictController::openNext()
    {
        const std::vector<std::string> files = folders_->conflicts();
        if (!files.empty())
        {
            open(files.front());
        }
    }

    void HostConflictController::open(const std::string& relative)
    {
        const std::optional<remote::HostCopy::Conflict> conflict = folders_->conflict(relative);
        if (!conflict || !reading_.empty())
        {
            return;
        }
        const std::string& host = folders_->hostName();
        if (MergeView* view = viewOf(relative))
        {
            const auto known = shown_.find(relative);
            if (view->isChanged() || (known != shown_.end() && known->second == conflict->sum))
            {
                context_->documents->tabs().open(tabPath(relative), DocumentType::Merge);   // selects it
                return;
            }
        }
        if (conflict->gone)
        {
            ask(relative, relative + " was changed here and deleted on " + host + ".\n\nYes: write it there again\nNo: delete it here too\nCancel: decide later");
            return;
        }
        const std::string choices = "\n\nYes: keep the one here, and replace the one on " + host + "\nNo: take the one from " + host + ", and lose the one here\nCancel: decide later";
        std::wstring unused;
        const std::optional<std::wstring> now = git::textOf(conflict->theirs, unused) && conflict->theirs.size() <= GitDiffController::kMaxFileBytes / 3
                                                    ? mergefile::textNow(context_->documents->tabs(), folders_->local(relative).wstring(), true)
                                                    : std::nullopt;
        if (!now)
        {
            ask(relative, relative + " was changed here and on " + host + ", and can't be merged by line." + choices);
            return;
        }
        if (worker_.joinable())
        {
            worker_.join();   // reading_ is empty: it has ended
        }
        reading_ = relative;
        worker_ = std::thread([this, relative, conflict = *conflict, now = *now, label = newui::utf8ToWide(host), language = GitDiffController::syntaxOf(relative).language,
                               loop = &newui::RunLoop::current()]() {
            auto data = std::make_shared<MergeData>();
            std::wstring theirs;
            std::wstring base;
            git::textOf(conflict.theirs, theirs);
            git::textOf(conflict.base, base);
            // As git would leave the file: that is what the merge editor starts from.
            data->current = git::mergedText(now, base, theirs, L"here", label);
            data->read(newui::wideToUtf8(now), conflict.base, conflict.theirs, language);
            loop->post(this, [this, relative, sum = conflict.sum, data]() {
                reading_.clear();
                show(relative, sum, data);
            });
        });
    }

    void HostConflictController::show(const std::string& relative, const std::string& sum, const std::shared_ptr<MergeData>& data)
    {
        if (!folders_->conflict(relative))
        {
            return;   // another folder is open
        }
        if (!data->note.empty())
        {
            say(relative + ": " + data->note);
            return;
        }
        shown_[relative] = sum;
        if (MergeView* view = viewOf(relative))
        {
            view->setData(data);
            context_->documents->tabs().open(tabPath(relative), DocumentType::Merge);
            return;
        }
        context_->documents->tabs().openNew(tabPath(relative), DocumentType::Merge, [&](CodeToolsVsix::NativeEditor& made) {
            auto* editor = dynamic_cast<MergeEditor*>(&made);
            MergeView* view = editor != nullptr ? editor->view() : nullptr;
            if (view == nullptr)
            {
                return false;
            }
            view->setFile(relative, CppEditor::appearanceLanguage(CppEditor::fileKindFor(newui::utf8ToWide(relative))));
            view->setNames({ "Mine: the copy here", folders_->hostName() + ": " + folders_->hostPath(), "Mine", "Host" });
            view->setPurpose("Save and Send", false);
            connect(view->onSave, [this](MergeView& sender, bool& ok) {
                ok = save(sender);
                return newui::SyncReturn::Handled;
            });
            connect(view->onStage, [this](MergeView& sender) {
                newui::RunLoop::current().post(this, [this, relative = sender.relative()]() {
                    if (MergeView* now = viewOf(relative))
                    {
                        save(*now);
                    }
                });
                return newui::SyncReturn::Handled;
            });
            connect(view->onSay, [this](MergeView&, const std::string& text) {
                say(text);
                return newui::SyncReturn::Handled;
            });
            connect(view->onLayoutChosen, [this](MergeView&, bool middle) {
                onLayoutChosen(*this, middle);
                return newui::SyncReturn::Handled;
            });
            connect(view->onStateChanged, [this](MergeView&) {
                context_->commands->invalidate();
                return newui::SyncReturn::Ignored;
            });
            view->setData(data);
            return true;
        });
        say(relative + " was changed here and on " + folders_->hostName() + ": nothing is overwritten. Merge the two, then Save and Send.");
    }

    void HostConflictController::ask(const std::string& relative, const std::string& question)
    {
        const std::string sum = folders_->conflict(relative)->sum;
        const newui::DialogResult answer = newui::Dialog::showMessageBox(context_->frame->frameHandle(), question, "Changed on Both Sides", newui::MessageBoxButtons::YesNoCancel,
                                                                         newui::MessageBoxIcon::Warning);
        if ((answer == newui::DialogResult::Yes || answer == newui::DialogResult::No) && folders_->conflict(relative))
        {
            folders_->settle(relative, sum, answer == newui::DialogResult::Yes);
        }
    }

    bool HostConflictController::save(MergeView& view)
    {
        const std::string relative = view.relative();
        const auto shown = shown_.find(relative);
        if (view.result().openCount() > 0 || shown == shown_.end())
        {
            say("Settle every conflict in " + relative + " first. The file stays as it is until then.");
            return false;
        }
        const std::string sum = shown->second;
        const std::wstring mine = view.data()->merge.endsWithBreak ? L"\n" : L"";
        std::wstring before;
        for (const std::wstring& line : view.data()->merge.mine)
        {
            before += line + L"\n";
        }
        if (mine.empty() && !before.empty())
        {
            before.pop_back();
        }
        if (!mergefile::write(*context_, view, folders_->local(relative).wstring(), before, [this, &view, relative]() { return viewOf(relative) == &view; }, [this](const std::string& text) { say(text); }))
        {
            return false;
        }
        folders_->settle(relative, sum, true);
        // Not from inside its own event.
        newui::RunLoop::current().post(this, [this, relative, path = tabPath(relative)]() {
            shown_.erase(relative);
            const std::optional<std::size_t> at = context_->documents->tabs().find(path);
            if (at)
            {
                context_->documents->tabs().close(*at);
            }
        });
        return true;
    }

    void HostConflictController::say(const std::string& text)
    {
        context_->status(text);
        OutputController::append(text);
    }
}
