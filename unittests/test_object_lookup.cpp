// chooseObjectFile: which configuration's object file the analyses read, and whether it is up to date.

#include "../extension/NativeEditControls/ObjectLookup.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace CodeToolsVsix;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

class ObjectLookupTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        dir_ = fs::temp_directory_path() / ("object_lookup_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir_);
        now_ = fs::file_time_type::clock::now();
    }
    void TearDown() override
    {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    // A file `age` old; returns its path.
    std::string file(const std::string& name, std::chrono::seconds age)
    {
        const fs::path path = dir_ / name;
        std::ofstream(path) << "x";
        fs::last_write_time(path, now_ - age);
        return path.generic_string();
    }

    cmakemodel::ObjectFile object(const std::string& configuration, std::chrono::seconds age)
    {
        const std::string path = file(configuration + ".obj", age);
        return { path, configuration, fs::last_write_time(fs::path(path)) };
    }

    fs::path dir_;
    fs::file_time_type now_;
};

}  // namespace

TEST_F(ObjectLookupTest, NothingBuiltIsNotBuilt)
{
    const ObjectChoice choice = chooseObjectFile({}, { file("a.cpp", 10s) });
    EXPECT_EQ(choice.status, ObjectChoice::Status::NotBuilt);
    EXPECT_TRUE(choice.built.empty());
}

TEST_F(ObjectLookupTest, AnObjectNewerThanTheSourceAndItsHeadersIsFound)
{
    const ObjectChoice choice = chooseObjectFile({ object("Debug", 5s) }, { file("a.cpp", 60s), file("a.h", 30s) });
    EXPECT_EQ(choice.status, ObjectChoice::Status::Found);
    EXPECT_EQ(choice.configuration, "Debug");
    EXPECT_EQ(choice.built, (std::vector<std::string>{ "Debug" }));
}

TEST_F(ObjectLookupTest, AHeaderEditedAfterTheBuildMakesItOutOfDate)
{
    const ObjectChoice choice = chooseObjectFile({ object("Debug", 30s) }, { file("a.cpp", 60s), file("a.h", 5s) });
    EXPECT_EQ(choice.status, ObjectChoice::Status::OutOfDate);
    EXPECT_EQ(choice.configuration, "Debug") << "still named, so the view can say which build is stale";
}

TEST_F(ObjectLookupTest, InputsMissingFromDiskAreIgnored)
{
    const ObjectChoice choice = chooseObjectFile({ object("Debug", 5s) }, { file("a.cpp", 60s), (dir_ / "gone.h").generic_string() });
    EXPECT_EQ(choice.status, ObjectChoice::Status::Found);
}

TEST_F(ObjectLookupTest, ThePreferredConfigurationWinsAmongTheUpToDateOnes)
{
    const std::vector<cmakemodel::ObjectFile> objects = { object("Debug", 20s), object("Release", 5s) };
    const std::vector<std::string> inputs = { file("a.cpp", 60s) };
    EXPECT_EQ(chooseObjectFile(objects, inputs, "Debug").configuration, "Debug");
    EXPECT_EQ(chooseObjectFile(objects, inputs, "Release").configuration, "Release");
    EXPECT_EQ(chooseObjectFile(objects, inputs).configuration, "Release") << "no preference: the most recently built";
    EXPECT_EQ(chooseObjectFile(objects, inputs).built, (std::vector<std::string>{ "Debug", "Release" }));
}

TEST_F(ObjectLookupTest, AStalePreferredConfigurationLosesToAFreshOne)
{
    const std::vector<cmakemodel::ObjectFile> objects = { object("Debug", 50s), object("Release", 5s) };
    const ObjectChoice choice = chooseObjectFile(objects, { file("a.cpp", 20s) }, "Debug");
    EXPECT_EQ(choice.status, ObjectChoice::Status::Found);
    EXPECT_EQ(choice.configuration, "Release");
}

TEST_F(ObjectLookupTest, WhenEveryConfigurationIsStaleTheNewestIsNamed)
{
    const std::vector<cmakemodel::ObjectFile> objects = { object("Debug", 50s), object("Release", 40s) };
    const ObjectChoice choice = chooseObjectFile(objects, { file("a.cpp", 5s) }, "Debug");
    EXPECT_EQ(choice.status, ObjectChoice::Status::OutOfDate);
    EXPECT_EQ(choice.configuration, "Release");
}
