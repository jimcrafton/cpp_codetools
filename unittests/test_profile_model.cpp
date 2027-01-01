// What the Profile tab shows: ProfileModel over a small profile, and its call tree.

#include "../ide/profile/ProfileModel.h"
#include "../ide/profile/ProfileSource.h"

#include <newui/runloop.h>

#include <gtest/gtest.h>

#include "../3rdparty/newui/unittests/testowner.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using codetools::ProfileModel;
using codetools::ProfileTreeModel;
using profile::Profile;

namespace {

class ProfileFileTest : public ::testing::Test {
protected:
    void SetUp() override {
        folder_ = std::filesystem::temp_directory_path() / ("profile_model_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
        std::filesystem::create_directories(folder_);
        file_ = folder_ / "tiny.ctprofile";
        // 0 main, 1 work, 2 paint: ours. 3 start, 4 copy: the system's.
        profile_.about = {"tiny.exe", 42, 0, "ninja-profile", "", "", "this build isn't optimized"};
        profile_.sampleNs = 1000000;
        profile_.withoutStack = 1200;
        profile_.modules = {"tiny.exe", "ntdll.dll"};
        profile_.files = {{"C:\\code\\main.cpp", {}}, {"C:\\code\\Paint.cpp", {}}};
        profile_.functions = {{0, "main", {}}, {0, "work", {}}, {0, "Canvas::paint", {"Canvas::draw"}}, {1, "start", {}}, {1, "copy", {}}};
        profile_.frames = {{0, 0, 10, false}, {1, 0, 20, false}, {2, 1, 30, false}, {3, Profile::kNone, 0, false}, {4, Profile::kNone, 0, false}, {1, 0, 25, false}};
        profile_.nodes = {{Profile::kNone, 3}, {0, 0}, {1, 1}, {2, 4}, {1, 2}, {1, 5}};
        // start > main > work > copy: 6, work alone: 2 at line 25, paint: 2.
        std::uint64_t time = 0;
        for (const std::uint32_t node : {3u, 3u, 3u, 3u, 3u, 3u, 5u, 5u, 4u, 4u}) {
            profile_.samples.push_back({time, node == 4u ? 2u : 1u, node});
            time += 1000000;
        }
        saveProfile(profile_, file_);
    }
    void TearDown() override {
        std::error_code ignored;
        std::filesystem::remove_all(folder_, ignored);
    }
    std::vector<std::string> names(const ProfileModel& model) {
        std::vector<std::string> found;
        for (const profile::FunctionRow& row : model.rows()) {
            found.push_back(model.nameOf(row.function));
        }
        return found;
    }

    Profile profile_;
    std::filesystem::path folder_;
    std::filesystem::path file_;
    TestOwner owner_;
};

using Names = std::vector<std::string>;

} // namespace

TEST_F(ProfileFileTest, ShowsTheFunctionsSortedAndSearched) {
    ProfileModel* model = owner_.make<ProfileModel>(false);
    std::size_t changes = 0;
    model->onChanged.add([&](newui::Model&) {
        ++changes;
        return newui::SyncReturn::Ignored;
    });
    model->load(file_);
    ASSERT_EQ(model->state(), ProfileModel::State::Ready) << model->error();
    EXPECT_EQ(changes, 1u);
    EXPECT_EQ(names(*model), (Names{"work", "Canvas::paint", "main"})) << "system code is hidden at first";
    EXPECT_EQ(model->shareText(model->rows()[0].own), "80.0%");
    EXPECT_EQ(model->picked(), 1u) << "the hottest";
    EXPECT_EQ(model->placeText(1), "main.cpp:20") << "copy's time is at the line that called it";
    EXPECT_EQ(model->placeText(0), "main.cpp:10") << "no time of its own, but a line all the same";
    EXPECT_EQ(model->summary(), "tiny.exe, built with ninja-profile, 9 ms, 10 samples (10 ms of CPU time)");
    EXPECT_EQ(model->note(), "this build isn't optimized; 1,200 samples without a stack are left out");

    EXPECT_EQ(model->twinsText(1), "");
    EXPECT_EQ(model->twinsText(2), "or one of 1 others with the same code");

    model->sortBy(ProfileModel::Sort::Total);
    EXPECT_EQ(names(*model), (Names{"main", "work", "Canvas::paint"}));
    model->sortBy(ProfileModel::Sort::Total);
    EXPECT_EQ(names(*model), (Names{"Canvas::paint", "work", "main"})) << "turned around";
    model->sortBy(ProfileModel::Sort::Name);
    EXPECT_EQ(names(*model), (Names{"Canvas::paint", "main", "work"}));
    model->sortBy(ProfileModel::Sort::Place);
    EXPECT_EQ(names(*model), (Names{"main", "work", "Canvas::paint"}));

    model->setSearch("PAINT");
    EXPECT_EQ(names(*model), Names{"Canvas::paint"});
    model->setSearch("main.cpp");
    EXPECT_EQ(names(*model), (Names{"main", "work"}));
    EXPECT_EQ(model->picked(), 1u);
    model->setSearch("nothing");
    EXPECT_TRUE(model->rows().empty());
    EXPECT_NE(model->rowOf(1), nullptr) << "the details stay";
}

TEST_F(ProfileFileTest, EveryPartFollowsTheSelection) {
    ProfileModel* model = owner_.make<ProfileModel>(false);
    model->load(file_);
    ProfileTreeModel* tree = owner_.make<ProfileTreeModel>(*model);
    EXPECT_EQ(tree->childCount({}), 1u);
    EXPECT_EQ(std::any_cast<std::string>(tree->value(std::vector<std::size_t>{0})), "100.0%  main  (10)");
    EXPECT_EQ(std::any_cast<std::string>(tree->value(std::vector<std::size_t>{0, 1})), "20.0%  Canvas::paint  (2)");
    EXPECT_FALSE(tree->value(std::vector<std::size_t>{0, 2}).has_value());
    EXPECT_EQ(tree->childCount({5, 5}), 0u);
    EXPECT_EQ(tree->hottestPath(), (std::vector<std::size_t>{0, 0})) << "main > work";
    ASSERT_EQ(model->callers().size(), 1u);
    EXPECT_EQ(model->callers()[0].function, 0u);

    model->pick(0);
    EXPECT_EQ(model->callees().size(), 2u);
    model->setHideSystem(false);
    EXPECT_EQ(model->picked(), 0u) << "stays";
    ASSERT_EQ(model->callers().size(), 1u);
    EXPECT_EQ(model->nameOf(model->callers()[0].function), "start");
    EXPECT_EQ(names(*model).front(), "copy");
    EXPECT_EQ(tree->hottestPath().size(), 4u);
    model->pick(4);
    model->setHideSystem(true);
    EXPECT_EQ(model->picked(), 1u) << "copy is hidden now: the hottest instead";

    profile::Selection selection;
    selection.threads = {2};
    model->setSelection(selection);
    EXPECT_EQ(names(*model), (Names{"Canvas::paint", "main"}));
    EXPECT_EQ(model->shareText(model->rows()[0].own), "100.0%");
    EXPECT_NE(model->summary().find("2 of 10 samples"), std::string::npos) << model->summary();
    EXPECT_EQ(tree->childCount({0}), 1u);
    selection.toNs = 0;
    model->setSelection(selection);
    EXPECT_TRUE(model->rows().empty());
    EXPECT_FALSE(model->picked());
    EXPECT_TRUE(tree->hottestPath().empty());
}

TEST_F(ProfileFileTest, APartOfTheTimeAndTheColorsOfTheModules) {
    ProfileModel* model = owner_.make<ProfileModel>(false);
    model->load(file_);
    ASSERT_EQ(model->lanes().size(), 2u);
    EXPECT_EQ(model->lanes()[0].samples, 8u) << "the busiest first";
    EXPECT_EQ(model->lanes()[0].counts.size(), 3u) << "4 samples each, not 1000 parts";
    EXPECT_EQ(model->colorOf(0), 0u) << "yours first, though ntdll.dll has more samples";
    EXPECT_EQ(model->colorOf(4), 1u);
    EXPECT_EQ(model->colorOf(Profile::kNone), ProfileModel::kColors);
    ASSERT_EQ(model->legend().size(), 1u) << "system code is hidden";
    EXPECT_EQ(model->legend()[0].module, "tiny.exe");
    model->setHideSystem(false);
    ASSERT_EQ(model->legend().size(), 2u);
    EXPECT_EQ(model->legend()[1].module, "ntdll.dll");
    model->setHideSystem(true);

    EXPECT_FALSE(model->timeSelected());
    model->selectTime(6000000, 8000000);   // the samples at 6 and 7 ms
    EXPECT_TRUE(model->timeSelected());
    EXPECT_EQ(model->numbers()->totals.samples, 2u);
    EXPECT_EQ(model->placeText(1), "main.cpp:25");
    EXPECT_EQ(model->lanes()[0].samples, 8u) << "the lanes show all of the time";
    model->selectAllTime();
    EXPECT_FALSE(model->timeSelected());
    EXPECT_EQ(model->numbers()->totals.samples, 10u);

    EXPECT_TRUE(model->found(2));
    model->setSearch("work");
    EXPECT_FALSE(model->found(2));
    EXPECT_TRUE(model->found(1));
}

TEST_F(ProfileFileTest, InstancesOfATemplateAreOneRowThatOpens) {
    profile_.functions[1].name = "work<int>";
    profile_.functions[2].name = "work<float>";
    saveProfile(profile_, file_);
    ProfileModel* model = owner_.make<ProfileModel>(false);
    model->load(file_);
    const std::size_t numbers = model->numbersId();
    codetools::ProfileDeclarations declarations;
    declarations.all = {{"usr:work", "work", {1, 2}}};
    declarations.ofFunction = {Profile::kNone, 0, 0, Profile::kNone, Profile::kNone};
    model->setDeclarations(std::make_shared<const Profile>(), declarations);
    EXPECT_EQ(model->rows().size(), 3u) << "of another profile";
    model->setDeclarations(model->shown(), declarations);
    EXPECT_EQ(model->numbersId(), numbers) << "the numbers are the same: the tree stays as the user opened it";
    ASSERT_EQ(names(*model), (Names{"work<int>", "main"}));
    const codetools::ProfileFunctionRow all = model->rows()[0];
    EXPECT_EQ(all.instances, 2u);
    EXPECT_EQ(all.own, 10u);
    EXPECT_EQ(all.total, 10u);
    EXPECT_EQ(model->templateName(all.group), "work<...>");
    EXPECT_TRUE(model->sameTemplate(1, 2));
    EXPECT_FALSE(model->sameTemplate(0, 0));

    model->setOpen(all.group, true);
    ASSERT_EQ(names(*model), (Names{"work<int>", "work<int>", "work<float>", "main"}));
    EXPECT_TRUE(model->rows()[0].open);
    EXPECT_EQ(model->rows()[1].instances, 0u);
    EXPECT_EQ(model->rows()[1].own, 8u);
    model->sortBy(ProfileModel::Sort::Name);
    EXPECT_EQ(names(*model), (Names{"main", "work<int>", "work<float>", "work<int>"})) << "the row for all is before its instances, sorted alike";
    model->sortBy(ProfileModel::Sort::Own);
    model->setSearch("float");
    EXPECT_EQ(names(*model), (Names{"work<int>", "work<int>", "work<float>"})) << "one that matches shows them all";
    EXPECT_FALSE(model->found(1));
    model->setSearch("");

    // A pick of all of them, and of one; loops go with the function.
    model->pick(1, true);
    EXPECT_TRUE(model->pickedAll());
    model->setLoops({{4, 6, 8, "for"}});
    EXPECT_EQ(model->loops().size(), 1u);
    model->pick(1);
    EXPECT_FALSE(model->pickedAll());
    EXPECT_EQ(model->loops().size(), 1u);
    model->pick(2);
    EXPECT_TRUE(model->loops().empty());

    // Where only one has samples it is a function like others; and it opens again as it was.
    profile::Selection selection;
    selection.threads = {2};
    model->setSelection(selection);
    ASSERT_EQ(names(*model), (Names{"work<float>", "main"}));
    EXPECT_EQ(model->rows()[0].instances, 0u);
    EXPECT_EQ(model->rows()[0].group, Profile::kNone);
    model->setSelection({});
    EXPECT_EQ(model->rows().size(), 4u);
    model->setOpen(0, false);
    EXPECT_EQ(model->rows().size(), 2u);
    model->setDeclarations(model->shown(), {{}, std::vector<std::uint32_t>(5, Profile::kNone)});
    EXPECT_EQ(model->rows().size(), 3u) << "the index lost them";
}

TEST_F(ProfileFileTest, OnlyTheFunctionsOfOneFile) {
    ProfileModel* model = owner_.make<ProfileModel>(false);
    const codetools::MapFile main{"c:/code/main.cpp", 100, 0, false};
    model->setFile(main);
    EXPECT_FALSE(model->file()) << "nothing is open";
    model->load(file_);
    EXPECT_EQ(model->numbers()->files.files[0].own, 8u);
    EXPECT_EQ(model->numbers()->files.files[1].own, 2u);
    EXPECT_EQ(model->hottestLineOf(0), 20u);
    EXPECT_EQ(model->hottestLineOf(1), 30u);
    EXPECT_EQ(model->hottestLineOf(Profile::kNone), 0u);

    model->setFile(main);
    EXPECT_EQ(names(*model), (Names{"work", "main"}));
    EXPECT_TRUE(model->found(1));
    EXPECT_FALSE(model->found(2));
    model->setSearch("mai");
    EXPECT_EQ(names(*model).size(), 2u) << "by their file";
    model->setSearch("paint");
    EXPECT_TRUE(model->rows().empty());
    model->setSearch("");
    model->setFile(codetools::MapFile{"c:/code/cold.cpp", 5, Profile::kNone, false});
    EXPECT_TRUE(model->rows().empty());

    // It stays with another selection, and goes with the button.
    model->setFile(main);
    profile::Selection selection;
    selection.threads = {2};
    model->setSelection(selection);
    EXPECT_EQ(names(*model), (Names{"main"}));
    EXPECT_EQ(model->hottestLineOf(0), 10u) << "only with what it calls";
    model->setFile(std::nullopt);
    EXPECT_EQ(names(*model), (Names{"Canvas::paint", "main"}));

    // The map's files are of one profile; the same ones again are no change.
    model->setMapFiles(std::make_shared<const Profile>(), {main});
    EXPECT_EQ(model->mapFiles(), nullptr);
    model->setMapFiles(model->shown(), {main});
    const auto files = model->mapFiles();
    ASSERT_NE(files, nullptr);
    model->setMapFiles(model->shown(), {main});
    EXPECT_EQ(model->mapFiles(), files);
    model->setFile(main);
    model->load(file_);
    EXPECT_EQ(model->mapFiles(), nullptr) << "read again";
    EXPECT_FALSE(model->file());
}

TEST_F(ProfileFileTest, ADamagedOrMissingFileEndsInAMessage) {
    ProfileModel* model = owner_.make<ProfileModel>(false);
    model->load(folder_ / "none.ctprofile");
    EXPECT_EQ(model->state(), ProfileModel::State::Failed);
    EXPECT_FALSE(model->error().empty());
    std::filesystem::resize_file(file_, std::filesystem::file_size(file_) / 2);
    model->load(file_);
    EXPECT_EQ(model->state(), ProfileModel::State::Failed);
    std::ofstream(file_, std::ios::trunc) << "hello";
    model->load(file_);
    EXPECT_EQ(model->state(), ProfileModel::State::Failed);
    std::printf("%s\n", model->error().c_str());
    model->setHideSystem(false);
    EXPECT_EQ(model->state(), ProfileModel::State::Failed) << "nothing to count";
    saveProfile(profile_, file_);
    model->load(file_);
    EXPECT_EQ(model->state(), ProfileModel::State::Ready);
}

TEST_F(ProfileFileTest, OnItsThreadOnlyTheLastQuestionIsAnswered) {
    newui::RunLoop::RunLoopThread thread = newui::RunLoop::runThreaded();
    newui::RunLoop& loop = *thread.loop;
    loop.waitForStart();
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::size_t> answers;   // samples of each
    const auto onLoop = [&](const std::function<void()>& work) {
        bool done = false;
        loop.post([&]() {
            work();
            const std::lock_guard<std::mutex> lock(mutex);
            done = true;
            changed.notify_all();
        });
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds(20), [&]() { return done; }));
    };
    std::unique_ptr<TestOwner> owner;
    onLoop([&]() {
        owner = std::make_unique<TestOwner>();
        ProfileModel* model = owner->make<ProfileModel>();
        model->onChanged.add([&, model](newui::Model&) {
            if (!model->counting()) {
                const std::lock_guard<std::mutex> lock(mutex);
                answers.push_back(model->numbers()->totals.samples);
                changed.notify_all();
            }
            return newui::SyncReturn::Ignored;
        });
        model->load(file_);
        EXPECT_EQ(model->state(), ProfileModel::State::Loading);
        profile::Selection selection;
        for (const std::uint64_t to : {1000000u, 2000000u, 3000000u}) {   // while it is being read
            selection.toNs = to;
            model->setSelection(selection);
        }
    });
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds(20), [&]() { return !answers.empty(); }));
    }
    onLoop([&]() {
        ProfileModel* model = owner->make<ProfileModel>();
        model->load(file_);   // and goes at once
        owner.reset();
    });
    EXPECT_EQ(answers, std::vector<std::size_t>{3u});
    loop.quit();
    thread.thread.join();
}

TEST_F(ProfileFileTest, ASourceFileIsComparedWithWhatWasCompiled) {
    using codetools::SourceState;
    const std::filesystem::path source = folder_ / "a.cpp";
    std::ofstream(source, std::ios::binary) << "abc";
    profile::Profile::SourceFile file{source.u8string(), {}};
    EXPECT_EQ(codetools::sourceState(file), SourceState::Unknown);
    file.checksum.kind = profile::Checksum::Kind::Md5;
    file.checksum.bytes = {0x90, 0x01, 0x50, 0x98, 0x3c, 0xd2, 0x4f, 0xb0, 0xd6, 0x96, 0x3f, 0x7d, 0x28, 0xe1, 0x7f, 0x72};
    EXPECT_EQ(codetools::sourceState(file), SourceState::Same);
    file.checksum.kind = profile::Checksum::Kind::Sha256;
    EXPECT_EQ(codetools::sourceState(file), SourceState::Unknown) << "too short for one";
    file.checksum.bytes = {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
                           0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
    EXPECT_EQ(codetools::sourceState(file), SourceState::Same);
    std::ofstream(source, std::ios::binary) << "abd";
    EXPECT_EQ(codetools::sourceState(file), SourceState::Changed);
    std::filesystem::remove(source);
    EXPECT_EQ(codetools::sourceState(file), SourceState::Missing);
}
