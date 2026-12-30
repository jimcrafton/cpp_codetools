#include "ConflictController.h"

#include "../BuildController.h"
#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "GitController.h"
#include "GitDiffController.h"
#include "GitModel.h"

#include <CppEditor.h>
#include <DocumentTabs.h>

#include <newui/frame.h>
#include <newui/menus.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/textfolding.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <algorithm>
#include <set>

namespace codetools
{
    using CodeToolsVsix::CppEditor;
    using CodeToolsVsix::EditStatus;
    using newui::UIColorManager;
    using newui::UIColorRole;

    namespace
    {
        constexpr const char* kProblemSource = "git";
        constexpr std::size_t kCompare = 3;           // the link after the three sides
        constexpr std::size_t kLongestSubject = 60;   // characters after a side's name

        std::string counted(std::size_t count, const std::string& one, const std::string& several)
        {
            return std::to_string(count) + " " + (count == 1 ? one : several);
        }

        std::wstring sideOf(const std::wstring& text, const git::Conflict::Part& part)
        {
            return text.substr(part.offset, part.length);
        }

        std::string shortened(const std::string& subject)
        {
            if (subject.size() <= kLongestSubject)
            {
                return subject;
            }
            std::size_t end = kLongestSubject;
            while (end > 0 && (static_cast<unsigned char>(subject[end]) & 0xC0) == 0x80)
            {
                --end;   // not inside a character
            }
            return subject.substr(0, end) + "...";
        }
    }

    void ConflictController::bind(IdeContext& context, GitController& git, GitDiffController& diffs, BuildController& build)
    {
        context_ = &context;
        git_ = &git;
        diffs_ = &diffs;
        build_ = &build;
        loop_ = &newui::RunLoop::current();
        connect(diffs.onChosen, [this](GitDiffController&, const GivenSides& given, std::size_t choice) {
            loop_->post(this, [this, given, choice]() { chosen(given.relative, given.before, given.after, choice); });
            return newui::SyncReturn::Handled;
        });
        connect(diffs.onStepElsewhere, [this](GitDiffController&, int direction, bool& there) {
            there = current() != nullptr;
            if (there && direction != 0)
            {
                step(direction);
            }
            return there ? newui::SyncReturn::Handled : newui::SyncReturn::Ignored;
        });
        connect(git.model().onChanged, [this](newui::Model&) {
            relatives_.clear();
            return newui::SyncReturn::Ignored;
        });
        connect(UIColorManager::instance().onThemeChanged, [this](newui::UIColorManager&) {
            for (auto& [editor, tracked] : tracked_)
            {
                tracked.scanned = false;   // the links and ticks have colors of their own
            }
            return newui::SyncReturn::Ignored;
        });
        addCommands();
    }

    void ConflictController::addCommands()
    {
        const auto here = [this]() {
            const Tracked* tracked = current();
            return tracked != nullptr && !tracked->conflicts[atCaret(*active(), *tracked)].unclear;
        };
        const auto add = [this, here](const char* id, git::Keep what) {
            context_->commands->add({ id, [this, what]() {
                Tracked* tracked = current();
                keep(*active(), *tracked, { atCaret(*active(), *tracked) }, what);
            }, here });
        };
        add("git.keepMine", git::Keep::Mine);
        add("git.keepTheirs", git::Keep::Theirs);
        add("git.keepBoth", git::Keep::Both);
        context_->commands->add(mcpSafe({ "git.compareConflict", [this]() {
            const Tracked* tracked = current();
            compare(*active(), *tracked, atCaret(*active(), *tracked));
        }, here }));
        const auto any = [this]() { return current() != nullptr; };
        context_->commands->add({ "git.keepAllMine", [this]() { keepAll(git::Keep::Mine); }, any });
        context_->commands->add({ "git.keepAllTheirs", [this]() { keepAll(git::Keep::Theirs); }, any });
    }

    void ConflictController::start()
    {
        loop_->postDelayed(this, kPoll, [this]() {
            poll();
            return false;   // repeats
        });
    }

    void ConflictController::shutdown()
    {
        worker_.stop();
        if (loop_ != nullptr)
        {
            loop_->cancelPosts(this);
        }
        tracked_.clear();
    }

    void ConflictController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    CppEditor* ConflictController::active() const
    {
        return dynamic_cast<CppEditor*>(context_->documents->tabs().activeEditor());
    }

    ConflictController::Tracked* ConflictController::trackedAt(CppEditor* editor, const std::string& path)
    {
        const std::optional<std::size_t> tab = context_->documents->tabs().find(newui::utf8ToWide(path));
        const auto it = tracked_.find(editor);
        return tab && context_->documents->tabs().editorAt(*tab) == editor && it != tracked_.end() && it->second.path == path ? &it->second : nullptr;
    }

    ConflictController::Tracked* ConflictController::current() const
    {
        CppEditor* editor = active();
        const auto it = tracked_.find(editor);
        if (it == tracked_.end() || !it->second.scanned || it->second.version != editor->editVersion() || it->second.conflicts.empty())
        {
            return nullptr;
        }
        return const_cast<Tracked*>(&it->second);
    }

    std::string ConflictController::activeFile() const
    {
        const Tracked* tracked = current();
        return tracked != nullptr ? tracked->relative : std::string();
    }

    std::vector<std::string> ConflictController::unsettled() const
    {
        std::vector<std::string> files;
        for (const git::StatusEntry& entry : git_->model().status().entries)
        {
            if (entry.conflicted)
            {
                files.push_back(entry.path);
            }
        }
        return files;
    }

    ConflictController::Names ConflictController::names(const std::wstring& mineLabel, const std::wstring& theirsLabel) const
    {
        const git::MergeState& merge = git_->model().merge();
        const bool rebase = merge.kind == git::MergeState::Kind::Rebase;
        const auto name = [](const std::string& known, const std::string& subject, const std::wstring& label) {
            return known.empty() ? newui::wideToUtf8(label) : known + (subject.empty() ? "" : "  " + shortened(subject));
        };
        Names names;
        // git swaps the sides of a rebase: "mine" would be the other branch.
        names.shortMine = rebase ? "First" : "Mine";
        names.shortTheirs = rebase ? "Second" : "Theirs";
        names.keepMine = "Keep " + names.shortMine;
        names.keepTheirs = "Keep " + names.shortTheirs;
        names.mine = (rebase ? "First: " : "Mine: ") + name(merge.mine, merge.mineSubject, mineLabel);
        names.theirs = (rebase ? "Second: " : "Theirs: ") + name(merge.theirs, merge.theirsSubject, theirsLabel);
        return names;
    }

    void ConflictController::poll()
    {
        const GitModel& model = git_->model();
        const std::vector<std::string> files = model.ready() ? unsettled() : std::vector<std::string>();
        if (files.empty() && tracked_.empty())
        {
            return;
        }
        if (model.merge() != shown_)
        {
            shown_ = model.merge();
            for (auto& [editor, tracked] : tracked_)
            {
                tracked.scanned = false;
            }
        }
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        std::set<CppEditor*> open;
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            auto* editor = dynamic_cast<CppEditor*>(tabs.editorAt(i));
            if (editor == nullptr || editor->textControl() == nullptr)
            {
                continue;
            }
            const std::string path = newui::wideToUtf8(tabs.pathAt(i));
            auto known = tracked_.find(editor);
            // A new editor may be where a closed one was: its connections then ended themselves.
            if (known != tracked_.end() && (known->second.path != path || known->second.connections.empty() || !known->second.connections.front().connected()))
            {
                end(editor, known->second, !known->second.connections.empty() && known->second.connections.front().connected());
                tracked_.erase(known);
                known = tracked_.end();
            }
            auto relative = relatives_.find(path);
            if (relative == relatives_.end())
            {
                relative = relatives_.emplace(path, model.relative(path)).first;
            }
            const bool conflicted = std::find(files.begin(), files.end(), relative->second) != files.end();
            if (conflicted && known == tracked_.end())
            {
                begin(*editor, path, relative->second);
                known = tracked_.find(editor);
            }
            if (known == tracked_.end())
            {
                continue;
            }
            Tracked& tracked = known->second;
            tracked.staged = tracked.staged && (tracked.staging || !conflicted) && model.merge().kind != git::MergeState::Kind::None;
            if (!conflicted && !tracked.staged)
            {
                continue;   // settled elsewhere, committed, or given up: ended below
            }
            open.insert(editor);
            scan(*editor, tracked);
            showBar(*editor, tracked);
        }
        for (auto it = tracked_.begin(); it != tracked_.end();)
        {
            if (open.count(it->first) != 0)
            {
                ++it;
                continue;
            }
            end(it->first, it->second, trackedAt(it->first, it->second.path) != nullptr);
            it = tracked_.erase(it);
        }
    }

    void ConflictController::begin(CppEditor& editor, const std::string& path, const std::string& relative)
    {
        Tracked& tracked = tracked_[&editor];
        tracked = Tracked();
        tracked.path = path;
        tracked.relative = relative;
        tracked.goToFirst = opening_ == relative;
        opening_ = tracked.goToFirst ? std::string() : opening_;
        tracked.connections.emplace_back(editor.textControl()->foldingController()->onLineLinkClicked.add(
            [this, at = &editor, path](newui::TextFoldingController&, std::size_t conflict, std::size_t label) {
                loop_->post(this, [this, at, path, conflict, label]() { linkClicked(at, path, conflict, label); });
                return newui::SyncReturn::Handled;
            }));
        // One that was hidden when the last conflict here was over.
        tracked.bar = editor.textControl()->rootView() != nullptr ? editor.textControl()->rootView()->findView<ConflictBar>("conflictBar") : nullptr;
        if (tracked.bar == nullptr)
        {
            tracked.bar = new ConflictBar();
            editor.addBar(tracked.bar);
        }
        tracked.connections.emplace_back(tracked.bar->onAction.add([this, at = &editor, path](ConflictBar&, ConflictBar::Action action) {
            loop_->post(this, [this, at, path, action]() { act(at, path, action); });
            return newui::SyncReturn::Handled;
        }));
    }

    void ConflictController::end(CppEditor* editor, Tracked& tracked, bool open)
    {
        build_->setLiveProblems(kProblemSource, std::filesystem::u8path(tracked.path), {});
        if (open)
        {
            editor->setHostMarks({}, {});
            editor->textControl()->foldingController()->setLineLinks({});
            editor->setProblemsHidden(false);
            tracked.bar->hide();
        }
        context_->commands->invalidate();
    }

    void ConflictController::scan(CppEditor& editor, Tracked& tracked)
    {
        const std::uint64_t version = editor.editVersion();
        if (tracked.scanning || (tracked.scanned && tracked.version == version))
        {
            return;
        }
        tracked.scanning = true;
        worker_.add([this, loop = loop_, at = &editor, path = tracked.path, version, text = editor.textControl()->model().snapshot()]() {
            const std::wstring wide = newui::toWideString(text.substring(0, text.length()));
            auto found = std::make_shared<std::vector<git::Conflict>>(git::findConflicts(wide));
            for (git::Conflict& conflict : *found)
            {
                git::compareSides(wide, conflict);
            }
            loop->post(this, [this, at, path, version, found]() {
                Tracked* now = trackedAt(at, path);
                if (now == nullptr)
                {
                    return;
                }
                now->scanning = false;
                if (at->editVersion() != version)
                {
                    return;   // the next poll looks again; the marks moved with the edit
                }
                now->scanned = true;
                now->version = version;
                now->conflicts = std::move(*found);
                now->most = now->conflicts.size() > now->most ? now->conflicts.size() : now->most;
                now->twice = now->twice && now->conflicts.size() < now->most;   // undone
                showMarks(*at, *now);
                showBar(*at, *now);
                if (now->goToFirst && !now->conflicts.empty())
                {
                    goTo(*at, now->conflicts.front());
                }
                now->goToFirst = false;
                context_->commands->invalidate();
            });
        });
    }

    void ConflictController::showMarks(CppEditor& editor, Tracked& tracked)
    {
        using namespace CodeToolsVsix;
        const newui::text::PieceTree text = editor.textControl()->model().snapshot();
        std::vector<newui::text::TextStyleRange> ranges;
        std::vector<MinimapStrip::Mark> ticks;
        std::vector<newui::LineLinks> links;
        std::vector<build::Diagnostic> problems;
        const newui::Color mine = UIColorManager::colorFor(UIColorRole::MergeMineText);
        const newui::Color theirs = UIColorManager::colorFor(UIColorRole::MergeTheirsText);
        const auto line = [&](std::size_t at, const char* style, const std::string& note = {}) {
            const std::size_t start = text.lineStart(at);
            const std::size_t end = at + 1 < text.lineCount() ? text.lineStart(at + 1) : text.length();
            ranges.push_back({ start, end - start, style, note });
        };
        const auto side = [&](const git::Conflict::Part& part, const char* style, const newui::Color& tick) {
            for (std::size_t i = part.line; i < part.line + part.lines; ++i)
            {
                line(i, style);
                ticks.push_back({ i, tick, false });
            }
        };
        for (std::size_t i = 0; i < tracked.conflicts.size(); ++i)
        {
            const git::Conflict& conflict = tracked.conflicts[i];
            const Names called = names(conflict.mineLabel, conflict.theirsLabel);
            line(conflict.firstLine, kMineHeadStyleName, called.mine + (conflict.unclear ? "   (it has a second ======= line: settle this one by hand)" : ""));
            ticks.push_back({ conflict.firstLine, mine, false });
            side(conflict.mine, kMineStyleName, mine);
            if (conflict.hasBase)
            {
                line(conflict.base.line - 1, kMergeSeparatorStyleName, "Before both changes");
            }
            line(conflict.theirs.line - 1, kMergeSeparatorStyleName);
            side(conflict.theirs, kTheirsStyleName, theirs);
            line(conflict.lastLine, kTheirsHeadStyleName, called.theirs);
            ticks.push_back({ conflict.lastLine, theirs, false });
            for (const auto& [offset, length] : conflict.words)
            {
                ranges.push_back({ offset, length, offset < conflict.theirs.offset ? kMineWordStyleName : kTheirsWordStyleName, {} });
            }
            if (!conflict.unclear)
            {
                links.push_back({ conflict.offset, i, { called.keepMine, called.keepTheirs, "Keep Both", "Compare" }, mine,
                                  UIColorManager::colorFor(UIColorRole::MergeMineHeadBackground) });
            }
            build::Diagnostic problem;
            problem.severity = build::Severity::Error;
            problem.file = std::filesystem::u8path(tracked.path);
            problem.line = static_cast<std::uint32_t>(conflict.firstLine + 1);
            problem.column = 1;
            problem.message = "Merge conflict, lines " + std::to_string(conflict.firstLine + 1) + " to " + std::to_string(conflict.lastLine + 1);
            problem.tool = kProblemSource;
            problems.push_back(std::move(problem));
        }
        editor.setProblemsHidden(!tracked.conflicts.empty());
        editor.setHostMarks(std::move(ranges), std::move(ticks));
        editor.textControl()->foldingController()->setLineLinks(std::move(links));
        build_->setLiveProblems(kProblemSource, std::filesystem::u8path(tracked.path), std::move(problems));
    }

    std::size_t ConflictController::atCaret(const CppEditor& editor, const Tracked& tracked) const
    {
        CodeToolsVsix::NativeEditor::ViewPosition at;
        const std::size_t line = editor.viewPosition(at) ? at.line - 1 : 0;
        for (std::size_t i = 0; i < tracked.conflicts.size(); ++i)
        {
            // Undo leaves the caret right behind the one it brought back.
            const bool behind = at.column == 1 && line == tracked.conflicts[i].lastLine + 1 &&
                                (i + 1 == tracked.conflicts.size() || tracked.conflicts[i + 1].firstLine != line);
            if (line <= tracked.conflicts[i].lastLine || behind)
            {
                return i;
            }
        }
        return tracked.conflicts.empty() ? 0 : tracked.conflicts.size() - 1;
    }

    std::string ConflictController::withoutMarkers(const std::string& relative) const
    {
        const git::StatusEntry* entry = git_->model().entryOf(relative);
        const std::string letters = entry != nullptr ? std::string{ entry->staged, entry->unstaged } : std::string();
        return letters == "UD"   ? "Theirs deleted this file, and mine changed it. Staging keeps it; to agree, delete it and stage that."
               : letters == "DU" ? "Mine deleted this file, and theirs changed it. Staging keeps it; to leave it deleted, delete it and stage that."
                                 : "Git has this file in conflict, but there are no conflict markers in it.";
    }

    void ConflictController::showBar(CppEditor& editor, Tracked& tracked)
    {
        if (tracked.bar == nullptr || (!tracked.scanned && !tracked.staged))
        {
            return;
        }
        ConflictBar::State state;
        state.canUndo = editor.canUndo();
        const std::string twice = tracked.twice ? "  Similar lines from both sides are in it now: check them." : "";
        if (tracked.staged)
        {
            const std::vector<std::string> files = unsettled();
            const std::size_t left = files.size() - static_cast<std::size_t>(std::count(files.begin(), files.end(), tracked.relative));
            const git::MergeState::Kind kind = git_->model().merge().kind;
            const bool rebase = kind == git::MergeState::Kind::Rebase;
            state.text = left > 0 ? "Staged. " + counted(left, "file", "files") + " to settle." :
                         std::string("Staged. Every conflict is settled.") + (rebase ? " Go on in a terminal with git rebase --continue." : "");
            state.primary = left > 0 ? "Next File" : rebase ? "" : kind == git::MergeState::Kind::Merge ? "Commit Merge..." : "Commit...";
        }
        else if (tracked.conflicts.empty())
        {
            state.text = (tracked.most > 0 ? "No conflicts left in this file." : withoutMarkers(tracked.relative)) + twice;
            state.primary = "Stage File";
        }
        else
        {
            const std::size_t count = tracked.conflicts.size();
            state.open = true;
            state.several = count > 1;
            state.text = "Conflict " + std::to_string(atCaret(editor, tracked) + 1) + " of " + std::to_string(count) +
                         (tracked.most > count ? ", " + std::to_string(tracked.most - count) + " settled" : "") + twice;
        }
        tracked.bar->show(state);
    }

    void ConflictController::act(CppEditor* editor, const std::string& path, ConflictBar::Action action)
    {
        Tracked* tracked = trackedAt(editor, path);
        if (tracked == nullptr)
        {
            return;
        }
        switch (action)
        {
        case ConflictBar::Action::Previous:
        case ConflictBar::Action::Next:
            step(action == ConflictBar::Action::Next ? 1 : -1);
            break;
        case ConflictBar::Action::Undo:
            context_->documents->undoActive();
            poll();
            break;
        case ConflictBar::Action::Merge:
            context_->commands->run("git.mergeEditor");
            break;
        case ConflictBar::Action::More:
            showMenu();
            break;
        case ConflictBar::Action::Primary:
            primary(*editor, *tracked);
            break;
        }
    }

    void ConflictController::linkClicked(CppEditor* editor, const std::string& path, std::size_t conflict, std::size_t label)
    {
        Tracked* tracked = trackedAt(editor, path);
        if (tracked == nullptr || !tracked->scanned || tracked->version != editor->editVersion() || conflict >= tracked->conflicts.size())
        {
            return;   // typed since: the links are about to change
        }
        if (label == kCompare)
        {
            compare(*editor, *tracked, conflict);
            return;
        }
        keep(*editor, *tracked, { conflict }, static_cast<git::Keep>(label));
    }

    void ConflictController::keep(CppEditor& editor, Tracked& tracked, const std::vector<std::size_t>& which, git::Keep what)
    {
        const newui::text::PieceTree snapshot = editor.textControl()->model().snapshot();
        const std::wstring text = newui::toWideString(snapshot.substring(0, snapshot.length()));
        std::vector<CodeToolsVsix::TextEdit> edits;
        bool twice = false;
        for (const std::size_t i : which)
        {
            const git::Conflict& conflict = tracked.conflicts[i];
            if (conflict.unclear)
            {
                continue;
            }
            const git::Replacement change = git::keep(text, conflict, what);
            edits.push_back({ change.offset, change.length, change.text });
            twice = twice || (what == git::Keep::Both && conflict.alike);
        }
        if (edits.empty() || editor.applyEdits(tracked.version, edits) != EditStatus::Ok)
        {
            git_->say(edits.empty() ? "These have a second ======= line in them: settle them by hand" : "The conflict can't be settled: the text can't be edited");
            return;
        }
        const Names called = names(tracked.conflicts[which.front()].mineLabel, tracked.conflicts[which.front()].theirsLabel);
        tracked.twice = tracked.twice || twice;
        git_->say((what == git::Keep::Both ? "Kept both" : "Kept " + (what == git::Keep::Mine ? called.mine : called.theirs)) +
                  (edits.size() > 1 ? " in " + std::to_string(edits.size()) + " conflicts" : "") + "; Undo takes it back");
        poll();
    }

    void ConflictController::keepAll(git::Keep what)
    {
        Tracked* tracked = current();
        std::vector<std::size_t> all;
        for (std::size_t i = 0; i < tracked->conflicts.size(); ++i)
        {
            all.push_back(i);
        }
        keep(*active(), *tracked, all, what);
    }

    void ConflictController::compare(CppEditor& editor, const Tracked& tracked, std::size_t at)
    {
        const newui::text::PieceTree snapshot = editor.textControl()->model().snapshot();
        const std::wstring text = newui::toWideString(snapshot.substring(0, snapshot.length()));
        const git::Conflict& conflict = tracked.conflicts[at];
        const Names called = names(conflict.mineLabel, conflict.theirsLabel);
        GivenSides given;
        given.relative = tracked.relative;
        given.title = "conflict " + std::to_string(at + 1) + " of " + std::to_string(tracked.conflicts.size());
        given.beforeTitle = called.mine;
        given.afterTitle = called.theirs;
        given.before = sideOf(text, conflict.mine);
        given.after = sideOf(text, conflict.theirs);
        given.choices = { called.keepMine, called.keepTheirs, "Keep Both" };
        diffs_->showGiven(given);
    }

    void ConflictController::chosen(const std::string& relative, const std::wstring& mine, const std::wstring& theirs, std::size_t choice)
    {
        for (auto& [editor, tracked] : tracked_)
        {
            if (tracked.relative != relative || trackedAt(editor, tracked.path) == nullptr || !tracked.scanned || tracked.version != editor->editVersion())
            {
                continue;
            }
            const newui::text::PieceTree snapshot = editor->textControl()->model().snapshot();
            const std::wstring text = newui::toWideString(snapshot.substring(0, snapshot.length()));
            for (std::size_t i = 0; i < tracked.conflicts.size(); ++i)
            {
                const git::Conflict& conflict = tracked.conflicts[i];
                if (sideOf(text, conflict.mine) == mine && sideOf(text, conflict.theirs) == theirs)
                {
                    const std::wstring path = newui::utf8ToWide(tracked.path);
                    CppEditor* at = editor;
                    keep(*at, tracked, { i }, static_cast<git::Keep>(choice));   // `tracked` may be gone after it
                    diffs_->closeGiven(relative);
                    context_->documents->open(path);
                    return;
                }
            }
        }
        git_->say("That conflict isn't there any more");
    }

    void ConflictController::goTo(CppEditor& editor, const git::Conflict& conflict)
    {
        const std::wstring line = std::to_wstring(conflict.firstLine + 1) + L":1";
        EditorCommandArgs args{};
        args.text1 = line.c_str();
        args.text1Length = line.size();
        editor.execCommand(EditorCommand::GotoLine, 0, &args);
    }

    void ConflictController::step(int direction)
    {
        const Tracked* tracked = current();
        CppEditor* editor = active();
        CodeToolsVsix::NativeEditor::ViewPosition at;
        if (tracked == nullptr || !editor->viewPosition(at))
        {
            return;
        }
        const std::vector<git::Conflict>& all = tracked->conflicts;
        const std::size_t line = at.line - 1;
        std::size_t to = direction > 0 ? 0 : all.size() - 1;   // around the ends
        for (std::size_t i = 0; i < all.size(); ++i)
        {
            const std::size_t k = direction > 0 ? i : all.size() - 1 - i;
            if (direction > 0 ? all[k].firstLine > line : all[k].firstLine < line)
            {
                to = k;
                break;
            }
        }
        goTo(*editor, all[to]);
    }

    void ConflictController::showMenu()
    {
        const Tracked* tracked = current();
        if (tracked == nullptr)
        {
            return;
        }
        const bool rebase = git_->model().merge().kind == git::MergeState::Kind::Rebase;
        auto* menu = createOwned<newui::MenuItem>();
        for (const auto& [label, id] : { std::pair<const char*, const char*>{ rebase ? "Keep All &First in This File" : "Keep All &Mine in This File", "git.keepAllMine" },
                                         { rebase ? "Keep All &Second in This File" : "Keep All &Theirs in This File", "git.keepAllTheirs" } })
        {
            menu->addChild(new newui::MenuItem(label))->onClick.add([this, id = std::string(id)](newui::MenuItem&) {
                loop_->post(this, [this, id]() { context_->commands->run(id); });   // after the menu has closed
                return newui::SyncReturn::Handled;
            });
        }
        POINT at{};
        ::GetCursorPos(&at);
        newui::ContextMenu popup;
        popup.show(context_->frame->rootView().windowHandle(), *menu, at.x, at.y);
        menu->free();
    }

    void ConflictController::primary(CppEditor& editor, Tracked& tracked)
    {
        if (tracked.staged)
        {
            const std::vector<std::string> left = unsettled();
            const auto next = std::find_if(left.begin(), left.end(), [&tracked](const std::string& file) { return file != tracked.relative; });
            if (next == left.end())
            {
                context_->commands->run("view.changes");
                return;
            }
            open(*next);
            return;
        }
        if (!tracked.scanned || tracked.version != editor.editVersion() || !tracked.conflicts.empty())
        {
            return;   // typed since
        }
        if (!context_->documents->saveFile(newui::utf8ToWide(tracked.path)))
        {
            return;   // it said why
        }
        git_->act({ "Stage", { { { "--literal-pathspecs", "add", "--", tracked.relative } } }, true },
                  [this, at = &editor, path = tracked.path](bool ok, const std::string&) {
            Tracked* now = trackedAt(at, path);
            if (ok && now != nullptr)
            {
                now->staged = true;
                now->staging = true;   // until git's new status is there it is in conflict
                git_->readStatusNow(this, [this, at, path](const git::Output&, const git::Status*) {
                    if (Tracked* still = trackedAt(at, path))
                    {
                        still->staging = false;
                    }
                    poll();
                });
            }
        });
    }

    void ConflictController::open(const std::string& relative)
    {
        const std::wstring path = newui::utf8ToWide(git_->model().absolute(relative));
        opening_ = relative;
        // As text whatever it is: another editor can't read a file with the markers in it.
        CodeToolsVsix::NativeEditor* editor = context_->documents->tabs().open(path, DocumentType::CppSource);
        if (editor == nullptr)
        {
            opening_.clear();
            git_->say("This file can't be opened as text");
            return;
        }
        for (auto& [at, tracked] : tracked_)
        {
            if (at == editor && tracked.relative == relative && !tracked.conflicts.empty())
            {
                opening_.clear();
                goTo(*at, tracked.conflicts.front());
                return;
            }
        }
    }
}
