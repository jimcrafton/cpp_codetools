#include "GitDiffController.h"

#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "../ExplorerController.h"
#include "GitController.h"
#include "GitModel.h"

#include <CppEditor.h>

#include <git/alignment.h>

#include <lex/bob_language.h>
#include <lex/cmake_language.h>
#include <lex/cpp_language.h>
#include <lex/python_language.h>

#include <paths/paths.h>

#include <newui/dialogs.h>
#include <newui/frame.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace codetools
{
    namespace fs = std::filesystem;

    namespace
    {
        constexpr const char* kLiteral = "--literal-pathspecs";   // a name with * or [ in it is that name

        std::vector<std::string> withFiles(std::vector<std::string> args, const std::vector<std::string>& files)
        {
            args.insert(args.begin(), kLiteral);
            args.push_back("--");
            args.insert(args.end(), files.begin(), files.end());
            return args;
        }

        const char* tabSuffix(DiffKind kind)
        {
            return kind == DiffKind::Committed ? " (changes since last commit)" : kind == DiffKind::Staged ? " (staged changes)" : " (unstaged changes)";
        }
    }

    void GitDiffController::bind(IdeContext& context, GitController& git)
    {
        context_ = &context;
        git_ = &git;
        connect(git.onStatusRead, [this](GitController&) {
            reloadAll();
            return newui::SyncReturn::Ignored;
        });
        connect(git.onCommittedChanged, [this](GitController&) {
            reloadAll();
            return newui::SyncReturn::Ignored;
        });
        addCommands();
    }

    void GitDiffController::addCommands()
    {
        const auto file = [this]() { return git_->model().ready() ? git_->model().relative(newui::wideToUtf8(context_->documents->tabs().activePath())) : std::string(); };
        const auto isText = [this]() { return git_->model().ready() && context_->documents->tabs().activeType() == DocumentType::CppSource; };
        const auto add = [this, file, isText](const char* id, DiffKind kind) {
            context_->commands->add(mcpSafe({ id, [this, file, kind]() {
                const std::string relative = file();
                if (relative.empty())
                {
                    git_->say("This file isn't in the repository");
                    return;
                }
                show(relative, kind);
            }, isText }));
        };
        add("git.diffFile", DiffKind::Committed);
        add("git.diffStaging", DiffKind::Unstaged);
        const auto step = [this](int direction) {
            if (active() != nullptr)
            {
                if (direction != 0)
                {
                    active()->step(direction);
                }
                return !active()->diff().changes.empty();
            }
            bool there = false;
            onStepElsewhere.syncCallFirst(*this, direction, there);
            return there;
        };
        const auto stepping = [step]() { return step(0); };
        context_->commands->add(mcpSafe({ "git.nextInDiff", [step]() { step(1); }, stepping, newui::vkF7 }));
        context_->commands->add(mcpSafe({ "git.previousInDiff", [step]() { step(-1); }, stepping, newui::vkF7, newui::kmShift }));
    }

    DiffText::Syntax GitDiffController::syntaxOf(const std::string& path)
    {
        using Editor = CodeToolsVsix::CppEditor;
        const Editor::FileKind kind = Editor::fileKindFor(newui::utf8ToWide(path));
        const lex::Language* language = kind == Editor::FileKind::Cpp ? &lex::cppLanguage()
                                      : kind == Editor::FileKind::CMake ? &lex::cmakeLanguage()
                                      : kind == Editor::FileKind::Bob ? &lex::bobLanguage()
                                      : kind == Editor::FileKind::Python ? &lex::pythonLanguage() : nullptr;
        return { language, DiffText::indentMattersIn(path) };
    }

    void GitDiffController::shutdown()
    {
        if (context_ != nullptr)
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void GitDiffController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    std::string GitDiffController::oldPathOf(const std::string& relative) const
    {
        const git::StatusEntry* entry = git_->model().entryOf(relative);
        return entry != nullptr && !entry->oldPath.empty() ? entry->oldPath : relative;
    }

    GitDiffController::Sides GitDiffController::readSides(git::Client& client, const std::string& relative, const std::string& oldRelative, DiffKind kind,
                                                          bool raw, const std::optional<std::string>& live)
    {
        Sides sides;
        const auto stored = [&](const std::string& spec) {
            const git::Output output = client.blob(spec, raw);
            return output.ok() ? output.out : std::string();   // not there: a new file, or a deleted one
        };
        sides.before = stored(kind == DiffKind::Unstaged ? ":" + relative : "HEAD:" + oldRelative);
        if (kind == DiffKind::Staged)
        {
            sides.after = stored(":" + relative);
        }
        else if (live)
        {
            sides.after = *live;
        }
        else
        {
            const paths::CheckedPath file = paths::CheckedPath::check((client.repository().root / fs::u8path(relative)).wstring());
            std::error_code ec;
            if (!file.isLocal())
            {
                sides.note = "The file isn't on this computer";
                return sides;
            }
            if (fs::is_regular_file(file.target(), ec))
            {
                if (fs::file_size(file.target(), ec) > kMaxFileBytes)
                {
                    sides.note = "The file is too large to compare";
                    return sides;
                }
                std::ifstream in(file.target(), std::ios::binary);
                sides.after.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            }
            else if (fs::is_directory(file.target(), ec))
            {
                sides.note = "A repository in this one: its own changes aren't shown";
                return sides;
            }
            else if (client.isThere() && client.query({ kLiteral, "ls-files", "--deleted", "-z", "--", relative }).out.empty())
            {
                sides.note = "The file is on the host only: too large for the copy here, or a link";
                return sides;
            }
        }
        checkText(sides);
        return sides;
    }

    GitDiffController::Sides GitDiffController::readCompared(git::Client& client, const std::string& relative, const DiffPair& pair)
    {
        Sides sides;
        const git::Output before = pair.from.empty() ? git::Output() : client.blob(pair.from + ":" + (pair.oldRelative.empty() ? relative : pair.oldRelative));
        const git::Output after = pair.to.empty() ? git::Output() : client.blob(pair.to + ":" + relative);
        if ((!pair.from.empty() && !before.ok()) || (!pair.to.empty() && !after.ok()))
        {
            sides.note = "git can't read it";   // another repository in this one, or a commit that is gone
            return sides;
        }
        sides.before = before.out;
        sides.after = after.out;
        checkText(sides);
        return sides;
    }

    void GitDiffController::checkText(Sides& sides)
    {
        std::wstring text;
        if (git::isLfsPointer(sides.before) != git::isLfsPointer(sides.after))
        {
            sides.note = "Git LFS keeps this file elsewhere";
        }
        else if (!git::textOf(sides.before, text) || !git::textOf(sides.after, text))
        {
            sides.note = "Not a UTF-8 text file";
        }
    }

    bool GitDiffController::isOpen(const DiffView* view) const
    {
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            const auto* editor = dynamic_cast<DiffEditor*>(tabs.editorAt(i));
            if (editor != nullptr && editor->view() == view)
            {
                return true;
            }
        }
        return false;
    }

    DiffView* GitDiffController::active() const
    {
        const auto* editor = dynamic_cast<DiffEditor*>(context_->documents->tabs().activeEditor());
        return editor != nullptr ? editor->view() : nullptr;
    }

    void GitDiffController::show(const std::string& relative, DiffKind kind)
    {
        if (!git_->model().ready())
        {
            return;
        }
        open(newui::utf8ToWide(git_->model().absolute(relative) + tabSuffix(kind)), [&](DiffView& view) { view.setSource(relative, kind); });
    }

    void GitDiffController::showCompared(const git::ComparedFile& file, const std::string& title)
    {
        if (!git_->model().ready())
        {
            return;
        }
        const auto id = [](const std::string& commit) { return commit.empty() ? std::string("nothing") : commit.substr(0, 8); };
        open(newui::utf8ToWide(git_->model().absolute(file.path) + " (" + id(file.from) + " to " + id(file.to) + ")"),
             [&](DiffView& view) { view.setCompared(file.path, { file.oldPath, file.from, file.to, title }); });
    }

    std::wstring GitDiffController::givenPath(const std::string& relative) const
    {
        return newui::utf8ToWide(git_->model().absolute(relative) + " (mine and theirs)");
    }

    void GitDiffController::showGiven(const GivenSides& given)
    {
        if (!git_->model().ready())
        {
            return;
        }
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        if (const std::optional<std::size_t> at = tabs.find(givenPath(given.relative)))
        {
            auto* editor = dynamic_cast<DiffEditor*>(tabs.editorAt(*at));
            if (editor != nullptr && editor->view() != nullptr)
            {
                editor->view()->setGiven(given);
            }
        }
        open(givenPath(given.relative), [&](DiffView& view) { view.setGiven(given); });
    }

    void GitDiffController::closeGiven(const std::string& relative)
    {
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        if (const std::optional<std::size_t> at = tabs.find(givenPath(relative)))
        {
            tabs.close(*at);
        }
    }

    void GitDiffController::open(const std::wstring& path, const std::function<void(DiffView&)>& set)
    {
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        if (tabs.find(path))
        {
            if (auto* open = dynamic_cast<DiffEditor*>(tabs.open(path, DocumentType::Diff)))   // selects it
            {
                reload(*open->view());
            }
            return;
        }
        tabs.openNew(path, DocumentType::Diff, [&](CodeToolsVsix::NativeEditor& made) {
            auto* editor = dynamic_cast<DiffEditor*>(&made);
            if (editor == nullptr || editor->view() == nullptr)
            {
                return false;
            }
            set(*editor->view());
            editor->view()->setLook(CodeToolsVsix::CppEditor::appearanceLanguage(CodeToolsVsix::CppEditor::fileKindFor(newui::utf8ToWide(editor->view()->relative()))));
            hook(*editor->view());
            reload(*editor->view());
            return true;
        });
    }

    void GitDiffController::hook(DiffView& view)
    {
        newui::RunLoop& loop = newui::RunLoop::current();
        connect(view.onStage, [this, &loop](DiffView& sender) {
            loop.post(this, [this, at = &sender]() {
                if (isOpen(at))
                {
                    stageShown(*at);
                }
            });
            return newui::SyncReturn::Handled;
        });
        connect(view.onRevert, [this, &loop](DiffView& sender) {
            loop.post(this, [this, at = &sender]() {
                if (isOpen(at))
                {
                    revertShown(*at);
                }
            });
            return newui::SyncReturn::Handled;
        });
        connect(view.onChoice, [this](DiffView& sender, std::size_t choice) {
            const GivenSides given = sender.given();
            onChosen(*this, given, choice);
            return newui::SyncReturn::Handled;
        });
        connect(view.onLayoutChosen, [this](DiffView& sender) {
            onSideBySideChosen(*this, sender.sideBySide());
            return newui::SyncReturn::Handled;
        });
        connect(view.onOpen, [this, &loop](DiffView& sender, std::size_t line) {
            loop.post(this, [this, line, file = git_->model().absolute(sender.relative())]() {
                context_->documents->openAt(newui::utf8ToWide(file), line, 1);
            });
            return newui::SyncReturn::Handled;
        });
    }

    void GitDiffController::reloadAll()
    {
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            auto* editor = dynamic_cast<DiffEditor*>(tabs.editorAt(i));
            if (editor != nullptr && editor->view() != nullptr)
            {
                reload(*editor->view());
            }
        }
    }

    void GitDiffController::reload(DiffView& view)
    {
        if (!git_->model().ready())
        {
            view.setDiff({}, "No repository is open");
            return;
        }
        if (view.kind() == DiffKind::Compared && view.filled())
        {
            return;   // commits don't change
        }
        if (view.kind() == DiffKind::Given)
        {
            view.setDiff(DiffTexts::of(view.given().before, view.given().after, syntaxOf(view.relative())), "No differences");
            return;
        }
        std::optional<std::string> live;
        if (view.kind() == DiffKind::Committed)
        {
            CodeToolsVsix::NativeEditor* editor = context_->documents->tabs().bufferFor(newui::utf8ToWide(git_->model().absolute(view.relative())));
            std::wstring text;
            if (editor != nullptr && editor->isDirty() && editor->documentText(text))
            {
                live = newui::wideToUtf8(text);
            }
        }
        struct Shown
        {
            DiffTexts diff;
            std::string note;
        };
        git_->read<std::shared_ptr<Shown>>(this, [relative = view.relative(), old = oldPathOf(view.relative()), kind = view.kind(), pair = view.pair(), live,
                                               syntax = syntaxOf(view.relative())](git::Client& client) {
            auto shown = std::make_shared<Shown>();
            const Sides sides = kind == DiffKind::Compared ? readCompared(client, relative, pair) : readSides(client, relative, old, kind, false, live);
            shown->note = sides.note.empty() ? "No changes" : sides.note;
            if (sides.note.empty())
            {
                std::wstring before;
                std::wstring after;
                git::textOf(sides.before, before);
                git::textOf(sides.after, after);
                shown->diff = DiffTexts::of(before, after, syntax);
            }
            return shown;
        }, [this, at = &view, relative = view.relative()](std::shared_ptr<Shown> shown) {
            if (isOpen(at) && at->relative() == relative)
            {
                at->setDiff(std::move(shown->diff), shown->note);
            }
        });
    }

    void GitDiffController::stageShown(DiffView& view)
    {
        const std::size_t at = view.currentChange();
        if (at >= view.diff().changes.size())
        {
            return;
        }
        applyChanges(view.relative(), view.kind(), [wanted = view.diff().changes[at]](const std::wstring& before, const std::wstring& after) {
            const std::vector<git::LineChange> changes = git::align(before, after).changes;   // as DiffText has them
            return std::find(changes.begin(), changes.end(), wanted) != changes.end() ? std::vector<git::LineChange>{ wanted } : std::vector<git::LineChange>();
        });
    }

    void GitDiffController::revertShown(DiffView& view)
    {
        const std::size_t at = view.currentChange();
        if (at >= view.diff().changes.size())
        {
            return;
        }
        const std::string relative = view.relative();
        const git::StatusEntry* entry = git_->model().entryOf(relative);
        const bool committed = view.kind() == DiffKind::Committed;
        if (entry != nullptr && (entry->untracked || (committed && entry->stagedState() == git::FileState::Added)))
        {
            git_->say("The whole file is new: discard it in the Changes panel");
            return;
        }
        if (entry != nullptr && (entry->unstagedState() == git::FileState::Deleted || (committed && entry->stagedState() == git::FileState::Deleted)))
        {
            git_->say("The file was deleted: discard that in the Changes panel");
            return;
        }
        const std::wstring path = newui::utf8ToWide(git_->model().absolute(relative));
        // Behind the diff: Undo is there.
        auto* editor = dynamic_cast<CodeToolsVsix::CppEditor*>(context_->documents->tabs().openInBackground(path, DocumentsController::typeFor(path)));
        if (editor == nullptr)
        {
            git_->say("This file can't be edited as text");
            return;
        }
        if (!committed && editor->isDirty())
        {
            git_->say("Save the file first: this compares what is saved");
            return;
        }
        git_->read<Sides>(this, [relative, old = oldPathOf(relative), kind = view.kind()](git::Client& client) {
            return readSides(client, relative, old, kind, false, std::string());   // the old one is all that is asked for
        }, [this, path, relative, at = &view, wanted = view.diff().changes[at]](Sides sides) {
            auto* editor = dynamic_cast<CodeToolsVsix::CppEditor*>(context_->documents->tabs().bufferFor(path));
            std::wstring before;
            if (editor == nullptr || !sides.note.empty() || !git::textOf(sides.before, before))
            {
                git_->say(sides.note.empty() ? "The change can't be taken back" : sides.note);
                return;
            }
            const CodeToolsVsix::DocumentSnapshot now = editor->snapshot();
            const std::vector<git::LineChange> changes = git::align(before, now.text).changes;
            if (std::find(changes.begin(), changes.end(), wanted) == changes.end())
            {
                git_->say("That change isn't there any more");
                return;
            }
            const bool saved = !editor->isDirty();
            const git::Replacement back = git::takeBack(before, now.text, wanted);
            if (editor->applyEdits(now.version, { { back.offset, back.length, back.text } }) != CodeToolsVsix::EditStatus::Ok)
            {
                git_->say("The change can't be taken back: the text can't be edited");
                return;
            }
            if (saved)
            {
                context_->documents->saveFile(path);   // a saved file stays one, and git sees it
            }
            git_->say("The change was taken back; Undo in the file's tab brings it again");
            if (isOpen(at) && at->relative() == relative)
            {
                reload(*at);
            }
        });
    }

    void GitDiffController::stageLines(const std::string& relative, const git::LineChange& change)
    {
        applyChanges(relative, DiffKind::Unstaged, [change](const std::wstring& before, const std::wstring& after) {
            std::vector<git::LineChange> picked;
            for (const git::LineChange& one : git::changesOf(before, after))
            {
                // Lines in common, or for deleted ones the same place.
                const std::size_t end = change.newFirst + change.newCount;
                const std::size_t oneEnd = one.newFirst + one.newCount;
                if ((one.newFirst < end && change.newFirst < oneEnd) || (one.newFirst == change.newFirst && (one.deleted() || change.deleted())))
                {
                    picked.push_back(one);
                }
            }
            return picked;
        });
    }

    void GitDiffController::applyChanges(const std::string& relative, DiffKind kind,
                                         std::function<std::vector<git::LineChange>(const std::wstring&, const std::wstring&)> pick)
    {
        const git::StatusEntry* entry = git_->model().entryOf(relative);
        const bool staged = kind == DiffKind::Staged;
        if (entry != nullptr && (entry->untracked || entry->state() == git::FileState::Conflicted ||
                                 (staged ? entry->stagedState() : entry->unstagedState()) == git::FileState::Deleted ||
                                 (staged && entry->stagedState() == git::FileState::Added)))
        {
            // The file as such comes or goes: not in parts.
            staged ? unstage({ relative }) : stage({ relative });
            return;
        }
        struct Patches
        {
            std::vector<std::string> patches;
            std::string note;
        };
        git_->read<Patches>(this, [relative, old = oldPathOf(relative), kind, staged, pick](git::Client& client) {
            Patches result;
            Sides sides = readSides(client, relative, old, kind, true, std::nullopt);
            result.note = sides.note;
            if (!sides.note.empty())
            {
                return result;
            }
            std::wstring before;
            std::wstring after;
            git::textOf(sides.before, before);
            git::textOf(sides.after, after);
            std::vector<git::LineChange> changes = pick(before, after);
            if (changes.empty())
            {
                result.note = "That change isn't there any more, or is staged already";
                return result;
            }
            if (staged)
            {
                std::swap(sides.before, sides.after);
            }
            // From the last one up: the lines of the others stay where they are.
            for (auto change = changes.rbegin(); change != changes.rend(); ++change)
            {
                const git::LineChange one = staged ? git::turnedAround(*change) : *change;
                result.patches.push_back(git::patchFor(relative, sides.before, sides.after, one));
                sides.before = git::withChange(sides.before, sides.after, one);
            }
            return result;
        }, [this, staged](Patches found) {
            if (found.patches.empty())
            {
                git_->say(found.note);
                return;
            }
            GitAction action;
            action.name = staged ? "Unstage change" : "Stage change";
            action.quiet = true;
            for (std::string& patch : found.patches)
            {
                action.steps.push_back({ { "apply", "--cached", "--whitespace=nowarn", "-" }, std::move(patch) });
            }
            git_->act(std::move(action));
        });
    }

    void GitDiffController::stage(const std::vector<std::string>& files)
    {
        if (files.empty())
        {
            return;
        }
        std::vector<std::string> conflicted;
        for (const std::string& file : files)
        {
            const git::StatusEntry* entry = git_->model().entryOf(file);
            if (entry != nullptr && entry->conflicted)
            {
                conflicted.push_back(file);
            }
        }
        stageAfterAsking({ "Stage", { { withFiles({ "add", "-A" }, files) } }, true }, std::move(conflicted));
    }

    void GitDiffController::stageAll()
    {
        std::vector<std::string> conflicted;
        for (const git::StatusEntry& entry : git_->model().status().entries)
        {
            if (entry.conflicted)
            {
                conflicted.push_back(entry.path);
            }
        }
        stageAfterAsking({ "Stage all", { { { "add", "-A" } } }, true }, std::move(conflicted));
    }

    void GitDiffController::stageAfterAsking(GitAction action, std::vector<std::string> conflicted)
    {
        if (conflicted.empty())
        {
            git_->act(std::move(action));
            return;
        }
        git_->read<std::vector<std::string>>(this, [conflicted](git::Client& client) {
            std::vector<std::string> open;
            for (const std::string& file : conflicted)
            {
                if (GitController::conflictsIn(client, file) > 0)
                {
                    open.push_back(file);
                }
            }
            return open;
        }, [this, action = std::move(action)](std::vector<std::string> open) {
            if (!open.empty() &&
                newui::Dialog::showMessageBox(context_->frame->frameHandle(),
                    (open.size() == 1 ? open.front() + " still has" : std::to_string(open.size()) + " files still have") +
                        " conflict markers in the text. Staged, git takes the conflicts for settled, and they would be committed as they are.\n\nStage anyway?",
                    "Stage", newui::MessageBoxButtons::YesNo, newui::MessageBoxIcon::Warning) != newui::DialogResult::Yes)
            {
                return;
            }
            git_->act(action);
        });
    }

    void GitDiffController::unstage(const std::vector<std::string>& files)
    {
        std::vector<std::string> both = files;
        for (const std::string& file : files)
        {
            const std::string old = oldPathOf(file);
            if (old != file)
            {
                both.push_back(old);   // a rename is two files
            }
        }
        if (!files.empty())
        {
            git_->act({ "Unstage", { { withFiles({ "reset", "-q" }, both) } }, true });
        }
    }

    void GitDiffController::discard(const std::vector<std::string>& files)
    {
        std::vector<std::string> tracked;
        std::vector<std::string> untracked;
        for (const std::string& file : files)
        {
            const git::StatusEntry* entry = git_->model().entryOf(file);
            if (entry != nullptr)
            {
                (entry->untracked ? untracked : tracked).push_back(file);
            }
        }
        if (tracked.empty() && untracked.empty())
        {
            return;
        }
        std::string question = files.size() == 1 ? (untracked.empty() ? "Discard the changes in " : "Delete ") + files.front() + "?"
                                                 : "Discard the changes in " + std::to_string(files.size()) + " files?";
        question += untracked.empty() ? "\n\nThe file goes back to what is staged, or else to the last commit."
                                      : "\n\ngit doesn't have this file: discarding deletes it from the disk.";
        question += " This can't be undone.";
        if (newui::Dialog::showMessageBox(context_->frame->frameHandle(), question, "Discard Changes", newui::MessageBoxButtons::YesNo,
                                          newui::MessageBoxIcon::Warning) != newui::DialogResult::Yes)
        {
            return;
        }
        GitAction action;
        action.name = "Discard changes";
        if (!tracked.empty())
        {
            action.steps.push_back({ withFiles({ "restore" }, tracked) });
        }
        if (!untracked.empty())
        {
            action.steps.push_back({ withFiles({ "clean", "-f", "-q" }, untracked) });
        }
        git_->act(std::move(action));
    }
}
