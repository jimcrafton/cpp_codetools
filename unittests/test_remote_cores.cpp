// Finding core dumps on a host, against WSL.
#include "remotehost.h"

#include <remote/cmakebackend.h>
#include <remote/cores.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

using namespace remote;
using namespace remotehost;

namespace {

const std::atomic<bool> kGoOn{false};

std::shared_ptr<Agent> shared(Connected& host) {
    return std::shared_ptr<Agent>(std::shared_ptr<Agent>(), &host.agent);
}

const HostCore* named(const std::vector<HostCore>& all, const std::string& name) {
    const auto found = std::find_if(all.begin(), all.end(), [&name](const HostCore& core) { return core.name() == name; });
    return found == all.end() ? nullptr : &*found;
}

} // namespace

TEST(RemoteCores, FindsThemByWhatIsInThem) {
    NEEDS_AGENT();
    NOT_ON_A_MAC("no core dumps");
    Home home;
    Connected host(wslHost(), home.folder());
    ASSERT_TRUE(host.started()) << host.problem;
    const std::string folder = home.folder() + "/the project";
    // An ELF header, type 4, and enough after it; the others only have the names. core.old's bytes are the other way around.
    const std::string make = "mkdir -p '" + folder + "/src/deep er' && cd '" + folder + "' && "
        "elf() { printf '\\177ELF\\2\\1\\1\\0\\0\\0\\0\\0\\0\\0\\0\\0'\"$1\"; head -c 9000 /dev/zero; }; "
        "elf '\\4\\0' > 'src/deep er/core.123'; elf '\\0\\4' > core.old; elf '\\3\\0' > core.so; elf '\\4\\0' > notes.txt; head -c 9000 /dev/zero > core.cpp; "
        "elf '\\4\\0' > core.secret; chmod 0 core.secret; touch -d '2020-01-02 UTC' core.old; echo yes";
    ASSERT_EQ(wsl(make), "yes");
    std::string problem;
    const std::vector<HostCore> found = coresOn(shared(host), home.folder(), folder, "", kGoOn, problem);
    EXPECT_EQ(problem, "");
    const HostCore* deep = named(found, "core.123");
    ASSERT_NE(deep, nullptr);
    EXPECT_EQ(deep->path, folder + "/src/deep er/core.123");
    EXPECT_EQ(deep->size, 9018u);
    EXPECT_FALSE(deep->packed);
    const HostCore* old = named(found, "core.old");
    ASSERT_NE(old, nullptr);
    EXPECT_EQ(old->changed, 1577923200);
    EXPECT_LT(deep, old) << "the newest first";
    for (const char* name : {"core.so", "core.cpp", "notes.txt", "core.secret"}) {
        EXPECT_EQ(named(found, name), nullptr) << name;
    }
    // Windows' folder, which WSL has too. Every file in it that is one, whatever its name.
    const std::string there = wsl("wslpath -w '" + folder + "'");
    const std::vector<HostCore> more = coresOn(shared(host), home.folder(), folder + "/nosuch", there, kGoOn, problem);
    EXPECT_EQ(problem, "");
    EXPECT_NE(named(more, "notes.txt"), nullptr);
    EXPECT_EQ(named(more, "core.123"), nullptr);
}

TEST(RemoteCores, SaysHowToUnpackSystemds) {
    HostCore core;
    core.path = "/var/lib/systemd/coredump/core.my.app.1000.0123456789abcdef.4711.1767139200000000.zst";
    core.packed = true;
    EXPECT_EQ(unpackCommand(core), "coredumpctl dump 4711 -o ~/core.4711");
    core.path = "/x/core.zst";
    EXPECT_EQ(unpackCommand(core), "");
    core.path = "/x/core.a.1.b.4;id.5.zst";
    EXPECT_EQ(unpackCommand(core), "");
}

TEST(RemoteCores, AProgramMayLeaveOne) {
    NEEDS_AGENT();
    NOT_ON_A_MAC("no core dumps");
    Home home;
    Connected host(wslHost(), home.folder());
    ASSERT_TRUE(host.started()) << host.problem;
    const std::vector<std::string> program = {"sh", "-c", "[ \"$(ulimit -c)\" = \"$(ulimit -H -c)\" ] || exit 9; printf '%s|' \"$@\"; exit 7", "sh", "two words", "", "a'b\"$c"};
    const HostOutput got = runOnHost(shared(host), leavingCores(program), home.folder(), kGoOn, 1000);
    EXPECT_EQ(got.problem, "");
    EXPECT_EQ(got.code, 7);
    EXPECT_EQ(got.out, "two words||a'b\"$c|");
}
