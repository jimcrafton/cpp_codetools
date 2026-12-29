#include "GitEditorController.h"

#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "GitController.h"
#include "GitModel.h"

#include <CppEditor.h>
#include <DocumentTabs.h>
#include <Settings.h>

#include <newui/frame.h>
#include <newui/keyboard_constants.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/textfolding.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <algorithm>
#include <ctime>
#include <set>

namespace codetools
{
    using CodeToolsVsix::CppEditor;
    using CodeToolsVsix::EditStatus;
    using CodeToolsVsix::Settings;

    void GitEditorController::bind(IdeContext& context, GitController& git)
    {
        context_ = &context;
        git_ = &git;
        loop_ = &newui::RunLoop::current();
        connect(git.onCommittedChanged, [this](GitController&) {
            for (auto& [editor, tracked] : tracked_)
            {
                tracked.asked = false;   // the bars stay until the new text is there
                tracked.blame.clear();
            }
            noteAsked_ = false;
            return newui::SyncReturn::Ignored;
        });
        connect(Settings::instance().onChanged, [this](Settings&, const std::string&) {
            noteAsked_ = false;
            return newui::SyncReturn::Ignored;
        });
        const auto changed = [this]() {
            const auto it = tracked_.find(active());
            return it != tracked_.end() && !it->second.changes.empty();
        };
        context.commands->add(mcpSafe({ "git.nextChange", [this]() { step(1); }, changed, newui::vkF5, newui::kmAlt }));
        context.commands->add(mcpSafe({ "git.previousChange", [this]() { step(-1); }, changed, newui::vkF5, newui::kmAlt | newui::kmShift }));
        context.commands->add({ "git.showChange", [this]() {
            CppEditor* editor = active();
            const Tracked& tracked = tracked_.at(editor);
            const std::size_t line = caretLine_;
            for (std::size_t i = 0; i < tracked.changes.size(); ++i)
            {
                const git::LineChange& change = tracked.changes[i];
                if (line >= change.newFirst && line < change.newFirst + (change.newCount > 0 ? change.newCount : 1))
                {
                    showPeek(*editor, i);
                    return;
                }
            }
            git_->say("The caret's line has not changed since the last commit");
        }, changed });
    }

    void GitEditorController::start()
    {
        loop_->postDelayed(this, kPoll, [this]() {
            poll();
            return false;   // repeats
        });
    }

    void GitEditorController::shutdown()
    {
        worker_.stop();
        if (loop_ != nullptr)
        {
            loop_->cancelPosts(this);
        }
        tracked_.clear();
    }

    void GitEditorController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    CppEditor* GitEditorController::active() const
    {
        return dynamic_cast<CppEditor*>(context_->documents->tabs().activeEditor());
    }

    GitEditorController::Tracked* GitEditorController::trackedAt(CppEditor* editor, const std::string& path)
    {
        const std::optional<std::size_t> tab = context_->documents->tabs().find(newui::utf8ToWide(path));
        const auto it = tracked_.find(editor);
        return tab && context_->documents->tabs().editorAt(*tab) == editor && it != tracked_.end() && it->second.path == path ? &it->second : nullptr;
    }

    void GitEditorController::poll()
    {
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        const bool ready = git_->model().ready();
        std::set<CppEditor*> open;
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            auto* editor = dynamic_cast<CppEditor*>(tabs.editorAt(i));
            if (editor == nullptr || editor->textControl() == nullptr)
            {
                continue;
            }
            open.insert(editor);
            hook(*editor, newui::wideToUtf8(tabs.pathAt(i)));
            Tracked& tracked = tracked_[editor];
            if (!ready)
            {
                if (!tracked.spec.empty() || tracked.committed != nullptr)
                {
                    tracked.relative.clear();
                    tracked.spec.clear();
                    tracked.committed.reset();
                    tracked.asked = false;
                    tracked.changes.clear();
                    clearMarks(*editor);
                }
                continue;
            }
            askCommitted(*editor, tracked);
            compare(*editor, tracked);
        }
        for (auto it = tracked_.begin(); it != tracked_.end();)
        {
            it = open.count(it->first) != 0 ? std::next(it) : tracked_.erase(it);
        }
        followCaret();
    }

    void GitEditorController::hook(CppEditor& editor, const std::string& path)
    {
        const auto found = tracked_.find(&editor);
        // A new editor may be where a closed one was: its connections then ended themselves.
        if (found != tracked_.end() && found->second.path == path && !found->second.connections.empty() && found->second.connections.front().connected())
        {
            return;
        }
        Tracked& tracked = tracked_[&editor];
        tracked = Tracked();
        tracked.path = path;
        newui::TextFoldingController* folding = editor.textControl()->foldingController();
        tracked.connections.emplace_back(folding->onChangeMarkClicked.add([this, at = &editor, path](newui::TextFoldingController&, std::size_t index) {
            loop_->post(this, [this, at, path, index]() {
                const Tracked* now = trackedAt(at, path);
                if (now != nullptr && index < now->changes.size())
                {
                    showPeek(*at, index);
                }
            });
            return newui::SyncReturn::Handled;
        }));
    }

    void GitEditorController::clearMarks(CppEditor& editor)
    {
        newui::TextFoldingController* folding = editor.textControl()->foldingController();
        folding->setChangeMarks({});
        folding->setChangeLaneVisible(false);
        context_->commands->invalidate();
    }

    void GitEditorController::askCommitted(CppEditor& editor, Tracked& tracked)
    {
        const GitModel& model = git_->model();
        if (tracked.relative.empty() && !tracked.asked)
        {
            tracked.relative = model.relative(tracked.path);
        }
        std::string spec;
        if (!tracked.relative.empty())
        {
            const git::StatusEntry* entry = model.entryOf(tracked.relative);
            const bool committed = !model.status().commit.empty() && (entry == nullptr || (!entry->untracked && !entry->ignored));
            spec = committed ? "HEAD:" + (entry != nullptr && !entry->oldPath.empty() ? entry->oldPath : tracked.relative) : std::string();
        }
        if (tracked.asked && spec == tracked.spec)
        {
            return;
        }
        tracked.asked = true;
        tracked.spec = spec;
        if (spec.empty() || editor.textControl()->model().snapshot().length() > kMostText)
        {
            tracked.committed.reset();
            tracked.changes.clear();
            clearMarks(editor);
            return;
        }
        using Text = std::shared_ptr<const std::wstring>;
        git_->read<Text>(this, [spec](git::Client& client) -> Text {
            const git::Output output = client.blob(spec);
            auto text = std::make_shared<std::wstring>();
            const bool usable = output.ok() && !git::isLfsPointer(output.out) && git::textOf(output.out, *text);
            return usable ? text : nullptr;
        }, [this, at = &editor, path = tracked.path, spec](Text text) {
            Tracked* now = trackedAt(at, path);
            if (now == nullptr || now->spec != spec)
            {
                return;
            }
            now->committed = std::move(text);
            now->compared = false;
            now->next = Clock::time_point();
            if (now->committed == nullptr)
            {
                now->changes.clear();
                clearMarks(*at);
                return;
            }
            at->textControl()->foldingController()->setChangeLaneVisible(true);
        });
    }

    void GitEditorController::compare(CppEditor& editor, Tracked& tracked)
    {
        const std::uint64_t version = editor.editVersion();
        if (tracked.committed == nullptr || tracked.comparing || (tracked.compared && tracked.version == version) || Clock::now() < tracked.next)
        {
            return;
        }
        tracked.comparing = true;
        worker_.add([this, loop = loop_, at = &editor, path = tracked.path, version, committed = tracked.committed,
                     text = editor.textControl()->model().snapshot()]() {
            const auto started = Clock::now();
            auto changes = std::make_shared<std::vector<git::LineChange>>(git::changesOf(*committed, newui::toWideString(text.substring(0, text.length()))));
            const auto took = Clock::now() - started;
            loop->post(this, [this, at, path, version, committed, changes, took]() {
                Tracked* now = trackedAt(at, path);
                if (now == nullptr)
                {
                    return;
                }
                now->comparing = false;
                now->next = Clock::now() + took * kRest;
                if (now->committed != committed || at->editVersion() != version)
                {
                    return;   // the next poll compares again; the bars moved with the edit
                }
                now->compared = true;
                now->version = version;
                now->changes = std::move(*changes);
                std::vector<newui::ChangeMark> marks;
                for (const git::LineChange& change : now->changes)
                {
                    marks.push_back({ change.newFirst, change.newCount,
                                      change.added()     ? newui::ChangeMarkKind::Added
                                      : change.deleted() ? newui::ChangeMarkKind::Deleted
                                                         : newui::ChangeMarkKind::Changed });
                }
                at->textControl()->foldingController()->setChangeMarks(std::move(marks));
                context_->commands->invalidate();
            });
        });
    }

    void GitEditorController::showPeek(CppEditor& editor, std::size_t index)
    {
        const Tracked& tracked = tracked_.at(&editor);
        if (!tracked.compared || tracked.version != editor.editVersion() || tracked.committed == nullptr)
        {
            return;   // typed since: the bars are about to change
        }
        const git::LineChange& change = tracked.changes[index];
        ChangePeek::Content content;
        const std::string lines = change.newCount > 1 ? "Lines " + std::to_string(change.newFirst + 1) + "-" + std::to_string(change.newFirst + change.newCount)
                                                      : "Line " + std::to_string(change.newFirst + 1);
        content.title = change.deleted() ? std::to_string(change.oldCount) + (change.oldCount == 1 ? " line" : " lines") + " deleted before line " +
                                               std::to_string(change.newFirst + 1)
                                         : lines + (change.added() ? " added" : " changed; as committed:");
        content.title += "   (" + std::to_string(index + 1) + " of " + std::to_string(tracked.changes.size()) + ")";
        content.oldText = git::takeBack(*tracked.committed, L"", { change.oldFirst, change.oldCount, 0, 0 }).text;
        while (!content.oldText.empty() && content.oldText.back() == L'\n' && change.oldCount > 0 &&
               static_cast<std::size_t>(std::count(content.oldText.begin(), content.oldText.end(), L'\n')) >= change.oldCount)
        {
            content.oldText.pop_back();
        }
        content.several = tracked.changes.size() > 1;

        newui::TextFoldingController& folding = *editor.textControl()->foldingController();
        const newui::text::PieceTree text = editor.textControl()->model().snapshot();
        const std::size_t line = change.newFirst < text.lineCount() ? change.newFirst : text.lineCount() - 1;
        const newui::Rect row = folding.documentRectAt(text.lineStart(line));
        const newui::Rect lane = folding.changeLane();
        const newui::Rect local(lane.left(), folding.textArea().top() + row.top() - folding.scrollOffsetY(), lane.width(), row.height());
        ChangePeek* peek = ChangePeek::show(*context_->frame, editor.textControl()->localToScreen(local), content);
        if (peek == nullptr)
        {
            return;
        }
        connect(peek->onAction, [this, at = &editor, path = tracked.path, index, version = tracked.version](ChangePeek&, ChangePeek::Action action) {
            // Once the peek has gone: it gives the keyboard back.
            loop_->post(this, [this, at, path, index, version, action]() { peekAction(at, path, index, version, action); });
            return newui::SyncReturn::Handled;
        });
    }

    void GitEditorController::peekAction(CppEditor* editor, const std::string& path, std::size_t index, std::uint64_t version, ChangePeek::Action action)
    {
        const Tracked* tracked = trackedAt(editor, path);
        if (tracked == nullptr || !tracked->compared || tracked->version != version || editor->editVersion() != version || index >= tracked->changes.size())
        {
            return;
        }
        const std::size_t count = tracked->changes.size();
        switch (action)
        {
        case ChangePeek::Action::Revert:
            revert(*editor, *tracked, index);
            break;
        case ChangePeek::Action::Stage:
            if (editor->isDirty())
            {
                git_->say("Save the file first: what is saved gets staged");
                break;
            }
            onStageChange(*this, path, tracked->changes[index]);
            break;
        case ChangePeek::Action::Diff:
            onShowDiff(*this, path);
            break;
        case ChangePeek::Action::Next:
        case ChangePeek::Action::Previous:
        {
            const std::size_t to = action == ChangePeek::Action::Next ? (index + 1) % count : (index + count - 1) % count;
            goTo(*editor, *tracked, to);
            loop_->post(this, [this, editor, path, to]() {   // once it has scrolled
                const Tracked* now = trackedAt(editor, path);
                if (now != nullptr && to < now->changes.size())
                {
                    showPeek(*editor, to);
                }
            });
            break;
        }
        }
    }

    void GitEditorController::revert(CppEditor& editor, const Tracked& tracked, std::size_t index)
    {
        const newui::text::PieceTree text = editor.textControl()->model().snapshot();
        const git::Replacement back = git::takeBack(*tracked.committed, newui::toWideString(text.substring(0, text.length())), tracked.changes[index]);
        const EditStatus done = editor.applyEdits(tracked.version, { { back.offset, back.length, back.text } });
        git_->say(done == EditStatus::Ok ? "The change was taken back; Undo brings it again" : "The change can't be taken back: the text can't be edited");
    }

    void GitEditorController::goTo(CppEditor& editor, const Tracked& tracked, std::size_t index)
    {
        const std::wstring line = std::to_wstring(tracked.changes[index].newFirst + 1) + L":1";
        EditorCommandArgs args{};
        args.text1 = line.c_str();
        args.text1Length = line.size();
        editor.execCommand(EditorCommand::GotoLine, 0, &args);
        git_->say("Change " + std::to_string(index + 1) + " of " + std::to_string(tracked.changes.size()));
    }

    void GitEditorController::step(int direction)
    {
        CppEditor* editor = active();
        const auto it = tracked_.find(editor);
        CodeToolsVsix::NativeEditor::ViewPosition at;
        if (it == tracked_.end() || it->second.changes.empty() || !editor->viewPosition(at))
        {
            return;
        }
        const std::vector<git::LineChange>& changes = it->second.changes;
        const std::size_t line = at.line - 1;
        std::size_t to = direction > 0 ? 0 : changes.size() - 1;   // around the ends
        for (std::size_t i = 0; i < changes.size(); ++i)
        {
            const std::size_t k = direction > 0 ? i : changes.size() - 1 - i;
            if (direction > 0 ? changes[k].newFirst > line : changes[k].newFirst < line)
            {
                to = k;
                break;
            }
        }
        goTo(*editor, it->second, to);
    }

    void GitEditorController::clearNote()
    {
        if (!noteShown_)
        {
            return;
        }
        noteShown_ = false;
        for (auto& [editor, tracked] : tracked_)
        {
            if (!editor->textControl()->controller().lineNote().text.empty())
            {
                editor->textControl()->controller().setLineNote({});
            }
        }
    }

    void GitEditorController::followCaret()
    {
        CppEditor* editor = active();
        CodeToolsVsix::NativeEditor::ViewPosition at;
        if (editor == nullptr || !editor->viewPosition(at))
        {
            clearNote();
            caretEditor_ = nullptr;
            return;
        }
        const std::size_t line = at.line - 1;
        const bool wanted = Settings::instance().getBool(Settings::kGitBlame);
        if (!wanted)
        {
            clearNote();
        }
        if (editor != caretEditor_ || line != caretLine_ || editor->editVersion() != caretVersion_)
        {
            clearNote();
            caretEditor_ = editor;
            caretLine_ = line;
            caretVersion_ = editor->editVersion();
            caretSince_ = Clock::now();
            noteAsked_ = false;
            return;
        }
        const auto it = tracked_.find(editor);
        if (noteAsked_ || it == tracked_.end() || Clock::now() - caretSince_ < kBlamePause || !wanted)
        {
            return;
        }
        Tracked& tracked = it->second;
        if (tracked.committed == nullptr || !tracked.compared || tracked.version != caretVersion_)
        {
            return;   // asked again at the next poll
        }
        noteAsked_ = true;
        std::size_t committedLine = 0;
        if (!git::oldLineOf(tracked.changes, line, committedLine))
        {
            showBlame(*editor, line, nullptr);
            return;
        }
        const auto known = tracked.blame.find(committedLine);
        if (known != tracked.blame.end())
        {
            showBlame(*editor, line, &known->second);
            return;
        }
        const std::string range = std::to_string(committedLine + 1) + "," + std::to_string(committedLine + 1);
        const std::string file = tracked.spec.substr(tracked.spec.find(':') + 1);
        git_->read<std::vector<git::BlameLine>>(this, [range, file](git::Client& client) {
            const git::Output output = client.query({ "blame", "--porcelain", "--no-textconv", "-L", range, "HEAD", "--", file });
            return output.ok() ? git::parseBlame(output.out) : std::vector<git::BlameLine>();
        }, [this, at = editor, path = tracked.path, line, committedLine, spec = tracked.spec, committed = tracked.committed](std::vector<git::BlameLine> found) {
            Tracked* now = trackedAt(at, path);
            if (now == nullptr || now->committed != committed || found.empty())
            {
                return;   // also past the last line of the file
            }
            now->blame[committedLine] = found.front();
            if (caretEditor_ == at && caretLine_ == line && at->editVersion() == caretVersion_ && active() == at)
            {
                showBlame(*at, line, &found.front());
            }
        });
    }

    void GitEditorController::showBlame(CppEditor& editor, std::size_t line, const git::BlameLine* blame)
    {
        const newui::text::PieceTree text = editor.textControl()->model().snapshot();
        if (line >= text.lineCount())
        {
            return;
        }
        newui::text::LineAnnotation note;
        note.offset = text.lineStart(line);
        note.text = blame == nullptr ? "Not committed yet"
                                     : blame->author + ", " + git::relativeDate(blame->time, static_cast<std::int64_t>(std::time(nullptr))) + ": " + blame->summary;
        note.color = newui::UIColorManager::colorFor(newui::UIColorRole::MutedText);
        editor.textControl()->controller().setLineNote(note);
        noteShown_ = true;
    }
}
