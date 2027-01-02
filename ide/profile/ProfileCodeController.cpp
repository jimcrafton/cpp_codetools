#include "ProfileCodeController.h"

#include "../DocumentsController.h"
#include "../ExplorerController.h"
#include "../git/GitController.h"
#include "ProfileStore.h"
#include "ProfileView.h"

#include <CppEditor.h>
#include <DocumentTabs.h>

#include <git/changes.h>
#include <git/client.h>
#include <lex/cpp_loops.h>

#include <newui/runloop.h>
#include <newui/utils.h>

#include <algorithm>
#include <iterator>
#include <set>

namespace codetools
{
    using CodeToolsVsix::CppEditor;
    using profile::Profile;

    namespace
    {
        // As it is on disk.
        std::optional<std::wstring> textOnDisk(const std::string& path)
        {
            const std::optional<std::string> bytes = readSource(path);
            std::wstring text;
            if (!bytes || !git::textOf(*bytes, text))
            {
                return std::nullopt;
            }
            return text;
        }

        std::optional<std::wstring> compiledText(const Profile::SourceFile& file, const SourcePlaces& places)
        {
            const std::optional<std::string> bytes = compiledSource(file, places);
            std::wstring text;
            return bytes && git::textOf(*bytes, text) ? std::optional<std::wstring>(std::move(text)) : std::nullopt;
        }

        std::wstring textOf(const newui::text::PieceTree& tree)
        {
            return newui::toWideString(tree.substring(0, tree.length()));
        }
    }

    const profile::CallTree& ProfileCodeController::Trees::of(const Profile& profile, bool hideSystem)
    {
        std::unique_ptr<const profile::CallTree>& tree = byHidden[hideSystem];
        if (tree == nullptr)
        {
            profile::CallTree::Options options;
            options.hideSystem = hideSystem;
            options.inlined = true;
            tree = std::make_unique<const profile::CallTree>(profile, options);
        }
        return *tree;
    }

    bool ProfileCodeController::LoopsOf::operator==(const LoopsOf& other) const
    {
        return numbers == other.numbers && function == other.function && declarations == other.declarations && version == other.version && written == other.written;
    }

    void ProfileCodeController::bind(IdeContext& context, ExplorerController& explorer, GitController& git)
    {
        context_ = &context;
        explorer_ = &explorer;
        git_ = &git;
        loop_ = &newui::RunLoop::current();
        connect(context.documents->onOpenProfiled, [this](DocumentsController&, const std::wstring& profile, const Profile::SourceFile& file, std::size_t line) {
            open(profile, file, line);
            return newui::SyncReturn::Handled;
        });
    }

    void ProfileCodeController::start()
    {
        loop_->postDelayed(this, kPoll, [this]() {
            poll();
            return false;   // repeats
        });
    }

    void ProfileCodeController::shutdown()
    {
        *stopped_ = true;
        worker_.stop();
        opener_.stop();
        if (loop_ != nullptr)
        {
            loop_->cancelPosts(this);
        }
        tracked_.clear();
        order_.clear();
    }

    void ProfileCodeController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    ProfileCodeController::Tracked* ProfileCodeController::trackedAt(ProfileEditor* editor, const std::shared_ptr<const Profile>& profile)
    {
        const auto it = tracked_.find(editor);
        if (it == tracked_.end() || it->second.profile != profile)
        {
            return nullptr;
        }
        const std::optional<std::size_t> tab = context_->documents->tabs().find(it->second.path);
        return tab && context_->documents->tabs().editorAt(*tab) == editor ? &it->second : nullptr;
    }

    std::optional<std::pair<newui::text::PieceTree, std::uint64_t>> ProfileCodeController::textInEditor(const std::string& path) const
    {
        const std::wstring wide = std::filesystem::u8path(path).make_preferred().wstring();
        auto* editor = dynamic_cast<CppEditor*>(context_->documents->tabs().bufferFor(wide));
        if (editor == nullptr || editor->textControl() == nullptr)
        {
            return std::nullopt;
        }
        return std::make_pair(editor->textControl()->model().snapshot(), editor->editVersion());
    }

    std::vector<std::pair<std::string, newui::text::PieceTree>> ProfileCodeController::textsInEditors() const
    {
        std::vector<std::pair<std::string, newui::text::PieceTree>> texts;
        const auto add = [&](CodeToolsVsix::NativeEditor* editor, const std::wstring& path) {
            auto* cpp = dynamic_cast<CppEditor*>(editor);
            if (cpp == nullptr || cpp->textControl() == nullptr)
            {
                return;
            }
            texts.emplace_back(newui::wideToUtf8(path), cpp->textControl()->model().snapshot());
        };
        const CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            add(tabs.editorAt(i), tabs.pathAt(i));
        }
        for (std::size_t i = 0; i < tabs.hiddenCount(); ++i)
        {
            add(tabs.hiddenEditorAt(i), tabs.hiddenPathAt(i));
        }
        return texts;
    }

    std::map<std::uint32_t, newui::text::PieceTree> ProfileCodeController::textsInEditors(const Tracked& tracked) const
    {
        std::map<std::uint32_t, newui::text::PieceTree> texts;
        for (const auto& [path, text] : textsInEditors())
        {
            for (const std::uint32_t file : tracked.files.find(path))
            {
                texts.insert_or_assign(file, text);
            }
        }
        return texts;
    }

    ProfileEditor* ProfileCodeController::lastProfile()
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
        order_.erase(std::remove_if(order_.begin(), order_.end(), [&open](const auto& known) { return std::find(open.begin(), open.end(), known) == open.end(); }), order_.end());
        for (const auto& one : open)
        {
            if (std::find(order_.begin(), order_.end(), one) == order_.end())
            {
                order_.push_back(one);
            }
        }
        const auto front = std::find_if(order_.begin(), order_.end(), [&tabs](const auto& known) { return known.first == tabs.activeEditor(); });
        if (front != order_.end())
        {
            std::rotate(front, front + 1, order_.end());
        }
        return order_.empty() ? nullptr : order_.back().first;
    }

    void ProfileCodeController::poll()
    {
        lastProfile();
        for (auto it = tracked_.begin(); it != tracked_.end();)
        {
            const bool open = std::any_of(order_.begin(), order_.end(), [&it](const auto& known) { return known.first == it->first && known.second == it->second.path; });
            it = open ? std::next(it) : tracked_.erase(it);
        }
        for (const auto& [editor, path] : order_)
        {
            const std::shared_ptr<const Profile>& profile = editor->view()->model().shown();
            Tracked& tracked = tracked_[editor];
            if (tracked.path != path || tracked.profile != profile)
            {
                tracked = Tracked();
                tracked.path = path;
                tracked.profile = profile;
                if (profile != nullptr)
                {
                    tracked.places.kept = ProfileStore::sourcesOf(path);
                    tracked.places.commit = profile->about.commit;
                    tracked.files = ProfileFiles(*profile);
                    tracked.trees = std::make_shared<Trees>();
                }
            }
            if (profile != nullptr)
            {
                tracked.places.git = git_->client();
                follow(*editor, tracked);
            }
        }
    }

    bool ProfileCodeController::changed(const Profile& profile, const cpptools::IndexSnapshot& before, const cpptools::IndexSnapshot& now)
    {
        return !before.sameAs(now) && std::any_of(profile.files.begin(), profile.files.end(), [&](const Profile::SourceFile& file) {
            return !profile::isSystemSource(file.path) && before.file(file.path) != now.file(file.path);
        });
    }

    void ProfileCodeController::follow(ProfileEditor& editor, Tracked& tracked)
    {
        const ProfileModel& model = editor.view()->model();
        if (!tracked.looking && Clock::now() >= tracked.nextLook && explorer_->index() != nullptr)
        {
            tracked.nextLook = Clock::now() + kLookAgain;
            std::shared_ptr<const cpptools::IndexSnapshot> index = explorer_->index()->snapshot();
            if (tracked.index == nullptr || changed(*tracked.profile, *tracked.index, *index))
            {
                look(editor, tracked, std::move(index));
            }
            else
            {
                tracked.index = std::move(index);   // what it holds on to is what the index has
            }
        }
        if (model.mapShown() && !tracked.mapping && Clock::now() >= tracked.nextMap)
        {
            findMapFiles(editor, tracked);
        }
        if (model.counting() || model.numbers() == nullptr || tracked.declarations == nullptr)
        {
            return;
        }
        if (!tracked.pricing && (!tracked.costs || tracked.costs->numbers != model.numbersId() || tracked.costs->declarations != tracked.declarations))
        {
            price(editor, tracked);
        }
        if (!tracked.counting && Clock::now() >= tracked.nextCount && context_->documents->tabs().activeEditor() == &editor)
        {
            countLoops(editor, tracked);
        }
    }

    void ProfileCodeController::look(ProfileEditor& editor, Tracked& tracked, std::shared_ptr<const cpptools::IndexSnapshot> index)
    {
        tracked.looking = true;
        worker_.add([this, loop = loop_, at = &editor, profile = tracked.profile, places = tracked.places, index = std::move(index), edited = textsInEditors(tracked),
                     stopped = stopped_]() {
            const auto started = Clock::now();
            bool behind = false;
            // The text the index read: the file's, or that of its editor; nullopt when it is neither any more.
            const auto textRead = [&](std::uint32_t file) -> std::optional<std::wstring> {
                const std::string& path = profile->files[file].path;
                const std::string bytes = readSource(path).value_or(std::string());
                std::wstring text;
                if (index->readText(path, bytes))
                {
                    return git::textOf(bytes, text) ? std::optional<std::wstring>(std::move(text)) : std::nullopt;
                }
                if (const auto editor = edited.find(file); editor != edited.end())
                {
                    text = textOf(editor->second);
                    if (index->readText(path, newui::wideToUtf8(text)))
                    {
                        return text;
                    }
                }
                behind = true;
                return std::nullopt;
            };
            std::map<std::uint32_t, std::optional<LineMap>> maps;
            const auto lineNow = [&](std::uint32_t file, std::size_t line) -> std::optional<std::size_t> {
                const auto [found, added] = maps.try_emplace(file);
                if (added && !*stopped)
                {
                    const std::optional<std::wstring> now = textRead(file);
                    const std::optional<std::wstring> compiled = now ? compiledText(profile->files[file], places) : std::nullopt;
                    found->second = !compiled ? std::nullopt : std::optional<LineMap>(*compiled == *now ? LineMap() : LineMap(*compiled, *now));
                }
                return found->second ? found->second->now(line) : std::nullopt;
            };
            const auto symbolsIn = [&](const std::string& path) { return *stopped ? std::vector<cpptools::IndexedSymbol>() : index->symbolsIn(path); };
            auto declarations = std::make_shared<const ProfileDeclarations>(declarationsOf(*profile, symbolsIn, lineNow));
            const auto took = Clock::now() - started;
            loop->post(this, [this, at, profile, index, declarations, took, behind]() {
                Tracked* now = trackedAt(at, profile);
                if (now == nullptr)
                {
                    return;
                }
                now->looking = false;
                const auto rest = took * kRest;
                now->nextLook = Clock::now() + (rest > Clock::duration(kLookAgain) ? rest : Clock::duration(kLookAgain));
                now->behind = behind ? now->behind + 1 : 0;
                if (behind && now->declarations != nullptr && now->behind < kMostBehind)
                {
                    return;   // typed on, or not read again yet: as it was, and another look
                }
                now->index = index;
                now->declarations = declarations;
                at->view()->model().setDeclarations(profile, *declarations);
            });
        });
    }

    void ProfileCodeController::findMapFiles(ProfileEditor& editor, Tracked& tracked)
    {
        tracked.nextMap = Clock::now() + kLookAgain;
        const std::shared_ptr<const cpptools::IndexSnapshot> index = explorer_->index() != nullptr ? explorer_->index()->snapshot() : nullptr;
        const bool same = index == nullptr || tracked.mapIndex == nullptr ? index == tracked.mapIndex : index->sameAs(*tracked.mapIndex);
        if (tracked.mapped && same)
        {
            return;
        }
        tracked.mapping = true;
        worker_.add([this, loop = loop_, at = &editor, profile = tracked.profile, index, stopped = stopped_]() {
            const auto started = Clock::now();
            const std::vector<std::string> project = index != nullptr ? index->files() : std::vector<std::string>();   // what the explorer reads
            auto files = std::make_shared<std::vector<MapFile>>(mapFiles(*profile, project, lineCounts_, stopped.get()));
            const auto took = Clock::now() - started;
            loop->post(this, [this, at, profile, index, files, took]() {
                if (Tracked* now = trackedAt(at, profile))
                {
                    now->mapping = false;
                    now->mapped = true;
                    now->mapIndex = index;
                    const auto rest = took * kRest;
                    now->nextMap = Clock::now() + (rest > Clock::duration(kLookAgain) ? rest : Clock::duration(kLookAgain));
                    at->view()->model().setMapFiles(profile, std::move(*files));
                }
            });
        });
    }

    void ProfileCodeController::price(ProfileEditor& editor, Tracked& tracked)
    {
        const ProfileModel& model = editor.view()->model();
        auto costs = std::make_shared<Costs>();
        costs->numbers = model.numbersId();
        costs->declarations = tracked.declarations;
        costs->samples = model.numbers()->totals.samples;
        costs->part = model.timeSelected();
        tracked.pricing = true;
        worker_.add([this, loop = loop_, at = &editor, profile = tracked.profile, trees = tracked.trees, hide = model.hideSystem(), selection = model.selection(), costs,
                     stopped = stopped_]() {
            const profile::CallTree& tree = trees->of(*profile, hide);
            if (const std::optional<profile::Totals> totals = profile::aggregate(*profile, tree, selection, stopped.get()))
            {
                costs->costs = declarationCosts(tree, *totals, *costs->declarations);
                for (std::size_t i = 0; i < costs->declarations->all.size(); ++i)
                {
                    costs->byUsr.emplace(costs->declarations->all[i].usr, static_cast<std::uint32_t>(i));
                }
            }
            loop->post(this, [this, at, profile, costs]() {
                if (Tracked* now = trackedAt(at, profile))
                {
                    now->pricing = false;
                    now->costs = std::move(*costs);
                }
            });
        });
    }

    std::string ProfileCodeController::costOf(const std::string& usr) const
    {
        const auto tracked = order_.empty() ? tracked_.end() : tracked_.find(order_.back().first);
        if (tracked == tracked_.end() || !tracked->second.costs)
        {
            return {};
        }
        const Costs& costs = *tracked->second.costs;
        const auto found = costs.byUsr.find(usr);
        return found == costs.byUsr.end() ? std::string()
                                          : costText(*tracked->second.profile, *costs.declarations, costs.costs[found->second], costs.samples, costs.part);
    }

    void ProfileCodeController::countLoops(ProfileEditor& editor, Tracked& tracked)
    {
        ProfileModel& model = editor.view()->model();
        LoopsOf wanted;
        wanted.numbers = model.numbersId();
        wanted.function = model.picked();
        wanted.declarations = tracked.declarations;
        const ProfilePlace place = model.picked() ? model.placeOf(*model.picked()) : ProfilePlace();
        if (!place.known())
        {
            tracked.loops = std::move(wanted);   // which has none
            return;
        }
        const std::string path = tracked.profile->files[place.file].path;
        const auto text = textInEditor(path);
        if (text)
        {
            wanted.version = text->second + 1;
        }
        else if (mayRead(std::filesystem::u8path(path)))
        {
            std::error_code ec;
            wanted.written = std::filesystem::last_write_time(std::filesystem::u8path(path), ec);
        }
        if (tracked.loops && *tracked.loops == wanted)
        {
            return;
        }
        // The function, and the others of its declaration.
        std::set<std::uint32_t> functions{ *model.picked() };
        if (*model.picked() < tracked.declarations->ofFunction.size() && tracked.declarations->ofFunction[*model.picked()] != Profile::kNone)
        {
            const std::vector<std::uint32_t>& all = tracked.declarations->all[tracked.declarations->ofFunction[*model.picked()]].functions;
            functions.insert(all.begin(), all.end());
        }
        tracked.counting = true;
        tracked.loops = wanted;
        worker_.add([this, loop = loop_, at = &editor, profile = tracked.profile, places = tracked.places, trees = tracked.trees, files = tracked.files.find(path), path,
                     snapshot = text ? std::optional<newui::text::PieceTree>(text->first) : std::nullopt, functions = std::move(functions), hide = model.hideSystem(),
                     selection = model.selection(), samples = model.numbers()->totals.samples, wanted, stopped = stopped_]() {
            const auto started = Clock::now();
            auto loops = std::make_shared<std::vector<HotLoop>>();
            const std::optional<std::wstring> now = snapshot ? std::optional<std::wstring>(textOf(*snapshot)) : textOnDisk(path);
            std::map<std::uint32_t, LineMap> maps;
            for (std::size_t i = 0; now && i < files.size(); ++i)
            {
                if (const std::optional<std::wstring> compiled = compiledText(profile->files[files[i]], places))
                {
                    maps.emplace(files[i], LineMap(*compiled, *now));
                }
            }
            if (!maps.empty())
            {
                std::set<std::size_t> lines;
                for (const Profile::Frame& frame : profile->frames)
                {
                    const auto map = functions.count(frame.function) != 0 && frame.line != 0 ? maps.find(frame.file) : maps.end();
                    if (const std::optional<std::size_t> line = map != maps.end() ? map->second.now(frame.line) : std::nullopt)
                    {
                        lines.insert(*line);
                    }
                }
                if (const std::optional<SourceCost> cost = codetools::costOf(*profile, trees->of(*profile, hide), selection, maps, lex::cpp::loopsIn(*now), stopped.get()))
                {
                    *loops = hotLoops(*cost, { lines.begin(), lines.end() }, *now, samples);
                }
            }
            const auto took = Clock::now() - started;
            loop->post(this, [this, at, profile, wanted, loops, took]() {
                Tracked* tracked = trackedAt(at, profile);
                if (tracked == nullptr)
                {
                    return;
                }
                tracked->counting = false;
                tracked->nextCount = Clock::now() + took * kRest;
                ProfileModel& model = at->view()->model();
                if (tracked->loops && *tracked->loops == wanted && !model.counting() && model.numbersId() == wanted.numbers && model.picked() == wanted.function)
                {
                    model.setLoops(std::move(*loops));
                }
                else
                {
                    tracked->loops.reset();   // the next poll asks again
                }
            });
        });
    }

    void ProfileCodeController::open(const std::wstring& profile, const Profile::SourceFile& file, std::size_t line)
    {
        SourcePlaces places;
        places.kept = ProfileStore::sourcesOf(profile);
        places.git = git_->client();
        for (const auto& [editor, tracked] : tracked_)
        {
            if (tracked.path == profile && tracked.profile != nullptr)
            {
                places.commit = tracked.profile->about.commit;
            }
        }
        const auto text = textInEditor(file.path);
        enum class Found { Here, Changed, Unknown, Missing };   // out here: MSVC loses its == in a lambda inside a lambda
        opener_.add([this, loop = loop_, file, line, places, snapshot = text ? std::optional<newui::text::PieceTree>(text->first) : std::nullopt]() {
            Found found = Found::Here;
            std::size_t at = line;
            const SourceState state = sourceState(file);
            if (state == SourceState::Missing)
            {
                found = Found::Missing;
            }
            else if (const std::optional<std::wstring> now = snapshot ? std::optional<std::wstring>(textOf(*snapshot)) : textOnDisk(file.path))
            {
                if (const std::optional<std::wstring> compiled = compiledText(file, places))
                {
                    const LineMap map(*compiled, *now);
                    if (const std::optional<std::size_t> moved = map.now(line))
                    {
                        at = *moved;
                    }
                    else
                    {
                        found = Found::Changed;
                        std::size_t before = line;   // the last one above it that is still there
                        while (before > 1 && !map.now(before))
                        {
                            --before;
                        }
                        at = map.now(before).value_or(0) + 1;
                    }
                }
                else if (state == SourceState::Changed)
                {
                    found = Found::Unknown;
                }
            }
            loop->post(this, [this, file, line, found, at]() {
                const std::filesystem::path path = std::filesystem::u8path(file.path).make_preferred();
                const std::string name = path.filename().u8string();
                if (found == Found::Missing)
                {
                    context_->status(file.path + " isn't on this computer");
                    return;
                }
                if (context_->documents->openAt(path.wstring(), at, 1) == nullptr)
                {
                    return;   // it said why
                }
                if (found == Found::Changed)
                {
                    context_->status("Line " + std::to_string(line) + " of " + name + " was changed since the recording: this is where it was");
                }
                else if (found == Found::Unknown)
                {
                    context_->status(name + " has changed since the recording: line " + std::to_string(line) + " may be another one now");
                }
            });
        });
    }
}
