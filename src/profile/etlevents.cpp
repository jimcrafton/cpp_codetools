#include <profile/etlevents.h>

#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace profile {

namespace {

constexpr std::uint32_t kProcess = 0x3d6fa8d0;
constexpr std::uint32_t kThread = 0x3d6fa8d1;
constexpr std::uint32_t kImage = 0x2cb15d1d;
constexpr std::uint32_t kPerfInfo = 0xce1dbfb4;
constexpr std::uint32_t kStackWalk = 0xdef2fe46;
constexpr std::uint32_t kImageId = 0xb3e675d7;   // added by the collector (KernelTraceControl)

constexpr std::uint8_t kStart = 1;
constexpr std::uint8_t kEnd = 2;
constexpr std::uint8_t kRunning = 3;      // already there when the recording began
constexpr std::uint8_t kStillThere = 4;   // there when it ended
constexpr std::uint8_t kLoad = 10;

// Reads forward; past the end it gives zeros and says so.
class Reader {
public:
    explicit Reader(const EtlEvent& event) : at_(event.data), left_(event.size) {}

    template <typename T> T get() {
        T value{};
        if (take(sizeof(T))) {
            std::memcpy(&value, at_ - sizeof(T), sizeof(T));
        }
        return value;
    }
    void skip(std::size_t bytes) { take(bytes); }

    std::string text() {   // up to its zero
        const void* end = left_ == 0 ? nullptr : std::memchr(at_, 0, left_);
        if (end == nullptr) {
            ok_ = false;
            return {};
        }
        const std::size_t length = static_cast<std::size_t>(static_cast<const std::uint8_t*>(end) - at_);
        std::string value(reinterpret_cast<const char*>(at_), length);
        take(length + 1);
        return value;
    }

    std::string wideText() {   // as UTF-8
        std::string value;
        while (true) {
            std::uint32_t code = get<std::uint16_t>();
            if (code == 0) {
                return value;
            }
            if (code >= 0xD800 && code < 0xDC00 && left_ >= 2) {
                std::uint16_t low = 0;
                std::memcpy(&low, at_, sizeof(low));
                if (low >= 0xDC00 && low < 0xE000) {
                    skip(2);
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                }
            }
            if (code >= 0xD800 && code < 0xE000) {
                code = 0xFFFD;   // half a pair
            }
            append(value, code);
        }
    }

    std::size_t left() const { return left_; }
    bool ok() const { return ok_; }

private:
    bool take(std::size_t bytes) {
        if (bytes > left_) {
            left_ = 0;
            ok_ = false;
            return false;
        }
        at_ += bytes;
        left_ -= bytes;
        return true;
    }

    static void append(std::string& to, std::uint32_t code) {
        if (code < 0x80) {
            to += static_cast<char>(code);
        } else if (code < 0x800) {
            to += static_cast<char>(0xC0 | (code >> 6));
            to += static_cast<char>(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            to += static_cast<char>(0xE0 | (code >> 12));
            to += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            to += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            to += static_cast<char>(0xF0 | (code >> 18));
            to += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
            to += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            to += static_cast<char>(0x80 | (code & 0x3F));
        }
    }

    const std::uint8_t* at_;
    std::size_t left_;
    bool ok_ = true;
};

EtlResult addProcess(const EtlEvent& event, TraceBuilder& builder) {
    if ((event.opcode != kStart && event.opcode != kRunning) || event.version < 4) {
        return EtlResult::Ignored;
    }
    Reader reader(event);
    reader.skip(8);   // its key
    const auto pid = reader.get<std::uint32_t>();
    reader.skip(4 + 4 + 4 + 8 + 4);   // parent, session, exit status, page table, flags
    // The user: a pointer (0: none), then with it a TOKEN_USER's other pointer and the SID.
    if (reader.get<std::uint64_t>() != 0) {
        reader.skip(8);
        reader.skip(1);
        const auto parts = reader.get<std::uint8_t>();
        reader.skip(6 + std::size_t{4} * parts);
    }
    std::string name = reader.text();
    if (!reader.ok()) {
        return EtlResult::Damaged;
    }
    builder.process(pid, std::move(name));
    return EtlResult::Used;
}

EtlResult addThread(const EtlEvent& event, TraceBuilder& builder) {
    if (event.opcode < kStart || event.opcode > kStillThere) {
        return EtlResult::Ignored;
    }
    Reader reader(event);
    const auto pid = reader.get<std::uint32_t>();
    const auto tid = reader.get<std::uint32_t>();
    if (!reader.ok()) {
        return EtlResult::Damaged;
    }
    if (event.opcode == kEnd) {
        builder.threadEnded(event.time, tid);
    } else {
        builder.thread(event.time, tid, pid, event.opcode != kStart);
    }
    return EtlResult::Used;
}

EtlResult addImage(const EtlEvent& event, TraceBuilder& builder) {
    if ((event.opcode != kLoad && event.opcode != kEnd && event.opcode != kRunning && event.opcode != kStillThere) || event.version < 2) {
        return EtlResult::Ignored;
    }
    Reader reader(event);
    const auto base = reader.get<std::uint64_t>();
    const auto size = reader.get<std::uint64_t>();
    const auto pid = reader.get<std::uint32_t>();
    reader.skip(4 + 4 + 4 + 8 + 16);   // checksum, time stamp, signature, default base, reserved
    std::string path = reader.wideText();
    if (!reader.ok()) {
        return EtlResult::Damaged;
    }
    if (event.opcode == kEnd) {
        builder.moduleUnloaded(event.time, pid, base);
    } else {
        builder.module(event.time, pid, base, size, std::move(path), event.opcode != kLoad);
    }
    return EtlResult::Used;
}

EtlResult addPerfInfo(const EtlEvent& event, TraceBuilder& builder) {
    constexpr std::uint8_t kSample = 46;
    constexpr std::uint8_t kIntervalStart = 73;
    constexpr std::uint32_t kTimer = 0;
    Reader reader(event);
    if (event.opcode == kSample) {
        const auto address = reader.get<std::uint64_t>();
        const auto tid = reader.get<std::uint32_t>();
        if (!reader.ok()) {
            return EtlResult::Damaged;
        }
        builder.sample(event.time, tid, address);
        return EtlResult::Used;
    }
    if (event.opcode == kIntervalStart) {
        const auto source = reader.get<std::uint32_t>();
        const auto interval = reader.get<std::uint32_t>();   // of 100 ns
        if (!reader.ok()) {
            return EtlResult::Damaged;
        }
        if (source == kTimer) {
            builder.sampleInterval(std::uint64_t{interval} * 100);
        }
        return EtlResult::Used;
    }
    return EtlResult::Ignored;
}

EtlResult addStack(const EtlEvent& event, TraceBuilder& builder) {
    constexpr std::uint8_t kStack = 32;
    constexpr std::uint8_t kLastCachedKind = 40;   // 33 to 40: a stack's key, or the stack for a key
    if (event.opcode != kStack) {
        return event.opcode > kStack && event.opcode <= kLastCachedKind ? EtlResult::CachedStack : EtlResult::Ignored;
    }
    Reader reader(event);
    const auto time = reader.get<std::uint64_t>();
    const auto pid = reader.get<std::uint32_t>();
    const auto tid = reader.get<std::uint32_t>();
    if (!reader.ok()) {
        return EtlResult::Damaged;
    }
    std::vector<std::uint64_t> addresses(reader.left() / sizeof(std::uint64_t));
    for (std::uint64_t& address : addresses) {
        address = reader.get<std::uint64_t>();
    }
    builder.stack(time, pid, tid, addresses);
    return EtlResult::Used;
}

EtlResult addImageId(const EtlEvent& event, TraceBuilder& builder) {
    constexpr std::uint8_t kPdb = 36;
    if (event.opcode != kPdb || event.version < 2) {
        return EtlResult::Ignored;
    }
    Reader reader(event);
    const auto base = reader.get<std::uint64_t>();
    const auto pid = reader.get<std::uint32_t>();
    PdbId id;
    id.guid = reader.get<std::array<std::uint8_t, 16>>();
    id.age = reader.get<std::uint32_t>();
    std::string path = reader.text();
    if (!reader.ok()) {
        return EtlResult::Damaged;
    }
    builder.pdb(pid, base, event.time, id, std::move(path));
    return EtlResult::Used;
}

} // namespace

EtlResult addEtlEvent(const EtlEvent& event, TraceBuilder& builder) {
    switch (event.provider) {
    case kProcess: return addProcess(event, builder);
    case kThread: return addThread(event, builder);
    case kImage: return addImage(event, builder);
    case kPerfInfo: return addPerfInfo(event, builder);
    case kStackWalk: return addStack(event, builder);
    case kImageId: return addImageId(event, builder);
    default: return EtlResult::Ignored;
    }
}

} // namespace profile
