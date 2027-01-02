// The joining of a recording's events, the events' bytes, and the report, all with made-up events.
#include <profile/etlevents.h>
#include <profile/report.h>

#include <gtest/gtest.h>

#include <cstring>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

using namespace profile;

namespace {

constexpr std::uint64_t kKernel = 0xFFFFF80000000000;

// An event's payload.
class Bytes {
public:
    template <typename T> Bytes& add(T value) {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
        data_.insert(data_.end(), bytes, bytes + sizeof(T));
        return *this;
    }
    Bytes& zeros(std::size_t count) {
        data_.insert(data_.end(), count, 0);
        return *this;
    }
    Bytes& text(const std::string& value) {
        data_.insert(data_.end(), value.begin(), value.end());
        return zeros(1);
    }
    Bytes& wide(const std::u16string& value) {
        for (const char16_t c : value) {
            add(c);
        }
        return zeros(2);
    }
    const std::vector<std::uint8_t>& data() const { return data_; }

private:
    std::vector<std::uint8_t> data_;
};

EtlEvent event(std::uint32_t provider, int opcode, int version, std::uint64_t time, const std::vector<std::uint8_t>& data) {
    EtlEvent made;
    made.provider = provider;
    made.opcode = static_cast<std::uint8_t>(opcode);
    made.version = static_cast<std::uint8_t>(version);
    made.time = time;
    made.data = data.data();
    made.size = data.size();
    return made;
}

// One function for each 0x100 bytes of a module, a line for each 0x10; "b.dll" has no symbols, and in "i.exe" f0 has `inner` inlined.
class FakeSymbols : public Symbols {
public:
    std::vector<Location> at(const Module& module, std::uint64_t offset) override {
        ++lookups;
        if (module.name() == "b.dll") {
            return {};
        }
        std::vector<Location> locations;
        if (module.name() == "i.exe" && offset < 0x100) {
            locations.push_back({"inner", "i.h", 7, {}});
        }
        locations.push_back({"f" + std::to_string(offset / 0x100), "a.cpp", static_cast<std::uint32_t>(offset / 0x10 + 1), {}});
        return locations;
    }
    Checksum checksum(const Module&, const std::string& file) override {
        ++checksums;
        return {Checksum::Kind::Md5, {static_cast<std::uint8_t>(file.size()), 0, 255}};
    }
    std::size_t lookups = 0;
    std::size_t checksums = 0;
};

// A row with its names.
struct Row {
    std::string module;
    std::string function;
    std::string file;
    std::uint32_t line = 0;
    std::size_t own = 0;
    std::size_t total = 0;
};

struct Report {
    explicit Report(const Profile& profile, bool inlined = false) {
        for (const FunctionRow& row : makeReport(profile, inlined)) {
            const Profile::Function& function = profile.functions[row.function];
            rows.push_back({profile.modules[function.module], function.name, row.file == Profile::kNone ? "" : profile.files[row.file].path, row.line, row.own, row.total});
        }
    }
    std::vector<Row> rows;
};

// Three samples of i.exe, with an inlined function, a module without symbols and a stack in common.
Profile smallProfile() {
    TraceBuilder builder;
    builder.process(100, "i.exe");
    builder.module(1, 100, 0x1000, 0x1000, "i.exe", true);
    builder.module(1, 100, 0x5000, 0x1000, "b.dll", true);
    std::uint64_t time = 10;
    for (const std::vector<std::uint64_t>& stack : {std::vector<std::uint64_t>{0x1010, 0x1250}, std::vector<std::uint64_t>{0x5010, 0x1250}, std::vector<std::uint64_t>{0x1010, 0x1250}}) {
        builder.sample(time, 5, stack.front());
        builder.stack(time, 100, 5, stack);
        time += 10;
    }
    builder.sampleInterval(1000);
    const Trace trace = builder.finish();
    FakeSymbols symbols;
    Profile profile = makeProfile(trace, symbols);
    profile.about.preset = "ninja-profile";
    profile.about.note = "\xC3\xBC";
    profile.functions[0].twins = {"one", "two"};
    return profile;
}

const Row* rowOf(const Report& report, const std::string& function) {
    for (const Row& row : report.rows) {
        if (row.function == function) {
            return &row;
        }
    }
    return nullptr;
}

} // namespace

TEST(ProfileTrace, AStackBelongsToTheSampleOfItsTimeAndThread) {
    TraceBuilder builder;
    builder.thread(0, 5, 100, true);
    builder.stack(20, 100, 5, {0x1010, 0x1200});   // before its sample
    builder.sample(20, 5, 0x1010);
    builder.sample(10, 5, 0x1020);
    builder.stack(10, 100, 5, {0x1020});
    builder.sample(30, 5, 0x1030);
    builder.stack(31, 100, 5, {0x1030});   // of something else
    builder.stack(30, 100, 6, {0x1030});
    const Trace trace = builder.finish();
    ASSERT_EQ(trace.samples.size(), 3u);
    EXPECT_EQ(trace.samples[0].time, 10u);
    EXPECT_EQ(trace.samples[0].frameCount, 1u);
    ASSERT_EQ(trace.samples[1].frameCount, 2u);
    EXPECT_EQ(trace.frames[trace.samples[1].firstFrame + 1], 0x1200u);
    EXPECT_EQ(trace.samples[2].frameCount, 0u);
    EXPECT_EQ(trace.otherStacks, 2u);
}

TEST(ProfileTrace, TheKernelHalfIsTheInnerOne) {
    for (const bool kernelFirst : {true, false}) {
        TraceBuilder builder;
        builder.sample(10, 5, kKernel + 1);
        if (kernelFirst) {
            builder.stack(10, 100, 5, {kKernel + 1, kKernel + 2});
        }
        builder.stack(10, 100, 5, {0x1000, 0x2000});
        if (!kernelFirst) {
            builder.stack(10, 100, 5, {kKernel + 1, kKernel + 2});
        }
        EXPECT_EQ(builder.finish().frames, (std::vector<std::uint64_t>{kKernel + 1, kKernel + 2, 0x1000, 0x2000}));
    }
}

TEST(ProfileTrace, AStackThroughTheKernelKeepsItsOrder) {
    // A window procedure: called by the kernel, for a call of the program.
    const std::vector<std::uint64_t> stack{0x1000, 0x1100, kKernel + 1, 0x2000, 0x2100};
    TraceBuilder builder;
    builder.sample(10, 5, 0x1000);
    builder.stack(10, 100, 5, stack);
    EXPECT_EQ(builder.finish().frames, stack);
}

TEST(ProfileTrace, AReusedThreadIdBelongsToWhoeverHadItThen) {
    TraceBuilder builder;
    builder.thread(5, 7, 100, true);       // there from the start
    builder.threadEnded(20, 7);
    builder.thread(30, 7, 200, false);
    builder.thread(35, 7, 200, true);      // listed again
    builder.thread(50, 7, 300, false);     // the end of 200's wasn't recorded
    for (const std::uint64_t time : {2, 15, 25, 32, 45, 60}) {
        builder.sample(time, 7, 0x1000);
    }
    builder.sample(60, 8, 0x1000);         // of no known thread
    builder.sample(60, 0, kKernel);        // idle
    const Trace trace = builder.finish();
    std::vector<std::uint32_t> pids;
    for (const Sample& sample : trace.samples) {
        pids.push_back(sample.pid);
    }
    EXPECT_EQ(pids, (std::vector<std::uint32_t>{100, 100, 200, 200, 300}));
    EXPECT_EQ(trace.unknownThreads, 2u);
}

TEST(ProfileTrace, AnAddressBelongsToTheModuleThatWasThereThen) {
    TraceBuilder builder;
    builder.module(5, 100, 0x1000, 0x1000, "\\x\\a.exe", true);
    builder.module(10, 100, 0x5000, 0x3000, "one.dll", false);
    builder.moduleUnloaded(20, 100, 0x5000);
    builder.module(30, 100, 0x5000, 0x1000, "two.dll", false);
    builder.module(40, 100, 0x7000, 0x1000, "three.dll", false);
    builder.module(5, 0, kKernel, 0x1000, "nt.exe", true);
    PdbId id;
    id.age = 3;
    builder.pdb(100, 0x5000, 30, id, "two.pdb");
    const Trace trace = builder.finish();
    const auto name = [&](std::uint32_t pid, std::uint64_t address, std::uint64_t time) {
        const std::size_t at = trace.moduleAt(pid, address, time);
        return at == Trace::kNone ? std::string("none") : trace.modules[at].name();
    };
    EXPECT_EQ(name(100, 0x1FFF, 1), "a.exe");
    EXPECT_EQ(name(100, 0x2000, 1), "none");
    EXPECT_EQ(name(100, 0x7100, 15), "one.dll");
    EXPECT_EQ(name(100, 0x5100, 25), "none");
    EXPECT_EQ(name(100, 0x5100, 35), "two.dll");
    EXPECT_EQ(name(100, 0x7100, 45), "three.dll");
    EXPECT_EQ(name(200, 0x1000, 15), "none");
    EXPECT_EQ(name(200, kKernel + 5, 15), "nt.exe");
    EXPECT_TRUE(trace.modules[trace.moduleAt(100, 0x5100, 35)].hasPdb);
    EXPECT_FALSE(trace.modules[trace.moduleAt(100, 0x5100, 15)].hasPdb);
}

TEST(ProfileEvents, AreReadFromTheirBytes) {
    TraceBuilder builder;
    const auto process = Bytes().add<std::uint64_t>(1).add<std::uint32_t>(100).zeros(24).add<std::uint64_t>(9).zeros(8)
                             .add<std::uint8_t>(1).add<std::uint8_t>(2).zeros(6 + 8).text("a.exe").wide(u"a.exe --x").data();
    EXPECT_EQ(addEtlEvent(event(0x3d6fa8d0, 3, 4, 1, process), builder), EtlResult::Used);
    const auto noUser = Bytes().add<std::uint64_t>(1).add<std::uint32_t>(101).zeros(24).add<std::uint64_t>(0).text("b.exe").data();
    EXPECT_EQ(addEtlEvent(event(0x3d6fa8d0, 1, 4, 1, noUser), builder), EtlResult::Used);
    const auto thread = Bytes().add<std::uint32_t>(100).add<std::uint32_t>(5).zeros(60).data();
    EXPECT_EQ(addEtlEvent(event(0x3d6fa8d1, 3, 3, 1, thread), builder), EtlResult::Used);
    const auto image = Bytes().add<std::uint64_t>(0x1000).add<std::uint64_t>(0x800).add<std::uint32_t>(100).zeros(36).wide(u"\\d\\\u00FC\U0001F600.exe").data();
    EXPECT_EQ(addEtlEvent(event(0x2cb15d1d, 10, 3, 2, image), builder), EtlResult::Used);
    const auto pdb = Bytes().add<std::uint64_t>(0x1000).add<std::uint32_t>(100).add<std::uint64_t>(0x1122).add<std::uint64_t>(0).add<std::uint32_t>(4).text("C:\\a.pdb").data();
    EXPECT_EQ(addEtlEvent(event(0xb3e675d7, 36, 2, 2, pdb), builder), EtlResult::Used);
    const auto interval = Bytes().add<std::uint32_t>(0).add<std::uint32_t>(2500).zeros(4).data();
    EXPECT_EQ(addEtlEvent(event(0xce1dbfb4, 73, 3, 2, interval), builder), EtlResult::Used);
    const auto sample = Bytes().add<std::uint64_t>(0x1234).add<std::uint32_t>(5).add<std::uint32_t>(1).data();
    EXPECT_EQ(addEtlEvent(event(0xce1dbfb4, 46, 2, 9, sample), builder), EtlResult::Used);
    const auto stack = Bytes().add<std::uint64_t>(9).add<std::uint32_t>(100).add<std::uint32_t>(5).add<std::uint64_t>(0x1234).add<std::uint64_t>(0x1300).data();
    EXPECT_EQ(addEtlEvent(event(0xdef2fe46, 32, 2, 10, stack), builder), EtlResult::Used);
    EXPECT_EQ(addEtlEvent(event(0x12345678, 1, 1, 10, stack), builder), EtlResult::Ignored);

    // Cut short anywhere, none is used or read past its end.
    for (const auto& [provider, opcode, version, whole] : {std::make_tuple(0x3d6fa8d0u, 3, 4, Bytes(Bytes().add<std::uint64_t>(1).add<std::uint32_t>(100).zeros(24).add<std::uint64_t>(9).zeros(8).add<std::uint8_t>(1).add<std::uint8_t>(2).zeros(14).text("a.exe")).data()),
                                                           std::make_tuple(0x2cb15d1du, 10, 3, image), std::make_tuple(0xb3e675d7u, 36, 2, pdb), std::make_tuple(0xce1dbfb4u, 46, 2, Bytes().zeros(12).data())}) {
        for (std::size_t size = 0; size < whole.size(); ++size) {
            const std::vector<std::uint8_t> part(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(size));
            TraceBuilder other;
            EXPECT_EQ(addEtlEvent(event(provider, opcode, version, 1, part), other), EtlResult::Damaged) << provider << " " << size;
        }
    }

    const Trace trace = builder.finish();
    EXPECT_EQ(trace.processes.at(100), "a.exe");
    EXPECT_EQ(trace.processes.at(101), "b.exe");
    EXPECT_EQ(trace.sampleNs, 250000u);
    ASSERT_EQ(trace.samples.size(), 1u);
    EXPECT_EQ(trace.samples[0].frameCount, 2u);
    ASSERT_EQ(trace.modules.size(), 1u);
    EXPECT_EQ(trace.modules[0].name(), "\xC3\xBC\xF0\x9F\x98\x80.exe");
    EXPECT_EQ(trace.modules[0].pdbPath, "C:\\a.pdb");
    EXPECT_EQ(trace.modules[0].pdb.guid[0], 0x22);
    EXPECT_EQ(trace.modules[0].pdb.age, 4u);
}

TEST(ProfileEvents, ACachedStackIsRecognized) {
    TraceBuilder builder;
    for (const int opcode : {33, 37, 38, 40}) {
        EXPECT_EQ(addEtlEvent(event(0xdef2fe46, opcode, 2, 1, {}), builder), EtlResult::CachedStack);
    }
}

TEST(ProfileReport, CountsOwnAndTotalOncePerSample) {
    TraceBuilder builder;
    builder.process(100, "a.exe");
    builder.module(1, 100, 0x1000, 0x1000, "a.exe", true);
    builder.module(1, 100, 0x5000, 0x1000, "b.dll", true);
    builder.module(1, 200, 0x1000, 0x1000, "c.exe", true);
    builder.thread(1, 5, 100, true);
    const auto add = [&](std::uint64_t time, std::uint32_t pid, const std::vector<std::uint64_t>& stack) {
        builder.sample(time, pid == 100 ? 5 : 6, stack.front());
        builder.stack(time, pid, pid == 100 ? 5 : 6, stack);
    };
    add(10, 100, {0x1010, 0x1150, 0x1160, 0x1250});   // f0, called by f1 which calls itself, called by f2
    add(11, 100, {0x1020, 0x1250});
    add(12, 100, {0x1020, 0x1250});
    add(13, 100, {0x5010, 0x5110, 0x1200});           // the call was f1's last instruction: 0x1200 is already f2
    add(14, 100, {0x9000});                           // in no module
    add(15, 200, {0x1010});
    builder.sample(16, 5, 0x1010);                    // no stack
    const Trace trace = builder.finish();
    EXPECT_EQ(trace.busiestProcess(), 100u);

    FakeSymbols symbols;
    const Profile profile = makeProfile(trace, symbols);
    const Report report(profile);
    EXPECT_EQ(profile.about.program, "a.exe");
    EXPECT_EQ(profile.samples.size(), 5u);
    EXPECT_EQ(profile.withoutStack, 1u);
    EXPECT_EQ(profile.samples[1].timeNs, 100u) << "ticks of 100 ns, from the first sample";
    ASSERT_EQ(report.rows.size(), 5u);
    EXPECT_EQ(report.rows[0].function, "f0");
    EXPECT_EQ(report.rows[0].own, 3u);
    EXPECT_EQ(report.rows[0].total, 3u);
    EXPECT_EQ(report.rows[0].line, 3u) << "its hottest line";
    EXPECT_EQ(rowOf(report, "f1")->own, 0u);
    EXPECT_EQ(rowOf(report, "f1")->total, 2u) << "once for the recursion, once as b.dll's caller";
    EXPECT_EQ(rowOf(report, "f2")->total, 3u);
    std::size_t unnamed = 0;
    for (const Row& row : report.rows) {
        if (row.function.empty()) {
            ++unnamed;
            EXPECT_EQ(row.own, 1u);
            EXPECT_EQ(row.total, 1u);
            EXPECT_TRUE(row.module == "b.dll" || row.module == "(unknown)") << row.module;
        }
    }
    EXPECT_EQ(unnamed, 2u);
    EXPECT_LE(symbols.lookups, 8u) << "each address once";

    EXPECT_EQ(makeProfile(trace, symbols, 200).samples.size(), 1u);
    EXPECT_TRUE(makeProfile(trace, symbols, 300).samples.empty());
}

TEST(ProfileReport, InlinedFunctionsGetTheirOwnRowsWhenAsked) {
    TraceBuilder builder;
    builder.module(1, 100, 0x1000, 0x1000, "i.exe", true);
    builder.sample(10, 5, 0x1010);
    builder.stack(10, 100, 5, {0x1010});
    const Trace trace = builder.finish();
    FakeSymbols symbols;
    const Profile profile = makeProfile(trace, symbols);
    const Report plain(profile);
    ASSERT_EQ(plain.rows.size(), 1u);
    EXPECT_EQ(plain.rows[0].function, "f0");
    EXPECT_EQ(plain.rows[0].own, 1u);
    EXPECT_EQ(plain.rows[0].file, "a.cpp");
    const Report report(profile, true);
    ASSERT_EQ(report.rows.size(), 2u);
    EXPECT_EQ(report.rows[0].function, "inner");
    EXPECT_EQ(report.rows[0].own, 1u);
    EXPECT_EQ(report.rows[1].own, 0u);
    EXPECT_EQ(report.rows[1].total, 1u);
}

TEST(ProfileFile, StacksShareTheirCallers) {
    const Profile profile = smallProfile();
    EXPECT_EQ(profile.samples.size(), 3u);
    EXPECT_EQ(profile.nodes.size(), 4u) << "f2, f0 with inner in it, and b.dll";
    EXPECT_EQ(profile.samples[0].node, profile.samples[2].node);
    EXPECT_EQ(profile.files.size(), 2u);
    EXPECT_EQ(profile.files[0].checksum.kind, Checksum::Kind::Md5);
}

TEST(ProfileFile, ComesBackAsItWas) {
    const Profile profile = smallProfile();
    const std::string bytes = encodeProfile(profile);
    const Profile again = decodeProfile(bytes);
    EXPECT_EQ(encodeProfile(again), bytes);
    EXPECT_EQ(again.about.program, "i.exe");
    EXPECT_EQ(again.about.pid, 100u);
    EXPECT_EQ(again.about.preset, "ninja-profile");
    EXPECT_EQ(again.about.note, "\xC3\xBC");
    EXPECT_EQ(again.sampleNs, 1000u);
    EXPECT_EQ(again.functions[0].twins, (std::vector<std::string>{"one", "two"}));
    EXPECT_EQ(again.files[0].checksum.bytes, profile.files[0].checksum.bytes);
    for (const bool inlined : {false, true}) {
        const Report before(profile, inlined);
        const Report after(again, inlined);
        ASSERT_EQ(after.rows.size(), before.rows.size());
        for (std::size_t i = 0; i < before.rows.size(); ++i) {
            EXPECT_EQ(after.rows[i].function, before.rows[i].function);
            EXPECT_EQ(after.rows[i].own, before.rows[i].own);
            EXPECT_EQ(after.rows[i].line, before.rows[i].line);
        }
    }
    EXPECT_NO_THROW(decodeProfile(encodeProfile(Profile{})));
}

TEST(ProfileFile, ADamagedOneIsRefused) {
    const std::string bytes = encodeProfile(smallProfile());
    for (std::size_t size = 0; size < bytes.size(); ++size) {
        EXPECT_THROW(decodeProfile(bytes.substr(0, size)), std::runtime_error) << size;
    }
    for (std::size_t at = 0; at < bytes.size(); ++at) {
        std::string changed = bytes;
        changed[at] = static_cast<char>(changed[at] ^ 0x41);
        EXPECT_THROW(decodeProfile(changed), std::runtime_error) << at;
    }
    EXPECT_THROW(decodeProfile(bytes + "x"), std::runtime_error);
}

TEST(ProfileFile, OneMadeToDoHarmIsReadSafely) {
    // With a right hash: what is wrong has to be found by looking at it. Whatever is accepted can be reported and written.
    const auto rehash = [](std::string bytes) {
        std::uint64_t hash = 14695981039346656037u;
        for (std::size_t i = 0; i + 8 < bytes.size(); ++i) {
            hash = (hash ^ static_cast<unsigned char>(bytes[i])) * 1099511628211u;
        }
        for (std::size_t i = 0; i < 8; ++i) {
            bytes[bytes.size() - 8 + i] = static_cast<char>(hash >> (8 * i) & 0xFF);
        }
        return bytes;
    };
    const std::string bytes = encodeProfile(smallProfile());
    ASSERT_EQ(rehash(bytes), bytes);
    std::size_t refused = 0;
    for (std::size_t at = 8; at + 8 < bytes.size(); ++at) {
        for (const int value : {0x00, 0x7F, 0xFF}) {
            std::string changed = bytes;
            changed[at] = static_cast<char>(value);
            try {
                const Profile profile = decodeProfile(rehash(changed));
                makeReport(profile, true);
                encodeProfile(profile);
            } catch (const std::runtime_error&) {
                ++refused;
            }
        }
    }
    EXPECT_GT(refused, 100u);

    // A stack that calls itself.
    Profile profile = smallProfile();
    profile.nodes[0].caller = 0;
    EXPECT_THROW(decodeProfile(encodeProfile(profile)), std::runtime_error);
    profile = smallProfile();
    profile.samples[0].node = 99;
    EXPECT_THROW(decodeProfile(encodeProfile(profile)), std::runtime_error);
}
