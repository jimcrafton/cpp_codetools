#pragma once

#include "../WorkerThread.h"
#include "ProfileCode.h"

#include <profile/aggregate.h>

#include <newui/models.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace codetools
{
    // What one selection comes to. Worked out on another thread, then only read.
    struct ProfileNumbers
    {
        std::shared_ptr<const profile::CallTree> tree;
        profile::Totals totals;
        // What each node of the tree called, most samples first and without those that have none; at tree->nodes().size(): the outermost functions.
        std::vector<std::vector<std::uint32_t>> calls;
        FileCosts files;
    };

    // A place in the source, as the profile names it.
    struct ProfilePlace
    {
        std::uint32_t file = profile::Profile::kNone;   // in Profile::files
        std::uint32_t line = 0;
        bool known() const { return file != profile::Profile::kNone; }
    };

    // A row of the functions: one function, or all instances of a template (`function` and the place are then the hottest one's).
    struct ProfileFunctionRow : profile::FunctionRow
    {
        std::size_t instances = 0;   // not 0: all instances, so many of them
        std::uint32_t group = profile::Profile::kNone;   // the template, for setOpen(); kNone: a function on its own
        bool open = false;           // its instances follow
    };

    // What a Profile tab shows: a .ctprofile, the part of it that is looked at, and the function that is picked. Reading and counting are
    // done on a thread of its own; a newer question ends the one before. onChanged: any of these. UI thread only.
    // Base: newui::Model. Owner: ProfileView (createOwned).
    class ProfileModel : public newui::Model
    {
    public:
        enum class State { Empty, Loading, Ready, Failed };
        enum class Sort { Own, Total, Name, Place };
        static constexpr std::size_t kFewSamples = 10;   // fewer say little

        // `background` false: everything is done before the call returns, without a run loop (tests).
        explicit ProfileModel(bool background = true) : background_(background) {}

        void load(const std::filesystem::path& file);
        State state() const { return state_; }
        const std::string& error() const { return error_; }   // of Failed, for the user
        bool counting() const { return counting_; }           // the numbers are still those of the selection before
        // Both null until the first numbers are there; after that they are of the same profile.
        const std::shared_ptr<const profile::Profile>& shown() const { return profile_; }
        const std::shared_ptr<const ProfileNumbers>& numbers() const { return numbers_; }
        std::size_t numbersId() const { return numbersId_; }   // another one for each numbers()

        void setHideSystem(bool hide);
        bool hideSystem() const { return hideSystem_; }
        void setSelection(profile::Selection selection);
        const profile::Selection& selection() const { return selection_; }
        bool timeSelected() const;
        void selectTime(std::uint64_t fromNs, std::uint64_t toNs);   // toNs not included
        void selectAllTime();
        // Each thread's samples in equal parts of the whole time, busiest first; whatever is selected. At most kLaneParts, and long enough
        // for a few samples each: else a short recording has gaps between them.
        static constexpr std::size_t kLaneParts = 1000;
        static constexpr std::size_t kSamplesInPart = 4;
        const std::vector<profile::Lane>& lanes() const { return lanes_; }

        // The functions, sorted, that have the search text in their name, module or file. Instances of one template are one row, which
        // opens to show each.
        const std::vector<ProfileFunctionRow>& rows() const { return rows_; }
        void setOpen(std::uint32_t group, bool open);
        const std::string& templateName(std::uint32_t group) const { return instances_->all.at(group).name; }   // "Box<...>::get"
        // Which functions are of one template: found later than the profile, and again when the code changes. Ignored for another profile.
        void setDeclarations(const std::shared_ptr<const profile::Profile>& of, const ProfileDeclarations& declarations);
        std::size_t rowsId() const { return rowsId_; }
        void setSearch(const std::string& text);
        bool found(std::uint32_t function) const;   // by the search text and setFile(); everything is without them
        // Only the functions with code in that file are found; nullopt: those of all files.
        void setFile(const std::optional<MapFile>& file);
        const std::optional<MapFile>& file() const { return file_; }
        // The same column again turns the order around.
        void sortBy(Sort column);
        Sort sort() const { return sort_; }
        bool descending() const { return descending_; }

        // The picked function; Profile::kNone is hidden system code, as in FunctionRow.
        // `all`: it stands for all instances of its template; the callers and callees are its own all the same.
        void pick(std::uint32_t function, bool all = false);
        std::optional<std::uint32_t> picked() const { return picked_; }
        bool pickedAll() const { return pickedAll_; }
        bool sameTemplate(std::uint32_t a, std::uint32_t b) const;
        // The hot loops of the picked function, once they are known. Dropped with the next numbers or function.
        void setLoops(std::vector<HotLoop> loops);
        const std::vector<HotLoop>& loops() const { return loops_; }
        const std::vector<profile::Relation>& callers() const { return callers_; }
        const std::vector<profile::Relation>& callees() const { return callees_; }

        // The files of the code map, found while it is shown; null until then. Ignored for another profile.
        void setMapShown(bool shown) { mapShown_ = shown; }
        bool mapShown() const { return mapShown_; }
        void setMapFiles(const std::shared_ptr<const profile::Profile>& of, std::vector<MapFile> files);
        const std::shared_ptr<const std::vector<MapFile>>& mapFiles() const { return mapFiles_; }
        std::uint32_t hottestLineOf(std::uint32_t file) const;   // MapFile::file; 0: it has no samples

        const profile::FunctionRow* rowOf(std::uint32_t function) const;   // whatever is searched for; null without samples
        std::string nameOf(std::uint32_t function) const;
        // The linker made functions with the same code one, so the name may be another's: "or one of 5 others with the same code".
        std::string twinsText(std::uint32_t function) const;
        std::string moduleOf(std::uint32_t function) const;
        // Modules have a color each while there are some: those with source of yours first, then by their time in all of the recording, so
        // that a selection changes no color. kColors: one of the others.
        static constexpr std::size_t kColors = 3;
        std::size_t colorOf(std::uint32_t function) const;
        // The modules of the functions that have samples, by color; kColors is "other modules".
        struct Colored
        {
            std::size_t color = 0;
            std::string module;
        };
        std::vector<Colored> legend() const;
        // Its hottest line, or the first one that is known.
        ProfilePlace placeOf(std::uint32_t function) const;
        std::string placeText(std::uint32_t function) const;   // "main.cpp:12"
        std::string shareText(std::size_t samples) const;      // of the selection: "14.6%"

        std::string summary() const;   // "tiny.exe, built with ninja-profile, 12.4 s, ..."
        std::string note() const;      // what to be careful about; may be empty

    protected:
        void beforeDestruction() override;

    private:
        struct Answer
        {
            std::shared_ptr<const profile::Profile> profile;
            std::shared_ptr<const ProfileNumbers> numbers;   // null: cancelled
            std::vector<profile::Lane> lanes;                // of a profile that was read
            bool hidden = false;                             // system code, in the numbers
            std::shared_ptr<const ProfileInstances> instances;   // what `ofInstances` is by
            std::vector<profile::GroupSamples> ofInstances;
            std::string error;
        };

        void run(std::filesystem::path file, bool onlyInstances = false);   // reads it first unless it is empty
        void accept(const Answer& answer);
        void colorModules();
        void fillRows();
        void relate();

        bool background_;
        State state_ = State::Empty;
        std::string error_;
        bool counting_ = false;
        bool hideSystem_ = true;
        profile::Selection selection_;
        std::shared_ptr<const profile::Profile> profile_;
        std::shared_ptr<const ProfileNumbers> numbers_;
        bool treeHides_ = false;             // how numbers_ were made
        std::vector<ProfilePlace> places_;   // the first known one of each function
        std::size_t numbersId_ = 0;
        std::vector<std::size_t> rowIds_;    // of each function in totals.functions; kNone's last
        std::vector<profile::Lane> lanes_;
        std::vector<std::size_t> colors_;    // of each module
        std::string search_;                 // lower case
        std::vector<bool> found_;            // as rowIds_
        std::optional<MapFile> file_;
        std::vector<bool> inFile_;           // by Profile::functions; while there is a file_
        bool mapShown_ = false;
        std::shared_ptr<const std::vector<MapFile>> mapFiles_;
        Sort sort_ = Sort::Own;
        bool descending_ = true;
        std::vector<ProfileFunctionRow> rows_;
        std::shared_ptr<const ProfileInstances> wanted_;      // for the next numbers
        std::shared_ptr<const ProfileInstances> instances_;   // of rows_; null: none known
        std::vector<profile::GroupSamples> ofInstances_;
        std::set<std::string> open_;                          // ProfileInstances::Template::key
        std::size_t rowsId_ = 0;
        std::optional<std::uint32_t> picked_;
        bool pickedAll_ = false;
        std::vector<HotLoop> loops_;
        std::vector<profile::Relation> callers_;
        std::vector<profile::Relation> callees_;
        std::filesystem::path loading_;      // what the running question reads; empty when it only counts
        std::shared_ptr<std::atomic<bool>> cancel_;   // the running question's
        WorkerThread worker_;
    };

    // The call tree, for a TreeView. A path's steps are places in ProfileNumbers::calls. Base: newui::TreeModel. Owner: the tree view.
    class ProfileTreeModel : public newui::TreeModel
    {
    public:
        explicit ProfileTreeModel(const ProfileModel& model) : model_(model) {}   // which outlives it

        void refresh() { onChanged(*this); }
        std::uint32_t nodeAt(const std::vector<std::size_t>& path) const;   // Profile::kNone when there is none
        std::size_t samplesAt(const std::vector<std::size_t>& path) const;  // with everything below
        // From the hottest outermost function on, as long as one call has at least half of the time.
        std::vector<std::size_t> hottestPath() const;

        std::size_t childCount(const std::vector<std::size_t>& path) const override;
        std::any value(const std::any& key = std::any()) override;   // "25.3%  name  (817)"

    private:
        const std::vector<std::uint32_t>* callsAt(const std::vector<std::size_t>& path) const;

        const ProfileModel& model_;
    };
}
