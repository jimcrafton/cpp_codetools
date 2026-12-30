#include "MergeController.h"

#include "../ClaudeController.h"
#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "ConflictController.h"
#include "GitController.h"
#include "GitDiffController.h"
#include "GitModel.h"
#include "MergeResultModel.h"

#include <CppEditor.h>
#include <DocumentTabs.h>

#include <claudepanel/context_chips.h>

#include <newui/dialogs.h>
#include <newui/dockcontroller.h>
#include <newui/frame.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <algorithm>

namespace codetools
{
    using CodeToolsVsix::CppEditor;

    namespace
    {
        constexpr std::size_t kLinesAround = 12;   // of the result, for Claude
        constexpr const char* kPrompt =
            "Combine the two sides of the merge conflict in the context below into what the file should have there, with what both sides "
            "meant to change. Answer with those lines only, in one code fence, indented as they are: no conflict markers, no lines from "
            "around it, no explanation. Don't run or change anything.";

        std::string counted(std::size_t count, const std::string& one, const std::string& several)
        {
            return std::to_string(count) + " " + (count == 1 ? one : several);
        }

        std::wstring withoutReturns(std::wstring text)
        {
            std::size_t at = 0;
            while ((at = text.find(L"\r\n", at)) != std::wstring::npos)
            {
                text.erase(at, 1);
            }
            return text;
        }

        // With the line ends most of `like` has.
        std::wstring withEndsOf(const std::wstring& text, const std::wstring& like)
        {
            std::size_t returns = 0;
            std::size_t ends = 0;
            for (std::size_t i = 0; i < like.size(); ++i)
            {
                ends += like[i] == L'\n' ? 1 : 0;
                returns += like[i] == L'\n' && i > 0 && like[i - 1] == L'\r' ? 1 : 0;
            }
            if (returns * 2 <= ends)
            {
                return text;
            }
            std::wstring out;
            for (const wchar_t c : text)
            {
                out += c == L'\n' ? L"\r\n" : std::wstring(1, c);
            }
            return out;
        }

        // What makes `now` into `wanted`, and no more than that: the caret and the undo step stay small.
        CodeToolsVsix::TextEdit editBetween(const std::wstring& now, const std::wstring& wanted)
        {
            const std::size_t least = now.size() < wanted.size() ? now.size() : wanted.size();
            std::size_t start = 0;
            while (start < least && now[start] == wanted[start])
            {
                ++start;
            }
            while (start > 0 && now[start - 1] != L'\n')
            {
                --start;   // whole lines: not inside of a line end or a character
            }
            std::size_t end = 0;
            while (end < least - start && now[now.size() - 1 - end] == wanted[wanted.size() - 1 - end])
            {
                ++end;
            }
            while (end > 0 && now[now.size() - end - 1] != L'\n')
            {
                --end;
            }
            return { start, now.size() - start - end, wanted.substr(start, wanted.size() - start - end) };
        }

        std::string utf8Lines(const git::Lines& lines, std::size_t from = 0, std::size_t to = static_cast<std::size_t>(-1))
        {
            std::string text;
            for (std::size_t i = from; i < lines.size() && i < to; ++i)
            {
                text += newui::wideToUtf8(lines[i]) + "\n";
            }
            return text;
        }
    }

    void MergeController::bind(IdeContext& context, GitController& git, GitDiffController& diffs, ConflictController& conflicts, ClaudeController& claude)
    {
        context_ = &context;
        git_ = &git;
        conflicts_ = &conflicts;
        claude_ = &claude;
        loop_ = &newui::RunLoop::current();
        connect(diffs.onStepElsewhere, [this](GitDiffController&, int direction, bool& there) {
            MergeView* view = active();
            if (view == nullptr)
            {
                return newui::SyncReturn::Ignored;
            }
            there = view->conflictCount() > 0;
            if (there && direction != 0)
            {
                view->step(direction);
            }
            return newui::SyncReturn::Handled;
        });
        connect(claude.onTurnEnded, [this](ClaudeController&, const std::string& text) {
            if (asked_)
            {
                loop_->post(this, [this, text]() { answered(text); });
            }
            return newui::SyncReturn::Ignored;
        });
        context.commands->add(mcpSafe({ "git.mergeEditor", [this]() { open(conflicts_->activeFile()); }, [this]() { return !conflicts_->activeFile().empty(); } }));
    }

    void MergeController::start()
    {
        loop_->postDelayed(this, kPoll, [this]() {
            poll();
            return false;   // repeats
        });
    }

    void MergeController::shutdown()
    {
        if (loop_ != nullptr)
        {
            loop_->cancelPosts(this);
        }
    }

    void MergeController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    std::string MergeController::absolute(const std::string& relative) const
    {
        return git_->model().absolute(relative);
    }

    std::wstring MergeController::tabPath(const std::string& relative) const
    {
        return newui::utf8ToWide(absolute(relative) + " (merge)");
    }

    MergeView* MergeController::viewOf(const std::string& relative) const
    {
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        const std::optional<std::size_t> at = tabs.find(tabPath(relative));
        const auto* editor = at ? dynamic_cast<MergeEditor*>(tabs.editorAt(*at)) : nullptr;
        return editor != nullptr ? editor->view() : nullptr;
    }

    MergeView* MergeController::active() const
    {
        const auto* editor = dynamic_cast<MergeEditor*>(context_->documents->tabs().activeEditor());
        return editor != nullptr ? editor->view() : nullptr;
    }

    bool MergeController::isOpen(const MergeView* view) const
    {
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            const auto* editor = dynamic_cast<MergeEditor*>(tabs.editorAt(i));
            if (editor != nullptr && editor->view() == view)
            {
                return true;
            }
        }
        return false;
    }

    std::optional<std::wstring> MergeController::textNow(const std::string& relative, bool open) const
    {
        const std::wstring path = newui::utf8ToWide(absolute(relative));
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        const auto* editor = dynamic_cast<CppEditor*>(open ? tabs.openInBackground(path, DocumentType::CppSource) : tabs.bufferFor(path));
        if (editor == nullptr)
        {
            return std::nullopt;
        }
        return withoutReturns(editor->snapshot().text);
    }

    void MergeController::open(const std::string& relative)
    {
        if (relative.empty() || !git_->model().ready())
        {
            return;
        }
        if (MergeView* view = viewOf(relative))
        {
            context_->documents->tabs().open(tabPath(relative), DocumentType::Merge);   // selects it
            if (view->isChanged())
            {
                return;
            }
        }
        read(relative, true);
    }

    void MergeController::read(const std::string& relative, bool select)
    {
        const std::optional<std::wstring> now = textNow(relative, true);
        if (!now)
        {
            git_->say("This file can't be opened as text");
            return;
        }
        const lex::Language* language = GitDiffController::syntaxOf(relative).language;
        git_->read<std::shared_ptr<MergeData>>(this, [relative, language, current = *now](git::Client& client) {
            auto data = std::make_shared<MergeData>();
            data->current = current;
            // What git keeps while a file is in conflict: 1 is the text before both changes, which two new files don't have.
            const git::Output base = client.blob(":1:" + relative);
            const git::Output mine = client.blob(":2:" + relative);
            const git::Output theirs = client.blob(":3:" + relative);
            if (!mine.ok() || !theirs.ok())
            {
                data->note = !mine.ok() && !theirs.ok() ? "Git doesn't have this file in conflict any more" : "One side deleted this file: there is nothing to merge by line";
                return data;
            }
            if (mine.out.size() + theirs.out.size() + (base.ok() ? base.out.size() : 0) > GitDiffController::kMaxFileBytes)
            {
                data->note = "The file is too large to merge here";
                return data;
            }
            data->read(mine.out, base.ok() ? base.out : std::string(), theirs.out, language);
            return data;
        }, [this, relative, select](std::shared_ptr<MergeData> data) {
            if (!data->note.empty())
            {
                git_->say(data->note);
                return;
            }
            show(relative, std::move(data), select);
        });
    }

    void MergeController::show(const std::string& relative, std::shared_ptr<const MergeData> data, bool select)
    {
        MergeView* view = viewOf(relative);
        if (view != nullptr)
        {
            if (!view->isChanged())
            {
                name(*view);
                view->setData(std::move(data));
            }
            return;
        }
        if (!select)
        {
            return;   // closed meanwhile
        }
        context_->documents->tabs().openNew(tabPath(relative), DocumentType::Merge, [&](CodeToolsVsix::NativeEditor& made) {
            auto* editor = dynamic_cast<MergeEditor*>(&made);
            MergeView* shown = editor != nullptr ? editor->view() : nullptr;
            if (shown == nullptr)
            {
                return false;
            }
            shown->setFile(relative, CppEditor::appearanceLanguage(CppEditor::fileKindFor(newui::utf8ToWide(relative))));
            name(*shown);
            hook(*shown);
            shown->setData(data);
            return true;
        });
    }

    void MergeController::name(MergeView& view) const
    {
        const std::wstring none;
        const ConflictController::Names names = view.data() != nullptr ? conflicts_->names(view.data()->mineLabel, view.data()->theirsLabel) : conflicts_->names(none, none);
        view.setNames({ names.mine, names.theirs, names.shortMine, names.shortTheirs });
    }

    void MergeController::hook(MergeView& view)
    {
        connect(view.onSave, [this](MergeView& sender, bool& ok) {
            ok = save(sender);
            return newui::SyncReturn::Handled;
        });
        connect(view.onStage, [this](MergeView& sender) {
            loop_->post(this, [this, at = &sender]() {
                if (isOpen(at))
                {
                    stage(*at);
                }
            });
            return newui::SyncReturn::Handled;
        });
        connect(view.onAsk, [this](MergeView& sender, std::size_t part) {
            loop_->post(this, [this, at = &sender, part]() {
                if (isOpen(at))
                {
                    ask(*at, part);
                }
            });
            return newui::SyncReturn::Handled;
        });
        connect(view.onSay, [this](MergeView&, const std::string& text) {
            git_->say(text);
            return newui::SyncReturn::Handled;
        });
        connect(view.onLayoutChosen, [this](MergeView&, bool middle) {
            onLayoutChosen(*this, middle);
            return newui::SyncReturn::Handled;
        });
        connect(view.onStateChanged, [this](MergeView&) {
            context_->commands->invalidate();
            return newui::SyncReturn::Ignored;
        });
    }

    bool MergeController::save(MergeView& view)
    {
        const std::string relative = view.relative();
        const std::wstring path = newui::utf8ToWide(absolute(relative));
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        if (view.data() == nullptr || dynamic_cast<CppEditor*>(tabs.openInBackground(path, DocumentType::CppSource)) == nullptr)
        {
            git_->say("The file can't be written: it can't be opened as text");
            return false;
        }
        const auto find = [&]() { return dynamic_cast<CppEditor*>(tabs.bufferFor(path)); };
        const auto differs = [&]() {
            const std::optional<std::wstring> now = textNow(relative, false);
            return now && *now != view.current() && *now != view.savedText();
        };
        if (differs() &&
            newui::Dialog::showMessageBox(context_->frame->frameHandle(),
                relative + " was changed outside of the merge editor since it was opened here.\n\nReplace that with this result? Undo in the file's own tab brings it back.",
                "Merge", newui::MessageBoxButtons::YesNo, newui::MessageBoxIcon::Warning) != newui::DialogResult::Yes)
        {
            return false;
        }
        CppEditor* editor = find();   // the box runs the window's messages
        if (editor == nullptr || viewOf(relative) != &view)
        {
            return false;
        }
        const CodeToolsVsix::DocumentSnapshot now = editor->snapshot();
        const std::wstring wanted = withEndsOf(view.savedText(), now.text);
        if (wanted != now.text && editor->applyEdits(now.version, { editBetween(now.text, wanted) }) != CodeToolsVsix::EditStatus::Ok)
        {
            git_->say("The file can't be written: its text can't be edited");
            return false;
        }
        if (!context_->documents->saveFile(path))
        {
            return false;   // it said why
        }
        view.saved(textNow(relative, false).value_or(view.savedText()));
        const std::size_t open = view.result().openCount();
        git_->say(open > 0 ? "Saved " + relative + ", with markers around " + (open == 1 ? "the conflict that is" : "the " + std::to_string(open) + " conflicts that are") + " still open"
                           : "Saved " + relative);
        return true;
    }

    void MergeController::stage(MergeView& view)
    {
        const std::string relative = view.relative();
        if (view.hasNext())
        {
            for (const std::string& file : conflicts_->unsettled())
            {
                if (file != relative)
                {
                    open(file);
                    return;
                }
            }
            context_->commands->run("view.changes");
            return;
        }
        if (view.result().openCount() > 0 || !save(view))
        {
            return;
        }
        git_->act({ "Stage", { { { "--literal-pathspecs", "add", "--", relative } } }, true }, [this, relative](bool ok, const std::string&) {
            MergeView* view = viewOf(relative);
            if (!ok || view == nullptr || view->isChanged())
            {
                return;
            }
            staged_ = relative;
            const std::vector<std::string> files = conflicts_->unsettled();
            const std::size_t left = files.size() - static_cast<std::size_t>(std::count(files.begin(), files.end(), relative));
            const git::MergeState::Kind kind = git_->model().merge().kind;
            const bool rebase = kind == git::MergeState::Kind::Rebase;
            view->setNext(left > 0 ? "Staged. " + counted(left, "file", "files") + " to settle."
                                   : std::string("Staged. Every conflict is settled.") + (rebase ? " Go on in a terminal with git rebase --continue." : ""),
                          left > 0 ? "Next File" : rebase ? "" : kind == git::MergeState::Kind::Merge ? "Commit Merge..." : "Commit...");
        });
    }

    void MergeController::ask(MergeView& view, std::size_t part)
    {
        if (asked_ || part >= view.result().places().size())
        {
            git_->say("Claude is at another conflict");
            return;
        }
        const git::Merge& merge = view.data()->merge;
        const auto around = [&](std::size_t from, std::size_t to) {
            const newui::text::PieceTree text = view.result().snapshot();
            return git::splitLines(newui::toWideString(text.substring(from, to - from)));
        };
        const git::Lines above = around(part > 0 ? view.result().places()[part - 1].start : view.result().firstOffset(part), view.result().firstOffset(part));
        const std::size_t end = view.result().endOffset(part);
        const git::Lines below = around(end, part + 1 < merge.parts.size() ? view.result().endOffset(part + 1) : end);
        claudepanel::ContextChips::MergeSides sides;
        sides.above = utf8Lines(above, above.size() > kLinesAround ? above.size() - kLinesAround : 0);
        sides.below = utf8Lines(below, 0, kLinesAround);
        sides.before = utf8Lines(merge.linesOf(part, git::MergeSide::Base));
        sides.mine = utf8Lines(merge.linesOf(part, git::MergeSide::Mine));
        sides.theirs = utf8Lines(merge.linesOf(part, git::MergeSide::Theirs));
        const claudepanel::Chip chip = claudepanel::ContextChips::mergeConflict(view.relative(), sides);
        if (chip.cut)
        {
            git_->say("This conflict is too long to send to Claude");
            return;
        }
        context_->docks->showPanel("claude");
        if (!claude_->ask(kPrompt, { chip }))
        {
            return;   // it said why
        }
        asked_ = Asked{ view.relative(), view.data(), part };
        view.setWaiting(part);
    }

    void MergeController::answered(const std::string& answer)
    {
        if (!asked_)
        {
            return;
        }
        const Asked asked = *asked_;
        asked_.reset();
        MergeView* view = viewOf(asked.relative);
        if (view == nullptr || view->data() != asked.data)
        {
            return;   // closed, or read again
        }
        view->setWaiting(MergeView::kNoPart);
        const std::optional<std::string> code = claudepanel::ContextChips::fencedAnswer(answer);
        const git::Lines lines = git::splitLines(newui::utf8ToWide(code.value_or(std::string())));
        if (!code || git::hasMarkers(lines))
        {
            git_->say("Claude gave no lines for this conflict: its answer is in the Claude panel");
            return;
        }
        view->result().put(asked.part, lines);
        context_->documents->tabs().open(tabPath(asked.relative), DocumentType::Merge);
        git_->say("Claude's lines are in the result: read them. Undo takes them out");
    }

    void MergeController::poll()
    {
        if (asked_ && !claude_->turnActive())
        {
            // Stopped, or failed: nothing comes any more.
            if (MergeView* view = viewOf(asked_->relative); view != nullptr && view->data() == asked_->data)
            {
                view->setWaiting(MergeView::kNoPart);
            }
            asked_.reset();
        }
        if (!git_->model().ready())
        {
            return;
        }
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        const std::vector<std::string> files = conflicts_->unsettled();
        for (std::size_t i = tabs.count(); i-- > 0;)
        {
            const auto* editor = dynamic_cast<MergeEditor*>(tabs.editorAt(i));
            MergeView* view = editor != nullptr ? editor->view() : nullptr;
            if (view == nullptr || view->data() == nullptr)
            {
                continue;
            }
            const std::string relative = view->relative();
            const bool conflicted = std::find(files.begin(), files.end(), relative) != files.end();
            staged_ = relative == staged_ && !conflicted ? std::string() : staged_;
            if (view->isChanged())
            {
                continue;
            }
            if (!conflicted && git_->model().merge().kind == git::MergeState::Kind::None)
            {
                tabs.close(i);   // committed, or given up: nothing can be done in it
                continue;
            }
            if (!conflicted || relative == staged_ || view != active())
            {
                continue;
            }
            const std::optional<std::wstring> now = textNow(relative, false);
            if (now && *now != view->current())
            {
                read(relative, false);
            }
        }
    }
}
