// The .ctprofile format. All numbers little-endian:
//   "ctprof\x1a\n", version, the parts in the order of encodeProfile, and the FNV-1a hash of everything before it (8 bytes).
// A text is its length (4 bytes) and its UTF-8; a list is its count (4 bytes) and its entries.
#include <profile/profile.h>

#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>

namespace profile {

namespace {

constexpr char kMagic[] = {'c', 't', 'p', 'r', 'o', 'f', '\x1a', '\n'};   // a text-mode copy damages it at once
constexpr std::uint32_t kVersion = 1;

std::uint64_t hashOf(const char* bytes, std::size_t count) {
    std::uint64_t hash = 14695981039346656037u;
    for (std::size_t i = 0; i < count; ++i) {
        hash = (hash ^ static_cast<unsigned char>(bytes[i])) * 1099511628211u;
    }
    return hash;
}

class Writer {
public:
    explicit Writer(std::string& out) : out_(out) {}

    template <typename T> void number(T value) {
        static_assert(std::is_unsigned_v<T>);
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            out_ += static_cast<char>(value >> (8 * i) & 0xFF);
        }
    }
    void count(std::size_t value) {
        if (value >= Profile::kNone) {
            throw std::runtime_error("the profile is too large for a file");
        }
        number(static_cast<std::uint32_t>(value));
    }
    void text(const std::string& value) {
        count(value.size());
        out_ += value;
    }

private:
    std::string& out_;
};

class Reader {
public:
    Reader(const std::string& bytes, std::size_t at, std::size_t end) : bytes_(bytes), at_(at), end_(end) {}

    template <typename T> T number() {
        need(sizeof(T));
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            value |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes_[at_ + i])) << (8 * i);
        }
        at_ += sizeof(T);
        return static_cast<T>(value);
    }
    // Of entries that take `smallest` bytes at least, so that a wrong count can't ask for much memory.
    std::size_t count(std::size_t smallest) {
        const std::size_t value = number<std::uint32_t>();
        if (value > (end_ - at_) / smallest) {
            damaged();
        }
        return value;
    }
    std::string text() {
        const std::size_t size = count(1);
        std::string value = bytes_.substr(at_, size);
        at_ += size;
        return value;
    }
    std::uint32_t index(std::size_t size) {
        const auto value = number<std::uint32_t>();
        if (value >= size) {
            damaged();
        }
        return value;
    }
    std::uint32_t indexOrNone(std::size_t size) {
        const auto value = number<std::uint32_t>();
        if (value != Profile::kNone && value >= size) {
            damaged();
        }
        return value;
    }
    bool atEnd() const { return at_ == end_; }

    [[noreturn]] static void damaged() { throw std::runtime_error("the profile is damaged"); }

private:
    void need(std::size_t count) const {
        if (end_ - at_ < count) {
            damaged();
        }
    }

    const std::string& bytes_;
    std::size_t at_;
    std::size_t end_;
};

} // namespace

std::string encodeProfile(const Profile& profile) {
    std::string out(kMagic, sizeof(kMagic));
    out.reserve(profile.samples.size() * 16 + profile.nodes.size() * 8 + (std::size_t{1} << 16));
    Writer to(out);
    to.number(kVersion);
    const Profile::About& about = profile.about;
    to.text(about.program);
    to.number(about.pid);
    to.number(about.startedAt);
    for (const std::string* text : {&about.preset, &about.commit, &about.machine, &about.note}) {
        to.text(*text);
    }
    to.number(profile.sampleNs);
    to.number(profile.withoutStack);
    to.number(profile.lostEvents);
    to.count(profile.modules.size());
    for (const std::string& module : profile.modules) {
        to.text(module);
    }
    to.count(profile.functions.size());
    for (const Profile::Function& function : profile.functions) {
        to.number(function.module);
        to.text(function.name);
        to.count(function.twins.size());
        for (const std::string& twin : function.twins) {
            to.text(twin);
        }
    }
    to.count(profile.files.size());
    for (const Profile::SourceFile& file : profile.files) {
        to.text(file.path);
        to.number(static_cast<std::uint8_t>(file.checksum.kind));
        to.count(file.checksum.bytes.size());
        for (const std::uint8_t byte : file.checksum.bytes) {
            to.number(byte);
        }
    }
    to.count(profile.frames.size());
    for (const Profile::Frame& frame : profile.frames) {
        to.number(frame.function);
        to.number(frame.file);
        to.number(frame.line);
        to.number(static_cast<std::uint8_t>(frame.inlined ? 1 : 0));
    }
    to.count(profile.nodes.size());
    for (const Profile::Node& node : profile.nodes) {
        to.number(node.caller);
        to.number(node.frame);
    }
    to.count(profile.samples.size());
    for (const Profile::Sample& sample : profile.samples) {
        to.number(sample.timeNs);
        to.number(sample.tid);
        to.number(sample.node);
    }
    to.number(hashOf(out.data(), out.size()));
    return out;
}

Profile decodeProfile(const std::string& bytes) {
    constexpr std::size_t kHash = sizeof(std::uint64_t);
    if (bytes.size() < sizeof(kMagic) + sizeof(kVersion) + kHash || std::memcmp(bytes.data(), kMagic, sizeof(kMagic)) != 0) {
        throw std::runtime_error("not a codetools profile");
    }
    const std::size_t end = bytes.size() - kHash;
    Reader from(bytes, sizeof(kMagic), end);
    if (from.number<std::uint32_t>() != kVersion) {
        throw std::runtime_error("the profile is from another version of codetools");
    }
    if (Reader(bytes, end, bytes.size()).number<std::uint64_t>() != hashOf(bytes.data(), end)) {
        Reader::damaged();
    }
    // The hash finds accidents, not intent: every index is still checked.
    Profile profile;
    Profile::About& about = profile.about;
    about.program = from.text();
    about.pid = from.number<std::uint32_t>();
    about.startedAt = from.number<std::uint64_t>();
    for (std::string* text : {&about.preset, &about.commit, &about.machine, &about.note}) {
        *text = from.text();
    }
    profile.sampleNs = from.number<std::uint64_t>();
    profile.withoutStack = from.number<std::uint64_t>();
    profile.lostEvents = from.number<std::uint64_t>();
    profile.modules.resize(from.count(4));
    for (std::string& module : profile.modules) {
        module = from.text();
    }
    profile.functions.resize(from.count(12));
    for (Profile::Function& function : profile.functions) {
        function.module = from.index(profile.modules.size());
        function.name = from.text();
        function.twins.resize(from.count(4));
        for (std::string& twin : function.twins) {
            twin = from.text();
        }
    }
    profile.files.resize(from.count(9));
    for (Profile::SourceFile& file : profile.files) {
        file.path = from.text();
        const auto kind = from.number<std::uint8_t>();
        if (kind > static_cast<std::uint8_t>(Checksum::Kind::Sha256)) {
            Reader::damaged();
        }
        file.checksum.kind = static_cast<Checksum::Kind>(kind);
        file.checksum.bytes.resize(from.count(1));
        for (std::uint8_t& byte : file.checksum.bytes) {
            byte = from.number<std::uint8_t>();
        }
    }
    profile.frames.resize(from.count(13));
    for (Profile::Frame& frame : profile.frames) {
        frame.function = from.index(profile.functions.size());
        frame.file = from.indexOrNone(profile.files.size());
        frame.line = from.number<std::uint32_t>();
        frame.inlined = from.number<std::uint8_t>() != 0;
    }
    profile.nodes.resize(from.count(8));
    for (std::size_t i = 0; i < profile.nodes.size(); ++i) {
        profile.nodes[i].caller = from.indexOrNone(i);   // an earlier one, so every stack ends
        profile.nodes[i].frame = from.index(profile.frames.size());
    }
    profile.samples.resize(from.count(16));
    std::uint64_t last = 0;
    for (Profile::Sample& sample : profile.samples) {
        sample.timeNs = from.number<std::uint64_t>();
        sample.tid = from.number<std::uint32_t>();
        sample.node = from.index(profile.nodes.size());
        if (sample.timeNs < last) {
            Reader::damaged();
        }
        last = sample.timeNs;
    }
    if (!from.atEnd()) {
        Reader::damaged();
    }
    return profile;
}

void saveProfile(const Profile& profile, const std::filesystem::path& file) {
    const std::string bytes = encodeProfile(profile);
    std::filesystem::path part = file;
    part += ".part";
    std::error_code error;
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.close();
        if (!out) {
            std::filesystem::remove(part, error);
            throw std::runtime_error("can't write " + file.u8string());
        }
    }
    std::filesystem::rename(part, file, error);
    if (error) {
        std::error_code ignored;
        std::filesystem::remove(part, ignored);
        throw std::runtime_error("can't write " + file.u8string() + ": " + error.message());
    }
}

Profile loadProfile(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        throw std::runtime_error("can't open " + file.u8string());
    }
    std::string bytes(static_cast<std::size_t>(std::filesystem::file_size(file)), '\0');
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<std::size_t>(in.gcount()));
    return decodeProfile(bytes);
}

} // namespace profile
