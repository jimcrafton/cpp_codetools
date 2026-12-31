#include "ProfileHeatController.h"

#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "../git/GitController.h"
#include "ProfilePaint.h"
#include "ProfileStore.h"
#include "ProfileView.h"

#include <CppEditor.h>
#include <DocumentTabs.h>
#include <EditorNotice.h>
#include <Settings.h>

#include <git/changes.h>
#include <git/client.h>
#include <lex/cpp_loops.h>

#include <newui/runloop.h>
#include <newui/textfolding.h>
#include <newui/utils.h>

#include <algorithm>
#include <set>
#include <utility>

namespace codetools
{
    using CodeToolsVsix::CppEditor;
    using CodeToolsVsix::EditorNotice;
    using CodeToolsVsix::MinimapStrip;
    using CodeToolsVsix::Settings;

    void ProfileHeatController::bind(IdeContext& context, GitController& git)
    {
        context_ = &context;
        git_ = &git;
        loop_ = &newui::RunLoop::current();
        const auto shown = []() { return Settings::instance().getBool(Settings::kProfileHeat); };
        Command command{ "profile.heat", [this, shown]() { onShowAsked(*this, !shown()); } };
        command.checked = shown;
        context.commands->add(std::move(command));
        connect(Settings::instance().onChanged, [this](Settings&, const std::string&) {
            context_->commands->invalidate();
            return newui::SyncReturn::Ignored;
        });
    }

    void ProfileHeatController::start()
    {
        loop_->postDelayed(this, kPoll, [this]() {
            poll();
            return false;   // repeats
        });
    }

    void ProfileHeatController::shutdown()
    {
        if (question_ != nullptr)
        {
            question_->cancelled = true;
        }
        worker_.stop();
        if (loop_ != nullptr)
        {
            loop_->cancelPosts(this);
        }
        tracked_.clear();
        sources_.clear();
    }

    void ProfileHeatController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    ProfileHeatController::Tracked* ProfileHeatController::trackedAt(CppEditor* editor, const std::string& path)
    {
        const std::optional<std::size_t> tab = context_->documents->tabs().find(newui::utf8ToWide(path));
        const auto it = tracked_.find(editor);
        return tab && context_->documents->tabs().editorAt(*tab) == editor && it != tracked_.end() && it->second.path == path ? &it->second : nullptr;
    }

    ProfileEditor* ProfileHeatController::source()
    {
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        std::vector<std::pair<ProfileEditor*, std::wstring>> open;
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            if (auto* editor = dynamic_cast<ProfileEditor*>(tabs.editorAt(i)); editor != nullptr && editor->view() != nullptr)
            {
                open.emplace_back(editor, tabs.pathAt(i));
            }
        }
        sources_.erase(std::remove_if(sources_.begin(), sources_.end(), [&open](const auto& known) { return std::find(open.begin(), open.end(), known) == open.end(); }),
                       sources_.end());
        for (const auto& one : open)
        {
            if (std::find(sources_.begin(), sources_.end(), one) == sources_.end())
            {
                sources_.push_back(one);
            }
        }
        const auto front = std::find_if(sources_.begin(), sources_.end(), [&tabs](const auto& known) { return known.first == tabs.activeEditor(); });
        if (front != sources_.end())
        {
            std::rotate(front, front + 1, sources_.end());
        }
        return sources_.empty() ? nullptr : sources_.back().first;
    }

    void ProfileHeatController::ask()
    {
        ProfileEditor* editor = Settings::instance().getBool(Settings::kProfileHeat) ? source() : nullptr;
        ProfileModel* model = editor != nullptr ? &editor->view()->model() : nullptr;
        if (model == nullptr || model->state() == ProfileModel::State::Failed || model->shown() == nullptr || model->numbers() == nullptr)
        {
            if (question_ != nullptr)
            {
                question_->cancelled = true;
                question_.reset();
                files_ = ProfileFiles();
            }
            return;
        }
        if (model->counting() || (question_ != nullptr && question_->profile == model->shown() && questionNumbers_ == model->numbersId()))
        {
            return;
        }
        const std::shared_ptr<Question> last = std::exchange(question_, std::make_shared<Question>());
        const std::filesystem::path file = editor->currentPath();
        question_->profile = model->shown();
        question_->name = file.filename().u8string();
        question_->kept = ProfileStore::sourcesOf(file);
        question_->hideSystem = model->hideSystem();
        question_->selection = model->selection();
        question_->samples = model->numbers()->totals.samples;
        questionNumbers_ = model->numbersId();
        const bool sameProfile = last != nullptr && last->profile == question_->profile;
        question_->tree = sameProfile && last->hideSystem == question_->hideSystem ? last->tree : std::make_shared<Tree>();
        if (last != nullptr)
        {
            last->cancelled = true;
        }
        if (!sameProfile)
        {
            files_ = ProfileFiles(*question_->profile);
        }
    }

    void ProfileHeatController::poll()
    {
        ask();
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        std::set<CppEditor*> open;
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            auto* editor = dynamic_cast<CppEditor*>(tabs.editorAt(i));
            if (editor == nullptr || editor->textControl() == nullptr || editor->textControl()->foldingController() == nullptr)
            {
                continue;
            }
            open.insert(editor);
            hook(*editor, newui::wideToUtf8(tabs.pathAt(i)));
            follow(*editor, tracked_.at(editor));
        }
        for (auto it = tracked_.begin(); it != tracked_.end();)
        {
            it = open.count(it->first) != 0 ? std::next(it) : tracked_.erase(it);
        }
    }

    void ProfileHeatController::hook(CppEditor& editor, const std::string& path)
    {
        const auto found = tracked_.find(&editor);
        // A new editor may be where a closed one was: its connections then ended themselves.
        const bool same = found != tracked_.end() && !found->second.connections.empty() && found->second.connections.front().connected();
        if (same && found->second.path == path)
        {
            return;
        }
        Tracked fresh;
        fresh.path = path;
        if (same)   // the file was saved under another name
        {
            fresh.tip = found->second.tip;
            fresh.notice = found->second.notice;
            fresh.shown = found->second.shown;
        }
        else
        {
            fresh.tip = editor.textControl()->createOwned<ProfileTip>();
        }
        ProfileTip* tip = fresh.tip;
        Tracked& tracked = tracked_[&editor];
        tracked = std::move(fresh);
        const auto over = [this, at = &editor, path](const newui::Point& point) {
            const Tracked* now = trackedAt(at, path);
            if (now == nullptr)
            {
                return;
            }
            const std::optional<std::size_t> line = now->shown && now->question != nullptr && now->version == at->editVersion()
                ? at->textControl()->foldingController()->heatLineAt(point) : std::nullopt;
            now->tip->over(*at->textControl(), point,
                           line ? heatText(now->cost, now->question->samples, *line + 1, now->question->name, now->question->profile->about.startedAt) : std::string());
        };
        tracked.connections.emplace_back(editor.textControl()->onMouseMove.add([over](newui::View&, const newui::Point& point, std::uint32_t, std::uint32_t) {
            over(point);
            return newui::SyncReturn::Ignored;
        }));
        tracked.connections.emplace_back(editor.textControl()->onMouseLeft.add([tip](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            tip->hide();
            return newui::SyncReturn::Ignored;
        }));
        tracked.connections.emplace_back(editor.textControl()->onMouseDown.add([tip](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            tip->hide();
            return newui::SyncReturn::Ignored;
        }));
    }

    void ProfileHeatController::follow(CppEditor& editor, Tracked& tracked)
    {
        const std::shared_ptr<const profile::Profile> profile = question_ != nullptr ? question_->profile : nullptr;
        if (tracked.profile != profile || (tracked.compiled != nullptr && tracked.git != git_->client()))
        {
            const bool other = tracked.profile != profile;
            tracked.profile = profile;
            tracked.files = profile != nullptr ? files_.find(tracked.path) : std::vector<std::uint32_t>();
            tracked.compiled = tracked.files.empty() ? nullptr : std::make_shared<Compiled>();
            tracked.git = git_->client();   // the repository may be known only now
            tracked.question.reset();
            tracked.next = Clock::time_point();
            tracked.noticeHidden = tracked.noticeHidden && !other;
        }
        if (tracked.files.empty() || editor.textControl()->model().snapshot().length() > kMostText)
        {
            clear(editor, tracked);
            say(editor, tracked, false);
            return;
        }
        if (!tracked.counting && Clock::now() >= tracked.next && (tracked.question != question_ || tracked.version != editor.editVersion()))
        {
            count(editor, tracked);
        }
    }

    void ProfileHeatController::count(CppEditor& editor, Tracked& tracked)
    {
        struct Answer
        {
            std::optional<SourceCost> cost;   // null: cancelled
            bool lost = false;                // it would have heat, but where isn't known
        };
        tracked.counting = true;
        worker_.add([this, loop = loop_, at = &editor, path = tracked.path, version = editor.editVersion(), question = question_, files = tracked.files,
                     compiled = tracked.compiled, client = tracked.git, text = editor.textControl()->model().snapshot()]() {
            const auto started = Clock::now();
            auto answer = std::make_shared<Answer>();
            const profile::Profile& profile = *question->profile;
            if (!compiled->looked)
            {
                for (const std::uint32_t file : files)
                {
                    std::wstring source;
                    const std::optional<std::string> bytes = compiledSource(profile.files[file], { question->kept, client, profile.about.commit });
                    if (bytes && git::textOf(*bytes, source))
                    {
                        compiled->texts.emplace(file, std::move(source));
                    }
                }
                compiled->looked = true;
            }
            if (question->tree->tree == nullptr && !question->cancelled)
            {
                profile::CallTree::Options options;
                options.hideSystem = question->hideSystem;
                options.inlined = true;
                question->tree->tree = std::make_unique<const profile::CallTree>(profile, options);
            }
            if (!question->cancelled)
            {
                const std::wstring now = newui::toWideString(text.substring(0, text.length()));
                std::map<std::uint32_t, LineMap> maps;
                for (const auto& [file, source] : compiled->texts)
                {
                    maps.emplace(file, LineMap(source, now));
                }
                answer->cost = costOf(profile, *question->tree->tree, question->selection, maps, maps.empty() ? std::vector<lex::cpp::Loop>() : lex::cpp::loopsIn(now),
                                      &question->cancelled);
                if (maps.empty() && answer->cost)
                {
                    for (const std::uint32_t file : files)
                    {
                        maps.emplace(file, LineMap());
                    }
                    const std::optional<SourceCost> would = costOf(profile, *question->tree->tree, question->selection, maps, {}, &question->cancelled);
                    answer->lost = would && !heatMarks(*would, question->samples).empty();
                }
            }
            const auto took = Clock::now() - started;
            loop->post(this, [this, at, path, version, question, compiled, answer, took]() {
                Tracked* now = trackedAt(at, path);
                if (now == nullptr)
                {
                    return;
                }
                now->counting = false;
                now->next = Clock::now() + took * kRest;
                if (!answer->cost || question != question_ || compiled != now->compiled || at->editVersion() != version)
                {
                    return;   // the next poll counts again; the marks moved with the edit
                }
                now->question = question;
                now->version = version;
                now->cost = std::move(*answer->cost);
                show(*at, *now);
                say(*at, *now, answer->lost);
            });
        });
    }

    void ProfileHeatController::show(CppEditor& editor, Tracked& tracked)
    {
        std::vector<newui::HeatMark> marks = heatMarks(tracked.cost, tracked.question->samples);
        if (marks.empty())
        {
            clear(editor, tracked);
            return;
        }
        std::vector<MinimapStrip::Mark> ticks;
        for (const newui::HeatMark& mark : marks)
        {
            if (mark.count == 1)
            {
                newui::Color color = newui::TextFoldingController::heatColor();
                color.a = 0.35f + 0.65f * mark.heat;
                ticks.push_back({ mark.line, color });
            }
        }
        editor.setHeatTicks(std::move(ticks));
        newui::TextFoldingController* folding = editor.textControl()->foldingController();
        folding->setHeatMarks(std::move(marks));
        folding->setHeatLaneVisible(true);
        tracked.shown = true;
    }

    void ProfileHeatController::clear(CppEditor& editor, Tracked& tracked)
    {
        if (!tracked.shown)
        {
            return;
        }
        tracked.shown = false;
        tracked.tip->hide();
        newui::TextFoldingController* folding = editor.textControl()->foldingController();
        folding->setHeatLaneVisible(false);
        folding->setHeatMarks({});
        editor.setHeatTicks({});
    }

    void ProfileHeatController::say(CppEditor& editor, Tracked& tracked, bool lost)
    {
        if (!lost || tracked.noticeHidden)
        {
            if (tracked.notice != nullptr)
            {
                tracked.notice->hide();
            }
            return;
        }
        if (tracked.notice == nullptr)
        {
            tracked.notice = new EditorNotice();
            tracked.notice->setName("profileNotice");
            editor.addBar(tracked.notice);
        }
        if (tracked.connections.size() == kPointerConnections)
        {
            tracked.connections.emplace_back(tracked.notice->onAction.add([this, at = &editor, path = tracked.path](EditorNotice&) {
                loop_->post(this, [this, at, path]() {
                    if (Tracked* now = trackedAt(at, path))
                    {
                        now->noticeHidden = true;
                        now->notice->hide();
                    }
                });
                return newui::SyncReturn::Handled;
            }));
        }
        const std::string name = std::filesystem::u8path(tracked.path).filename().u8string();
        tracked.notice->show("No heat from " + tracked.question->name + ": the version of " + name + " it was compiled from isn't here any more.", "Hide");
    }
}
