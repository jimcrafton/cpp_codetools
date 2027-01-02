#include "ProfileModel.h"

#include <newui/runloop.h>
#include <newui/utils.h>

#include <algorithm>
#include <cstdio>
#include <exception>
#include <limits>
#include <map>
#include <numeric>
#include <tuple>
#include <utility>

namespace codetools
{
    using profile::FunctionRow;
    using profile::Profile;

    namespace
    {
        std::string withCommas(std::size_t number)
        {
            std::string text = std::to_string(number);
            for (std::size_t at = text.size(); at > 3;)
            {
                at -= 3;
                text.insert(at, ",");
            }
            return text;
        }

        std::string secondsText(double seconds)
        {
            char text[32];
            std::snprintf(text, sizeof(text), seconds < 1.0 ? "%.0f ms" : "%.1f s", seconds < 1.0 ? seconds * 1000.0 : seconds);
            return text;
        }

        std::string fileNameOf(const std::string& path)
        {
            return path.substr(path.find_last_of("\\/") + 1);   // npos + 1 is 0
        }

        // Null when it was cancelled.
        std::shared_ptr<const ProfileNumbers> count(const Profile& from, std::shared_ptr<const profile::CallTree> tree, bool hideSystem,
                                                    const profile::Selection& selection, const std::atomic<bool>& cancelled)
        {
            if (!tree)
            {
                profile::CallTree::Options options;
                options.hideSystem = hideSystem;
                tree = std::make_shared<const profile::CallTree>(from, options, &cancelled);
            }
            auto made = std::make_shared<ProfileNumbers>();
            std::optional<profile::Totals> totals;
            if (!cancelled)
            {
                totals = profile::aggregate(from, *tree, selection, &cancelled);
            }
            std::optional<FileCosts> files;
            if (totals)
            {
                files = fileCosts(from, *tree, selection, totals->samples, &cancelled);
            }
            if (!files || cancelled)
            {
                return nullptr;
            }
            made->files = std::move(*files);
            made->tree = std::move(tree);
            made->totals = std::move(*totals);
            const std::vector<profile::CallTree::Node>& nodes = made->tree->nodes();
            const std::vector<std::size_t>& total = made->totals.total;
            made->calls.resize(nodes.size() + 1);
            for (std::size_t i = 0; i < nodes.size(); ++i)
            {
                if (total[i] != 0)
                {
                    made->calls[nodes[i].caller == Profile::kNone ? nodes.size() : nodes[i].caller].push_back(static_cast<std::uint32_t>(i));
                }
            }
            for (std::vector<std::uint32_t>& calls : made->calls)
            {
                std::sort(calls.begin(), calls.end(), [&](std::uint32_t a, std::uint32_t b) { return std::tie(total[b], a) < std::tie(total[a], b); });
            }
            return made;
        }
    }

    void ProfileModel::load(const std::filesystem::path& file)
    {
        state_ = numbers_ ? State::Ready : State::Loading;   // read again: the old one stays until then
        run(file);
    }

    void ProfileModel::setHideSystem(bool hide)
    {
        if (hide != hideSystem_)
        {
            hideSystem_ = hide;
            run(loading_);
        }
    }

    void ProfileModel::setSelection(profile::Selection selection)
    {
        selection_ = std::move(selection);
        run(loading_);
    }

    bool ProfileModel::timeSelected() const
    {
        return selection_.fromNs != 0 || selection_.toNs != std::numeric_limits<std::uint64_t>::max();
    }

    void ProfileModel::selectTime(std::uint64_t fromNs, std::uint64_t toNs)
    {
        profile::Selection wanted = selection_;
        wanted.fromNs = fromNs;
        wanted.toNs = toNs;
        setSelection(std::move(wanted));
    }

    void ProfileModel::selectAllTime()
    {
        if (timeSelected())
        {
            selectTime(0, std::numeric_limits<std::uint64_t>::max());
        }
    }

    void ProfileModel::setDeclarations(const std::shared_ptr<const Profile>& of, const ProfileDeclarations& declarations)
    {
        if (of == nullptr || of != profile_)
        {
            return;
        }
        auto found = std::make_shared<const ProfileInstances>(instancesOf(*of, declarations));
        const auto same = [&found](const ProfileInstances& other) {
            return other.ofFunction == found->ofFunction && std::equal(other.all.begin(), other.all.end(), found->all.begin(), found->all.end(),
                                                                      [](const auto& a, const auto& b) { return a.key == b.key; });
        };
        if (wanted_ != nullptr ? same(*wanted_) : found->all.empty())
        {
            return;
        }
        wanted_ = std::move(found);
        run(loading_, cancel_ == nullptr);   // what is being counted may be of another selection
    }

    void ProfileModel::setOpen(std::uint32_t group, bool open)
    {
        if (instances_ != nullptr && group < instances_->all.size() && (open ? open_.insert(instances_->all[group].key).second : open_.erase(instances_->all[group].key) != 0))
        {
            fillRows();
            onChanged(*this);
        }
    }

    bool ProfileModel::sameTemplate(std::uint32_t a, std::uint32_t b) const
    {
        return instances_ != nullptr && a < instances_->ofFunction.size() && b < instances_->ofFunction.size() && instances_->ofFunction[a] != Profile::kNone &&
               instances_->ofFunction[a] == instances_->ofFunction[b];
    }

    void ProfileModel::setLoops(std::vector<HotLoop> loops)
    {
        const auto same = [](const HotLoop& a, const HotLoop& b) { return std::tie(a.line, a.endLine, a.samples, a.text) == std::tie(b.line, b.endLine, b.samples, b.text); };
        if (!std::equal(loops_.begin(), loops_.end(), loops.begin(), loops.end(), same))
        {
            loops_ = std::move(loops);
            onChanged(*this);
        }
    }

    void ProfileModel::run(std::filesystem::path file, bool onlyInstances)
    {
        if (cancel_)
        {
            *cancel_ = true;
            cancel_ = nullptr;
        }
        loading_ = std::move(file);
        if (loading_.empty() && !profile_)
        {
            onChanged(*this);   // a wish for later
            return;
        }
        cancel_ = std::make_shared<std::atomic<bool>>(false);
        counting_ = true;
        // The tree is still good when only the selection is another one.
        const bool sameTree = loading_.empty() && numbers_ && treeHides_ == hideSystem_;
        const auto job = [file = loading_, profile = profile_, tree = sameTree ? numbers_->tree : nullptr, hide = hideSystem_, selection = selection_,
                          known = onlyInstances && sameTree ? numbers_ : nullptr, instances = loading_.empty() ? wanted_ : nullptr, cancelled = cancel_]() {
            Answer answer;
            answer.hidden = hide;
            answer.profile = profile;
            try
            {
                if (!file.empty() && !*cancelled)
                {
                    answer.profile = std::make_shared<const Profile>(profile::loadProfile(file));
                    const std::uint64_t fit = profile::lengthOf(*answer.profile) / (kSamplesInPart * (answer.profile->sampleNs + 1)) + 1;
                    answer.lanes = profile::lanesOf(*answer.profile, fit < kLaneParts ? static_cast<std::size_t>(fit) : kLaneParts);
                }
                if (!*cancelled)
                {
                    answer.numbers = known ? known : count(*answer.profile, tree, hide, selection, *cancelled);
                }
                if (answer.numbers && instances)
                {
                    std::vector<std::uint32_t> groupOf;
                    groupOf.reserve(answer.profile->frames.size());
                    for (const Profile::Frame& frame : answer.profile->frames)
                    {
                        groupOf.push_back(instances->ofFunction[frame.function]);
                    }
                    if (auto samples = profile::samplesOf(*answer.profile, *answer.numbers->tree, selection, groupOf, instances->all.size(), cancelled.get()))
                    {
                        answer.instances = instances;
                        answer.ofInstances = std::move(*samples);
                    }
                }
            }
            catch (const std::exception& e)
            {
                answer.error = e.what();
                answer.error = answer.error.empty() ? "it can't be read" : answer.error;
            }
            return answer;
        };
        if (!background_)
        {
            accept(job());
            return;
        }
        newui::RunLoop* loop = &newui::RunLoop::current();
        worker_.add([this, loop, job, cancelled = cancel_]() {
            auto answer = std::make_shared<const Answer>(job());
            loop->post(this, [this, answer, cancelled]() {   // withdrawn by beforeDestruction()
                if (!*cancelled)
                {
                    accept(*answer);
                }
            });
        });
        onChanged(*this);
    }

    void ProfileModel::accept(const Answer& answer)
    {
        cancel_ = nullptr;
        counting_ = false;
        loading_.clear();
        if (!answer.error.empty())
        {
            state_ = State::Failed;
            error_ = answer.error;
            onChanged(*this);
            return;
        }
        if (profile_ != answer.profile)
        {
            profile_ = answer.profile;
            lanes_ = answer.lanes;
            colorModules();
            picked_.reset();
            pickedAll_ = false;
            wanted_ = nullptr;   // of the profile before
            open_.clear();
            file_.reset();
            mapFiles_ = nullptr;
            places_.assign(profile_->functions.size(), {});
            for (const Profile::Frame& frame : profile_->frames)
            {
                ProfilePlace& place = places_[frame.function];
                if (frame.file != Profile::kNone && frame.line != 0 && (!place.known() || std::tie(frame.file, frame.line) < std::tie(place.file, place.line)))
                {
                    place = { frame.file, frame.line };
                }
            }
        }
        state_ = State::Ready;
        error_.clear();
        numbersId_ += numbers_ != answer.numbers ? 1 : 0;
        numbers_ = answer.numbers;
        treeHides_ = answer.hidden;
        instances_ = answer.instances;
        ofInstances_ = answer.ofInstances;
        loops_.clear();
        rowIds_.assign(profile_->functions.size() + 1, numbers_->totals.functions.size());
        for (std::size_t i = 0; i < numbers_->totals.functions.size(); ++i)
        {
            const std::uint32_t function = numbers_->totals.functions[i].function;
            rowIds_[function == Profile::kNone ? profile_->functions.size() : function] = i;
        }
        fillRows();
        if (!picked_ || rowOf(*picked_) == nullptr)
        {
            pickedAll_ = false;
            picked_ = numbers_->totals.functions.empty() ? std::nullopt : std::optional<std::uint32_t>(numbers_->totals.functions.front().function);
        }
        relate();
        onChanged(*this);
    }

    void ProfileModel::colorModules()
    {
        std::vector<std::pair<bool, std::size_t>> weights(profile_->modules.size(), { false, 0 });   // has source of yours; samples
        for (const Profile::Frame& frame : profile_->frames)
        {
            if (frame.file != Profile::kNone && !profile::isSystemSource(profile_->files[frame.file].path))
            {
                weights[profile_->functions[frame.function].module].first = true;
            }
        }
        for (const Profile::Sample& sample : profile_->samples)
        {
            ++weights[profile_->functions[profile_->frames[profile_->nodes[sample.node].frame].function].module].second;
        }
        std::vector<std::size_t> order(weights.size());
        std::iota(order.begin(), order.end(), std::size_t{ 0 });
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return weights[b] < weights[a]; });
        colors_.assign(order.size(), kColors);
        for (std::size_t i = 0; i < order.size() && i < kColors; ++i)
        {
            colors_[order[i]] = i;
        }
    }

    std::size_t ProfileModel::colorOf(std::uint32_t function) const
    {
        return function == Profile::kNone || !profile_ ? kColors : colors_[profile_->functions[function].module];
    }

    std::vector<ProfileModel::Colored> ProfileModel::legend() const
    {
        std::vector<Colored> made;
        if (!numbers_)
        {
            return made;
        }
        std::vector<std::string> names(kColors + 1);
        for (const FunctionRow& row : numbers_->totals.functions)
        {
            const std::size_t color = colorOf(row.function);
            names[color] = color == kColors ? "other modules" : moduleOf(row.function);
        }
        for (std::size_t i = 0; i < names.size(); ++i)
        {
            if (!names[i].empty())
            {
                made.push_back({ i, names[i] });
            }
        }
        return made;
    }

    void ProfileModel::setSearch(const std::string& text)
    {
        const std::string lower = newui::toLowerCase(text);
        if (lower != search_)
        {
            search_ = lower;
            fillRows();
            onChanged(*this);
        }
    }

    void ProfileModel::sortBy(Sort column)
    {
        descending_ = column == sort_ ? !descending_ : column == Sort::Own || column == Sort::Total;
        sort_ = column;
        fillRows();
        onChanged(*this);
    }

    void ProfileModel::setFile(const std::optional<MapFile>& file)
    {
        if (profile_ == nullptr || file == file_)
        {
            return;
        }
        file_ = file;
        inFile_.assign(profile_->functions.size(), false);
        if (file_ && file_->file != Profile::kNone)
        {
            const std::vector<std::uint32_t> first = firstVersions(*profile_);
            for (const Profile::Frame& frame : profile_->frames)
            {
                if (frame.file != Profile::kNone && first[frame.file] == file_->file)
                {
                    inFile_[frame.function] = true;
                }
            }
        }
        fillRows();
        onChanged(*this);
    }

    void ProfileModel::setMapFiles(const std::shared_ptr<const Profile>& of, std::vector<MapFile> files)
    {
        if (of != nullptr && of == profile_ && (mapFiles_ == nullptr || *mapFiles_ != files))
        {
            mapFiles_ = std::make_shared<const std::vector<MapFile>>(std::move(files));
            onChanged(*this);
        }
    }

    std::uint32_t ProfileModel::hottestLineOf(std::uint32_t file) const
    {
        if (!numbers_ || file >= profile_->files.size())
        {
            return 0;
        }
        const std::vector<std::uint32_t> first = firstVersions(*profile_);
        std::map<std::uint32_t, std::uint32_t> groups;   // by line
        std::vector<std::uint32_t> groupOf;
        groupOf.reserve(profile_->frames.size());
        for (const Profile::Frame& frame : profile_->frames)
        {
            const bool here = frame.file != Profile::kNone && frame.line != 0 && first[frame.file] == file;
            groupOf.push_back(here ? groups.try_emplace(frame.line, static_cast<std::uint32_t>(groups.size())).first->second : Profile::kNone);
        }
        const auto samples = profile::samplesOf(*profile_, *numbers_->tree, selection_, groupOf, groups.size());
        std::uint32_t hottest = 0;
        profile::GroupSamples most;
        for (const auto& [line, group] : groups)
        {
            const profile::GroupSamples& one = (*samples)[group];
            if (std::tie(most.own, most.total) < std::tie(one.own, one.total))
            {
                most = one;
                hottest = line;
            }
        }
        return hottest;
    }

    void ProfileModel::fillRows()
    {
        ++rowsId_;
        rows_.clear();
        if (!numbers_)
        {
            return;
        }
        found_.assign(rowIds_.size(), false);
        struct Keyed
        {
            ProfileFunctionRow row;
            std::string text;
            bool found = true;
        };
        const std::size_t templates = instances_ != nullptr ? instances_->all.size() : 0;
        std::vector<std::vector<Keyed>> ofTemplate(templates);
        std::vector<Keyed> found;
        for (const FunctionRow& row : numbers_->totals.functions)   // by own time, then total
        {
            const std::string name = newui::toLowerCase(nameOf(row.function));
            const std::string place = newui::toLowerCase(placeText(row.function));
            const std::uint32_t group = templates == 0 || row.function == Profile::kNone ? Profile::kNone : instances_->ofFunction[row.function];
            const bool inFile = !file_ || (row.function != Profile::kNone && inFile_[row.function]);
            const bool matches = inFile && (search_.empty() || name.find(search_) != std::string::npos || place.find(search_) != std::string::npos ||
                newui::toLowerCase(moduleOf(row.function)).find(search_) != std::string::npos);
            found_[row.function == Profile::kNone ? found_.size() - 1 : row.function] = matches;
            Keyed one{ {}, sort_ == Sort::Name ? name : sort_ == Sort::Place ? place : std::string(), matches };
            static_cast<FunctionRow&>(one.row) = row;
            one.row.group = group;
            (group == Profile::kNone ? found : ofTemplate[group]).push_back(std::move(one));
        }
        for (std::size_t i = 0; i < templates; ++i)
        {
            std::vector<Keyed>& instances = ofTemplate[i];
            if (instances.size() == 1)
            {
                instances.front().row.group = Profile::kNone;   // the others have no samples here
                found.push_back(std::move(instances.front()));
            }
            else if (!instances.empty())
            {
                Keyed all = instances.front();   // the hottest
                all.found = std::any_of(instances.begin(), instances.end(), [](const Keyed& one) { return one.found; });
                all.row.own = ofInstances_[i].own;
                all.row.total = ofInstances_[i].total;
                all.row.instances = instances.size();
                all.row.open = open_.count(instances_->all[i].key) != 0;
                all.text = sort_ == Sort::Name ? newui::toLowerCase(instances_->all[i].name) : all.text;
                found.push_back(std::move(all));
            }
        }
        found.erase(std::remove_if(found.begin(), found.end(), [](const Keyed& one) { return !one.found; }), found.end());
        const auto before = [this](const Keyed& a, const Keyed& b) {
            switch (sort_)
            {
            case Sort::Own: return a.row.own < b.row.own;
            case Sort::Total: return a.row.total < b.row.total;
            default: return a.text < b.text;
            }
        };
        const auto sorted = [&](const Keyed& a, const Keyed& b) { return descending_ ? before(b, a) : before(a, b); };
        if (templates != 0)
        {
            // As without templates where the sorted column says nothing: by own time, then total.
            std::stable_sort(found.begin(), found.end(), [](const Keyed& a, const Keyed& b) { return std::tie(b.row.own, b.row.total) < std::tie(a.row.own, a.row.total); });
        }
        std::stable_sort(found.begin(), found.end(), sorted);
        rows_.reserve(found.size());
        for (const Keyed& one : found)
        {
            rows_.push_back(one.row);
            if (one.row.open)
            {
                std::vector<Keyed>& instances = ofTemplate[one.row.group];
                std::stable_sort(instances.begin(), instances.end(), sorted);
                for (const Keyed& instance : instances)
                {
                    rows_.push_back(instance.row);
                }
            }
        }
    }

    void ProfileModel::pick(std::uint32_t function, bool all)
    {
        if ((picked_ != function || pickedAll_ != all) && rowOf(function) != nullptr)
        {
            if (picked_ != function)
            {
                loops_.clear();
            }
            picked_ = function;
            pickedAll_ = all;
            relate();
            onChanged(*this);
        }
    }

    void ProfileModel::relate()
    {
        callers_.clear();
        callees_.clear();
        if (picked_)
        {
            callers_ = profile::callersOf(*numbers_->tree, numbers_->totals, *picked_);
            callees_ = profile::calleesOf(*numbers_->tree, numbers_->totals, *picked_);
        }
    }

    bool ProfileModel::found(std::uint32_t function) const
    {
        const std::size_t at = function == Profile::kNone && !found_.empty() ? found_.size() - 1 : function;
        return at < found_.size() && found_[at];
    }

    const FunctionRow* ProfileModel::rowOf(std::uint32_t function) const
    {
        const std::size_t at = function == Profile::kNone && !rowIds_.empty() ? rowIds_.size() - 1 : function;
        return at < rowIds_.size() && rowIds_[at] < numbers_->totals.functions.size() ? &numbers_->totals.functions[rowIds_[at]] : nullptr;
    }

    std::string ProfileModel::nameOf(std::uint32_t function) const
    {
        if (function == Profile::kNone || !profile_)
        {
            return "(no caller of yours)";
        }
        const std::string& name = profile_->functions[function].name;
        return name.empty() ? "(no name)" : name;
    }

    std::string ProfileModel::twinsText(std::uint32_t function) const
    {
        const std::size_t twins = function == Profile::kNone || !profile_ ? 0 : profile_->functions[function].twins.size();
        return twins == 0 ? std::string() : "or one of " + std::to_string(twins) + " others with the same code";
    }

    std::string ProfileModel::moduleOf(std::uint32_t function) const
    {
        return function == Profile::kNone || !profile_ ? "(system)" : profile_->modules[profile_->functions[function].module];
    }

    ProfilePlace ProfileModel::placeOf(std::uint32_t function) const
    {
        const FunctionRow* row = rowOf(function);
        if (row != nullptr && row->file != Profile::kNone)
        {
            return { row->file, row->line };
        }
        return function < places_.size() ? places_[function] : ProfilePlace();
    }

    std::string ProfileModel::placeText(std::uint32_t function) const
    {
        const ProfilePlace place = placeOf(function);
        return place.known() ? fileNameOf(profile_->files[place.file].path) + ":" + std::to_string(place.line) : std::string();
    }

    std::string ProfileModel::shareText(std::size_t samples) const
    {
        const std::size_t all = numbers_ ? numbers_->totals.samples : 0;
        char text[32];
        std::snprintf(text, sizeof(text), "%.1f%%", all == 0 ? 0.0 : 100.0 * static_cast<double>(samples) / static_cast<double>(all));
        return text;
    }

    std::string ProfileModel::summary() const
    {
        if (!profile_ || !numbers_)
        {
            return {};
        }
        const std::size_t samples = numbers_->totals.samples;
        std::string text = profile_->about.program;
        text += profile_->about.preset.empty() ? "" : ", built with " + profile_->about.preset;
        text += ", " + secondsText(static_cast<double>(profile::lengthOf(*profile_)) / 1e9);
        text += ", " + withCommas(samples) + (samples == profile_->samples.size() ? "" : " of " + withCommas(profile_->samples.size())) + " samples (";
        return text + secondsText(static_cast<double>(samples) * static_cast<double>(profile_->sampleNs) / 1e9) + " of CPU time)";
    }

    std::string ProfileModel::note() const
    {
        std::string text;
        const auto add = [&text](const std::string& part) { text += (text.empty() ? "" : "; ") + part; };
        if (!profile_)
        {
            return text;
        }
        if (!profile_->about.note.empty())
        {
            add(profile_->about.note);
        }
        if (profile_->withoutStack != 0)
        {
            add(withCommas(static_cast<std::size_t>(profile_->withoutStack)) + " samples without a stack are left out");
        }
        if (profile_->lostEvents != 0)
        {
            add(withCommas(static_cast<std::size_t>(profile_->lostEvents)) + " events were lost while recording");
        }
        if (hideSystem_ && numbers_ && treeHides_ && !numbers_->tree->hidesSystem() && !profile_->samples.empty())
        {
            add("system code is shown: no function here has source of yours");
        }
        return text;
    }

    void ProfileModel::beforeDestruction()
    {
        if (cancel_)
        {
            *cancel_ = true;
        }
        worker_.stop();
        if (background_ && newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
        newui::Model::beforeDestruction();
    }

    const std::vector<std::uint32_t>* ProfileTreeModel::callsAt(const std::vector<std::size_t>& path) const
    {
        const std::shared_ptr<const ProfileNumbers>& numbers = model_.numbers();
        if (!numbers)
        {
            return nullptr;
        }
        const std::vector<std::uint32_t>* calls = &numbers->calls.back();
        for (const std::size_t step : path)
        {
            if (step >= calls->size())
            {
                return nullptr;
            }
            calls = &numbers->calls[(*calls)[step]];
        }
        return calls;
    }

    std::uint32_t ProfileTreeModel::nodeAt(const std::vector<std::size_t>& path) const
    {
        if (path.empty())
        {
            return Profile::kNone;
        }
        const std::vector<std::uint32_t>* calls = callsAt({ path.begin(), path.end() - 1 });
        return calls != nullptr && path.back() < calls->size() ? (*calls)[path.back()] : Profile::kNone;
    }

    std::size_t ProfileTreeModel::samplesAt(const std::vector<std::size_t>& path) const
    {
        const std::uint32_t node = nodeAt(path);
        return node == Profile::kNone ? 0 : model_.numbers()->totals.total[node];
    }

    std::vector<std::size_t> ProfileTreeModel::hottestPath() const
    {
        std::vector<std::size_t> path;
        const std::shared_ptr<const ProfileNumbers>& numbers = model_.numbers();
        if (!numbers || numbers->calls.back().empty())
        {
            return path;
        }
        std::uint32_t node = numbers->calls.back().front();   // the hottest one, however little that is
        path.push_back(0);
        while (!numbers->calls[node].empty())
        {
            const std::uint32_t next = numbers->calls[node].front();
            if (numbers->totals.total[next] * 2 < numbers->totals.total[node])
            {
                break;
            }
            node = next;
            path.push_back(0);
        }
        return path;
    }

    std::size_t ProfileTreeModel::childCount(const std::vector<std::size_t>& path) const
    {
        const std::vector<std::uint32_t>* calls = callsAt(path);
        return calls != nullptr ? calls->size() : 0;
    }

    std::any ProfileTreeModel::value(const std::any& key)
    {
        const auto* path = std::any_cast<std::vector<std::size_t>>(&key);
        const std::uint32_t node = path != nullptr ? nodeAt(*path) : Profile::kNone;
        if (node == Profile::kNone)
        {
            return std::any();
        }
        const std::size_t samples = model_.numbers()->totals.total[node];
        return model_.shareText(samples) + "  " + model_.nameOf(model_.numbers()->tree->nodes()[node].function) + "  (" + withCommas(samples) + ")";
    }
}
