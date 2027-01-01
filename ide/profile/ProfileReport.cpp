#include "ProfileReport.h"

#include "ProfileCode.h"
#include "ProfileHeat.h"

#include <lex/cpp_loops.h>
#include <mcp/json.h>

#include <newui/utils.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace codetools
{
    using profile::GroupSamples;
    using profile::Profile;

    namespace
    {
        constexpr std::uint32_t kNone = Profile::kNone;
        constexpr std::size_t kMostText = 200;       // of a source line
        constexpr std::size_t kMostNames = 10;       // in a message
        constexpr std::size_t kFilesForLoops = 20;   // the hottest ones, by own time and by all of it
        constexpr std::size_t kFewSamples = 200;
        constexpr double kNsPerSecond = 1e9;

        struct Cancelled {};

        std::string dateText(std::uint64_t time)
        {
            const std::time_t at = static_cast<std::time_t>(time);
            std::tm local{};
            char text[32] = "";
            if (time != 0 && ::localtime_s(&local, &at) == 0)
            {
                std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &local);
            }
            return text;
        }

        double rounded(double value, double steps)
        {
            return std::round(value * steps) / steps;
        }

        std::string nameOf(const Profile& profile, std::uint32_t function)
        {
            if (function == kNone)
            {
                return "(system code without a caller of yours)";
            }
            const Profile::Function& one = profile.functions[function];
            return !one.name.empty() ? one.name : one.module < profile.modules.size() ? "(no name) in " + profile.modules[one.module] : "(no name)";
        }

        std::string lowered(std::string text)
        {
            for (char& c : text)
            {
                c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
            }
            return text;
        }

        // A line of a text without its indent, 1-based.
        std::string lineText(const std::wstring& text, const std::vector<std::size_t>& starts, std::size_t line)
        {
            if (line == 0 || line > starts.size())
            {
                return {};
            }
            const std::size_t from = starts[line - 1];
            const std::size_t end = text.find_first_of(L"\r\n", from);
            const std::size_t first = text.find_first_not_of(L" \t", from);
            const std::size_t stop = end == std::wstring::npos ? text.size() : end;
            if (first >= stop)
            {
                return {};
            }
            std::size_t length = stop - first < kMostText ? stop - first : kMostText;
            length -= length < stop - first && IS_HIGH_SURROGATE(text[first + length - 1]) ? 1 : 0;
            return newui::wideToUtf8(text.substr(first, length)) + (length < stop - first ? "..." : "");
        }

        // One question about one profile.
        class Report
        {
        public:
            Report(ReportedProfile& reported, const ProfileQuestion& question, const TextNow& textNow, const std::atomic<bool>* cancelled)
                : reported_(reported), profile_(reported.profile()), question_(question), textNow_(textNow), cancelled_(cancelled), versions_(firstVersions(profile_))
            {
                rows_ = question.rows == 0 ? ProfileQuestion::kRows : question.rows > ProfileQuestion::kMostRows ? ProfileQuestion::kMostRows : question.rows;
            }

            std::string text()
            {
                select();
                tree_ = reported_.tree(!question_.system, cancelled_);
                if (tree_ == nullptr)
                {
                    throw Cancelled();
                }
                totals_ = taken(profile::aggregate(profile_, *tree_, selection_, cancelled_));
                std::vector<std::uint32_t> each(profile_.frames.size());
                for (std::size_t i = 0; i < each.size(); ++i)
                {
                    each[i] = static_cast<std::uint32_t>(i);
                }
                byFrame_ = taken(profile::samplesOf(profile_, *tree_, selection_, each, each.size(), cancelled_));
                head();
                if (totals_.samples == 0)
                {
                    return mcp::toJsonText(b_.finish());
                }
                if (question_.function.empty())
                {
                    functions();
                    files();
                    loopsOfProgram();
                }
                else
                {
                    function();
                }
                endNotes();
                return mcp::toJsonText(b_.finish());
            }

        private:
            // A source file as it is now; all versions of it that the program was compiled from are one.
            struct Source
            {
                std::string why;   // not empty: its lines are as they were compiled
                std::wstring text;
                std::vector<std::size_t> starts;
                std::map<std::uint32_t, LineMap> maps;   // by Profile::files
            };
            struct Place
            {
                std::uint32_t file = kNone;   // in Profile::files, the first version
                std::size_t line = 0;         // now, or else
                std::size_t compiled = 0;     // not 0: as it was compiled
                bool operator<(const Place& other) const { return std::tie(file, line, compiled) < std::tie(other.file, other.line, other.compiled); }
            };
            // A function, or all instances of a template.
            struct Group
            {
                std::string name;
                std::vector<std::uint32_t> functions;
            };

            template <typename T>
            static T taken(std::optional<T> value)
            {
                if (!value)
                {
                    throw Cancelled();
                }
                return std::move(*value);
            }

            void select()
            {
                const double length = static_cast<double>(profile::lengthOf(profile_)) / kNsPerSecond;
                const double from = question_.fromSeconds.value_or(0);
                const double to = question_.toSeconds.value_or(length);
                if (!question_.fromSeconds && !question_.toSeconds)
                {
                    return;
                }
                if (!(from >= 0) || !(to > from) || (from > 0 && from >= length))
                {
                    char seconds[32];
                    std::snprintf(seconds, sizeof(seconds), "%.3f", length);
                    throw std::runtime_error(std::string("that time isn't in the profile: it is ") + seconds + " seconds long");
                }
                selection_.fromNs = static_cast<std::uint64_t>(from * kNsPerSecond);
                if (question_.toSeconds && to < length)
                {
                    selection_.toNs = static_cast<std::uint64_t>(to * kNsPerSecond);
                }
            }

            void head()
            {
                const Profile::About& about = profile_.about;
                b_.str("profile", reported_.name()).str("program", about.program).str("recorded", dateText(about.startedAt)).str("preset", about.preset);
                b_.num("seconds", rounded(static_cast<double>(profile::lengthOf(profile_)) / kNsPerSecond, 1000));
                if (question_.fromSeconds || question_.toSeconds)
                {
                    b_.beginObject("selected").num("fromSeconds", question_.fromSeconds.value_or(0));
                    b_.num("toSeconds", question_.toSeconds.value_or(rounded(static_cast<double>(profile::lengthOf(profile_)) / kNsPerSecond, 1000))).end();
                }
                b_.num("samples", static_cast<double>(totals_.samples)).num("msPerSample", rounded(static_cast<double>(profile_.sampleNs) / 1e6, 1000));
                if (!about.note.empty())
                {
                    notes_.push_back(about.note);
                }
                if (totals_.samples < kFewSamples)
                {
                    notes_.push_back("only " + std::to_string(totals_.samples) + " samples: the numbers are rough");
                }
                if (profile_.lostEvents != 0)
                {
                    notes_.push_back("events were lost while recording, so some time is missing");
                }
                if (!question_.system && !tree_->hidesSystem())
                {
                    notes_.push_back("no function has a source file of the project, so system code is shown");
                }
                if (totals_.samples == 0)
                {
                    endNotes();
                }
            }

            void endNotes()
            {
                b_.beginArray("notes");
                for (const std::string& note : notes_)
                {
                    b_.str("", note);
                }
                b_.end();
            }

            double percent(std::size_t samples) const { return rounded(100.0 * static_cast<double>(samples) / static_cast<double>(totals_.samples), 10); }
            void cost(const GroupSamples& samples) { b_.num("self", percent(samples.own)).num("total", percent(samples.total)); }

            void leftOut(const char* key, std::size_t all)
            {
                if (all > rows_)
                {
                    b_.num(key, static_cast<double>(all - rows_));
                }
            }

            const Source& sourceAt(std::uint32_t version)
            {
                const auto [found, added] = sources_.try_emplace(version);
                Source& source = found->second;
                if (!added)
                {
                    return source;
                }
                const std::string& path = profile_.files[version].path;
                SourceText now = profile::isSystemSource(path) ? SourceText{ std::nullopt, "system code" } : textNow_(path);
                if (!now.text)
                {
                    source.why = now.why;
                    return source;
                }
                source.text = std::move(*now.text);
                source.starts.push_back(0);
                for (std::size_t at = source.text.find(L'\n'); at != std::wstring::npos; at = source.text.find(L'\n', at + 1))
                {
                    source.starts.push_back(at + 1);
                }
                for (std::size_t i = 0; i < versions_.size(); ++i)
                {
                    std::wstring compiled;
                    const std::optional<std::string> bytes = versions_[i] == version ? compiledSource(profile_.files[i], reported_.places()) : std::nullopt;
                    if (bytes && git::textOf(*bytes, compiled))
                    {
                        source.maps.emplace(static_cast<std::uint32_t>(i), LineMap(compiled, source.text));
                    }
                }
                if (source.maps.empty())
                {
                    source.why = "changed since the recording, and the text it was compiled from is gone";
                }
                return source;
            }

            Place placeOf(std::uint32_t frame)
            {
                const Profile::Frame& at = profile_.frames[frame];
                if (at.file == kNone || at.line == 0)
                {
                    return {};
                }
                const std::uint32_t version = versions_[at.file];
                const Source& source = sourceAt(version);
                const auto map = source.maps.find(at.file);
                const std::optional<std::size_t> now = map != source.maps.end() ? map->second.now(at.line) : std::nullopt;
                return now ? Place{ version, *now, 0 } : Place{ version, 0, at.line };
            }

            void place(const Place& at, bool withText)
            {
                if (at.file == kNone)
                {
                    return;
                }
                const Source& source = sourceAt(at.file);
                b_.str("file", profile_.files[at.file].path);
                if (at.compiled != 0)
                {
                    b_.num("compiledLine", static_cast<double>(at.compiled)).str("lineNow", source.why.empty() ? "changed since the recording" : "not known: " + source.why);
                }
                else
                {
                    b_.num("line", static_cast<double>(at.line));
                    if (withText)
                    {
                        b_.str("text", lineText(source.text, source.starts, at.line));
                    }
                }
            }

            // The line with most own samples of those of a function.
            Place hottest(const std::vector<std::uint32_t>& frames)
            {
                std::uint32_t most = kNone;
                for (const std::uint32_t frame : frames)
                {
                    if (profile_.frames[frame].line != 0 && (most == kNone || std::tie(byFrame_[most].own, byFrame_[most].total) < std::tie(byFrame_[frame].own, byFrame_[frame].total)))
                    {
                        most = frame;
                    }
                }
                return most == kNone || byFrame_[most].total == 0 ? Place() : placeOf(most);
            }

            std::vector<Group> groups() const
            {
                std::vector<Group> made;
                std::map<std::pair<std::uint32_t, std::string>, std::size_t> templates;   // module and name
                for (std::size_t i = 0; i < profile_.functions.size(); ++i)
                {
                    const Profile::Function& function = profile_.functions[i];
                    const std::string name = withoutArguments(function.name);
                    std::size_t at = made.size();
                    if (name != function.name)
                    {
                        at = templates.try_emplace({ function.module, name }, at).first->second;
                    }
                    if (at == made.size())
                    {
                        made.push_back({ nameOf(profile_, static_cast<std::uint32_t>(i)), {} });
                    }
                    else
                    {
                        made[at].name = name;
                    }
                    made[at].functions.push_back(static_cast<std::uint32_t>(i));
                }
                return made;
            }

            std::vector<GroupSamples> samplesBy(const std::vector<Group>& groups, std::vector<std::vector<std::uint32_t>>* frames)
            {
                std::vector<std::uint32_t> groupOf(profile_.functions.size(), kNone);
                for (std::size_t i = 0; i < groups.size(); ++i)
                {
                    for (const std::uint32_t function : groups[i].functions)
                    {
                        groupOf[function] = static_cast<std::uint32_t>(i);
                    }
                }
                std::vector<std::uint32_t> ofFrame(profile_.frames.size());
                if (frames != nullptr)
                {
                    frames->resize(groups.size());
                }
                for (std::size_t i = 0; i < ofFrame.size(); ++i)
                {
                    ofFrame[i] = groupOf[profile_.frames[i].function];
                    if (frames != nullptr && ofFrame[i] != kNone)
                    {
                        (*frames)[ofFrame[i]].push_back(static_cast<std::uint32_t>(i));
                    }
                }
                return taken(profile::samplesOf(profile_, *tree_, selection_, ofFrame, groups.size(), cancelled_));
            }

            // The indexes of those with samples, by own, then total.
            static std::vector<std::size_t> ordered(const std::vector<GroupSamples>& samples)
            {
                std::vector<std::size_t> order;
                for (std::size_t i = 0; i < samples.size(); ++i)
                {
                    if (samples[i].total != 0)
                    {
                        order.push_back(i);
                    }
                }
                std::stable_sort(order.begin(), order.end(), [&samples](std::size_t a, std::size_t b) {
                    return std::tie(samples[b].own, samples[b].total) < std::tie(samples[a].own, samples[a].total);
                });
                return order;
            }

            void functions()
            {
                const std::vector<Group> all = groups();
                std::vector<std::vector<std::uint32_t>> frames;
                const std::vector<GroupSamples> samples = samplesBy(all, &frames);
                const std::vector<std::size_t> order = ordered(samples);
                b_.beginArray("functions");
                for (std::size_t i = 0; i < order.size() && i < rows_; ++i)
                {
                    const Group& group = all[order[i]];
                    b_.beginObject().str("name", group.name);
                    if (group.functions.size() > 1)
                    {
                        b_.num("instances", static_cast<double>(group.functions.size()));
                    }
                    cost(samples[order[i]]);
                    place(hottest(frames[order[i]]), false);
                    b_.end();
                }
                b_.end();
                leftOut("functionsLeftOut", order.size());
                for (const profile::FunctionRow& row : totals_.functions)
                {
                    if (row.function == kNone)
                    {
                        b_.num("systemCodeWithoutACallerOfYours", percent(row.total));
                    }
                }
            }

            void files()
            {
                costs_ = taken(fileCosts(profile_, *tree_, selection_, totals_.samples, cancelled_));
                const std::vector<std::size_t> order = ordered(costs_.files);
                b_.beginArray("files");
                for (std::size_t i = 0; i < order.size() && i < rows_; ++i)
                {
                    b_.beginObject().str("file", profile_.files[order[i]].path);
                    cost(costs_.files[order[i]]);
                    b_.end();
                }
                b_.end();
                leftOut("filesLeftOut", order.size());
            }

            struct Loop
            {
                std::uint32_t file = kNone;
                HotLoop loop;
                std::string function;
            };

            // The loops of a file that count; with `only`, those around a line of one of these functions.
            void addLoops(std::uint32_t version, const std::vector<std::uint32_t>* only, std::vector<Loop>& loops)
            {
                const Source& source = sourceAt(version);
                if (source.maps.empty())
                {
                    return;
                }
                std::set<std::size_t> lines;
                std::map<std::size_t, std::map<std::uint32_t, std::size_t>> functions;   // by line, with the samples of each
                for (std::size_t i = 0; i < profile_.frames.size(); ++i)
                {
                    const Profile::Frame& frame = profile_.frames[i];
                    const auto map = frame.line == 0 || byFrame_[i].total == 0 ? source.maps.end() : source.maps.find(frame.file);
                    const std::optional<std::size_t> line = map != source.maps.end() ? map->second.now(frame.line) : std::nullopt;
                    if (line && (only == nullptr || std::find(only->begin(), only->end(), frame.function) != only->end()))
                    {
                        lines.insert(*line);
                        functions[*line][frame.function] += byFrame_[i].total;
                    }
                }
                if (lines.empty())
                {
                    return;
                }
                const SourceCost cost = taken(costOf(profile_, *tree_, selection_, source.maps, lex::cpp::loopsIn(source.text), cancelled_));
                for (HotLoop& loop : hotLoops(cost, { lines.begin(), lines.end() }, source.text, totals_.samples))
                {
                    std::map<std::uint32_t, std::size_t> inLoop;
                    for (auto line = functions.lower_bound(loop.line); line != functions.end() && line->first <= loop.endLine; ++line)
                    {
                        for (const auto& [function, samples] : line->second)
                        {
                            inLoop[function] += samples;
                        }
                    }
                    const auto most = std::max_element(inLoop.begin(), inLoop.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
                    loop.text = lineText(source.text, source.starts, loop.line);
                    loops.push_back({ version, std::move(loop), most == inLoop.end() ? std::string() : withoutArguments(nameOf(profile_, most->first)) });
                }
            }

            void write(std::vector<Loop> loops)
            {
                // Own time first: a program's main loop has nearly all of the total. Of loops in each other, the inner one.
                std::stable_sort(loops.begin(), loops.end(), [](const Loop& a, const Loop& b) {
                    const std::size_t linesOfA = a.loop.endLine - a.loop.line;
                    const std::size_t linesOfB = b.loop.endLine - b.loop.line;
                    return std::tie(b.loop.own, b.loop.samples, linesOfA) < std::tie(a.loop.own, a.loop.samples, linesOfB);
                });
                b_.beginArray("loops");
                for (std::size_t i = 0; i < loops.size() && i < rows_; ++i)
                {
                    b_.beginObject().str("file", profile_.files[loops[i].file].path).num("line", static_cast<double>(loops[i].loop.line));
                    b_.num("endLine", static_cast<double>(loops[i].loop.endLine));
                    cost({ loops[i].loop.own, loops[i].loop.samples });
                    b_.str("function", loops[i].function).str("text", loops[i].loop.text).end();
                }
                b_.end();
                leftOut("loopsLeftOut", loops.size());
            }

            void loopsOfProgram()
            {
                std::set<std::uint32_t> wanted;
                std::vector<std::size_t> order = ordered(costs_.files);
                const auto take = [&]() {
                    std::size_t left = kFilesForLoops;
                    for (std::size_t i = 0; i < order.size() && left != 0; ++i)
                    {
                        if (!profile::isSystemSource(profile_.files[order[i]].path))
                        {
                            wanted.insert(static_cast<std::uint32_t>(order[i]));
                            --left;
                        }
                    }
                };
                take();
                std::stable_sort(order.begin(), order.end(), [this](std::size_t a, std::size_t b) { return costs_.files[b].total < costs_.files[a].total; });
                take();
                std::vector<Loop> loops;
                for (const std::uint32_t file : wanted)
                {
                    addLoops(file, nullptr, loops);
                    const Source& source = sourceAt(file);
                    if (!source.why.empty() && costs_.files[file].own * 100 >= totals_.samples)
                    {
                        notes_.push_back("no loops or lines now of " + profile_.files[file].path + ": " + source.why);
                    }
                }
                write(std::move(loops));
            }

            // The function that was asked for. Exactly that name, all instances of that template, or the end of one name or part of one.
            Group wanted() const
            {
                const std::string& name = question_.function;
                const std::vector<Group> all = groups();
                Group found;
                const auto add = [&found](const Group& group, std::uint32_t function) {
                    found.name = group.name;
                    found.functions.push_back(function);
                };
                for (const Group& group : all)
                {
                    for (const std::uint32_t function : group.functions)
                    {
                        const Profile::Function& one = profile_.functions[function];
                        if (!one.name.empty() && (one.name == name || std::find(one.twins.begin(), one.twins.end(), name) != one.twins.end()))
                        {
                            add(group, function);
                            found.name = one.name;
                        }
                    }
                }
                const auto pick = [&](const auto& fits) {
                    std::vector<const Group*> fitting;
                    for (const Group& group : all)
                    {
                        if (!profile_.functions[group.functions.front()].name.empty() && fits(group.name))
                        {
                            fitting.push_back(&group);
                        }
                    }
                    return fitting;
                };
                const std::string plain = lowered(withoutArguments(name));
                const auto bare = [](const std::string& text) {   // "a::sum<...>" as "a::sum"
                    constexpr const char* kArguments = "<...>";
                    const std::size_t at = text.size() < 5 ? std::string::npos : text.rfind(kArguments);
                    return at != std::string::npos && at + 5 == text.size() ? text.substr(0, at) : text;
                };
                const auto endsWith = [&](const std::string& other) {
                    const std::string whole = lowered(bare(withoutArguments(other)));
                    const std::string end = bare(plain);
                    return whole == end || (whole.size() > end.size() + 2 && whole.compare(whole.size() - end.size() - 2, std::string::npos, "::" + end) == 0);
                };
                std::vector<const Group*> fitting;
                if (found.functions.empty())
                {
                    fitting = pick([&](const std::string& other) { return other == name; });   // "sum<...>"
                }
                if (found.functions.empty() && fitting.empty())
                {
                    fitting = pick(endsWith);
                }
                if (found.functions.empty() && fitting.empty())
                {
                    fitting = pick([&](const std::string& other) { return lowered(other).find(plain) != std::string::npos; });
                }
                if (found.functions.empty() && fitting.size() == 1)
                {
                    found = *fitting.front();
                }
                if (!found.functions.empty())
                {
                    return found;
                }
                if (fitting.empty())
                {
                    throw std::runtime_error("the profile has no function called " + name);
                }
                std::string names;
                for (std::size_t i = 0; i < fitting.size() && i < kMostNames; ++i)
                {
                    names += (i == 0 ? "" : ", ") + fitting[i]->name;
                }
                throw std::runtime_error(std::to_string(fitting.size()) + " functions fit " + name + ", give the whole name: " + names + (fitting.size() > kMostNames ? ", ..." : ""));
            }

            void relations(const char* key, const char* left, const std::vector<profile::Relation>& all)
            {
                b_.beginArray(key);
                for (std::size_t i = 0; i < all.size() && i < rows_; ++i)
                {
                    b_.beginObject().str("name", nameOf(profile_, all[i].function)).num("total", percent(all[i].samples)).end();
                }
                b_.end();
                leftOut(left, all.size());
            }

            void function()
            {
                const Group group = wanted();
                std::vector<std::vector<std::uint32_t>> frames;
                const GroupSamples samples = samplesBy({ group }, &frames).front();
                b_.str("function", group.name);
                if (group.functions.size() > 1)
                {
                    b_.num("instances", static_cast<double>(group.functions.size()));
                }
                cost(samples);
                std::set<std::string> twins;
                for (const std::uint32_t one : group.functions)
                {
                    twins.insert(profile_.functions[one].twins.begin(), profile_.functions[one].twins.end());
                }
                if (!twins.empty())
                {
                    b_.beginArray("sameCodeAs");   // merged by the linker
                    std::size_t left = kMostNames;
                    for (auto twin = twins.begin(); twin != twins.end() && left != 0; ++twin, --left)
                    {
                        b_.str("", *twin);
                    }
                    b_.end();
                }
                relations("callers", "callersLeftOut", profile::callersOf(*tree_, totals_, group.functions));
                relations("calls", "callsLeftOut", profile::calleesOf(*tree_, totals_, group.functions));

                // Its lines: those of the same place now are one.
                std::map<Place, std::uint32_t> places;
                std::vector<std::uint32_t> groupOf(profile_.frames.size(), kNone);
                std::set<std::uint32_t> files;
                for (const std::uint32_t frame : frames.front())
                {
                    if (byFrame_[frame].total == 0)
                    {
                        continue;
                    }
                    if (const Place at = placeOf(frame); at.file != kNone)
                    {
                        groupOf[frame] = places.try_emplace(at, static_cast<std::uint32_t>(places.size())).first->second;
                        files.insert(at.file);
                    }
                }
                std::vector<Place> byId(places.size());
                for (const auto& [at, id] : places)
                {
                    byId[id] = at;
                }
                const std::vector<GroupSamples> ofLine = taken(profile::samplesOf(profile_, *tree_, selection_, groupOf, places.size(), cancelled_));
                const std::vector<std::size_t> order = ordered(ofLine);
                b_.beginArray("lines");
                for (std::size_t i = 0; i < order.size() && i < rows_; ++i)
                {
                    b_.beginObject();
                    place(byId[order[i]], true);
                    cost(ofLine[order[i]]);
                    b_.end();
                }
                b_.end();
                leftOut("linesLeftOut", order.size());
                std::vector<Loop> loops;
                for (const std::uint32_t file : files)
                {
                    addLoops(file, &group.functions, loops);
                }
                write(std::move(loops));
            }

            ReportedProfile& reported_;
            const Profile& profile_;
            const ProfileQuestion& question_;
            const TextNow& textNow_;
            const std::atomic<bool>* cancelled_;
            std::vector<std::uint32_t> versions_;
            std::size_t rows_ = 0;
            profile::Selection selection_;
            const profile::CallTree* tree_ = nullptr;
            profile::Totals totals_;
            std::vector<GroupSamples> byFrame_;
            FileCosts costs_;
            std::map<std::uint32_t, Source> sources_;   // by the first version
            std::vector<std::string> notes_;
            mcp::ResultBuilder b_;
        };
    }

    const profile::CallTree* ReportedProfile::tree(bool hideSystem, const std::atomic<bool>* cancelled)
    {
        std::unique_ptr<const profile::CallTree>& tree = trees_[hideSystem];
        if (tree == nullptr)
        {
            profile::CallTree::Options options;
            options.hideSystem = hideSystem;
            options.inlined = true;
            auto made = std::make_unique<const profile::CallTree>(*profile_, options, cancelled);
            if (cancelled != nullptr && *cancelled)
            {
                return nullptr;
            }
            tree = std::move(made);
        }
        return tree.get();
    }

    std::string profileReport(ReportedProfile& reported, const ProfileQuestion& question, const TextNow& textNow, const std::atomic<bool>* cancelled)
    {
        try
        {
            return Report(reported, question, textNow, cancelled).text();
        }
        catch (const Cancelled&)
        {
            return mcp::toJsonText(mcp::errorResult("the question was given up"));
        }
        catch (const std::exception& e)
        {
            return mcp::toJsonText(mcp::errorResult(e.what()));
        }
    }

    ProfileSummary summaryOf(const std::string& name, const Profile& profile)
    {
        return { name, {}, profile.about, profile.samples.size(), rounded(static_cast<double>(profile::lengthOf(profile)) / kNsPerSecond, 1000) };
    }

    void addRecording(mcp::ResultBuilder& b, const scripting::ProfileRecording& recording)
    {
        b.str("state", recording.state);
        for (const auto& [key, value] : { std::pair("program", &recording.program), std::pair("profile", &recording.profile), std::pair("error", &recording.error) })
        {
            if (!value->empty())
            {
                b.str(key, *value);
            }
        }
    }

    std::string profileListText(const std::vector<ProfileSummary>& profiles, const scripting::ProfileRecording& recording)
    {
        mcp::ResultBuilder b;
        b.beginArray("profiles");
        for (const ProfileSummary& one : profiles)
        {
            b.beginObject().str("name", one.name);
            if (!one.error.empty())
            {
                b.str("error", one.error).end();
                continue;
            }
            b.str("program", one.about.program).str("recorded", dateText(one.about.startedAt)).num("seconds", one.seconds);
            b.num("samples", static_cast<double>(one.samples)).str("preset", one.about.preset).str("commit", one.about.commit);
            if (!one.about.note.empty())
            {
                b.str("note", one.about.note);
            }
            b.end();
        }
        b.end();
        if (!recording.state.empty())
        {
            b.beginObject("recording");
            addRecording(b, recording);
            b.end();
        }
        return mcp::toJsonText(b.finish());
    }
}
