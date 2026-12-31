#include "unzip.h"

#include <zlib.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace profile {

namespace {

struct InflateEnd {
    void operator()(z_stream* stream) const { inflateEnd(stream); }
};

struct Entry {
    std::uint16_t method = 0;
    std::uint32_t crc = 0;
    std::uint64_t packed = 0;
    std::uint64_t size = 0;
    std::uint64_t header = 0;
};

[[noreturn]] void damaged(const std::string& what) {
    throw std::runtime_error("the recording is damaged: " + what);
}

template <typename T> T number(const std::vector<char>& bytes, std::size_t at) {
    T value{};
    if (at > bytes.size() || bytes.size() - at < sizeof(T)) {
        damaged("its zip directory is cut off");
    }
    std::memcpy(&value, bytes.data() + at, sizeof(T));
    return value;
}

std::vector<char> readAt(std::ifstream& in, std::uint64_t at, std::size_t count) {
    std::vector<char> bytes(count);
    in.clear();
    if (at > static_cast<std::uint64_t>(INT64_MAX)) {
        damaged("it is cut off");
    }
    in.seekg(static_cast<std::streamoff>(at));
    in.read(bytes.data(), static_cast<std::streamsize>(count));
    if (static_cast<std::size_t>(in.gcount()) != count) {
        damaged("it is cut off");
    }
    return bytes;
}

bool endsWith(const std::string& text, const std::string& end) {
    return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
}

// Visual Studio writes the 64-bit form ("zip64") whatever the size: 0xFFFFFFFF in the usual field, the number elsewhere.
constexpr std::uint32_t kElsewhere = 0xFFFFFFFF;

struct Directory {
    std::uint64_t count = 0;
    std::uint64_t size = 0;
    std::uint64_t start = 0;
};

// `end`: where the end record is in `tail`, the file's last bytes.
Directory findDirectory(std::ifstream& in, const std::vector<char>& tail, std::size_t end) {
    constexpr std::size_t kLocatorSize = 20;
    if (end >= kLocatorSize && number<std::uint32_t>(tail, end - kLocatorSize) == 0x07064b50) {
        const std::vector<char> record = readAt(in, number<std::uint64_t>(tail, end - kLocatorSize + 8), 56);
        if (number<std::uint32_t>(record, 0) != 0x06064b50) {
            damaged("its zip directory can't be found");
        }
        return {number<std::uint64_t>(record, 32), number<std::uint64_t>(record, 40), number<std::uint64_t>(record, 48)};
    }
    return {number<std::uint16_t>(tail, end + 10), number<std::uint32_t>(tail, end + 12), number<std::uint32_t>(tail, end + 16)};
}

// Replaces the fields of `entry` that are elsewhere: in its extra data, `size` bytes at `at`.
void readLargeFields(const std::vector<char>& directory, std::size_t at, std::size_t size, Entry& entry) {
    const std::size_t end = at + size;
    while (at + 4 <= end) {
        const auto kind = number<std::uint16_t>(directory, at);
        const std::size_t length = number<std::uint16_t>(directory, at + 2);
        at += 4;
        if (kind == 1) {
            for (std::uint64_t* field : {&entry.size, &entry.packed, &entry.header}) {
                if (*field == kElsewhere) {
                    *field = number<std::uint64_t>(directory, at);
                    at += 8;
                }
            }
            return;
        }
        at += length;
    }
}

Entry largest(std::ifstream& in, std::uint64_t fileSize, const std::string& extension) {
    constexpr std::size_t kEndSize = 22;
    constexpr std::size_t kLongestComment = 0xFFFF;
    const std::size_t tailSize = static_cast<std::size_t>(fileSize < kEndSize + kLongestComment ? fileSize : kEndSize + kLongestComment);
    const std::vector<char> tail = readAt(in, fileSize - tailSize, tailSize);
    std::size_t end = tail.size() < kEndSize ? 0 : tail.size() - kEndSize + 1;
    while (end > 0 && number<std::uint32_t>(tail, end - 1) != 0x06054b50) {
        --end;
    }
    if (end == 0) {
        throw std::runtime_error("not a Visual Studio recording: it isn't a zip file");
    }
    const Directory where = findDirectory(in, tail, end - 1);
    if (where.start > fileSize || where.size > fileSize - where.start) {
        damaged("its zip directory is outside the file");
    }
    const std::vector<char> directory = readAt(in, where.start, static_cast<std::size_t>(where.size));
    Entry best;
    bool found = false;
    std::size_t at = 0;
    for (std::uint64_t i = 0; i < where.count; ++i) {
        if (number<std::uint32_t>(directory, at) != 0x02014b50) {
            damaged("its zip directory can't be read");
        }
        Entry entry;
        entry.method = number<std::uint16_t>(directory, at + 10);
        entry.crc = number<std::uint32_t>(directory, at + 16);
        entry.packed = number<std::uint32_t>(directory, at + 20);
        entry.size = number<std::uint32_t>(directory, at + 24);
        const std::size_t nameSize = number<std::uint16_t>(directory, at + 28);
        const std::size_t extra = number<std::uint16_t>(directory, at + 30);
        const std::size_t comment = number<std::uint16_t>(directory, at + 32);
        entry.header = number<std::uint32_t>(directory, at + 42);
        if (at + 46 + nameSize + extra > directory.size()) {
            damaged("its zip directory is cut off");
        }
        readLargeFields(directory, at + 46 + nameSize, extra, entry);
        if (endsWith(std::string(directory.data() + at + 46, nameSize), extension) && (!found || entry.size > best.size)) {
            best = entry;
            found = true;
        }
        at += 46 + nameSize + extra + comment;
    }
    if (!found) {
        throw std::runtime_error("there is no " + extension + " file in the recording");
    }
    return best;
}

} // namespace

void unzipLargest(const std::filesystem::path& zip, const std::string& extension, const std::filesystem::path& to) {
    std::ifstream in(zip, std::ios::binary);
    if (!in) {
        throw std::runtime_error("can't open the recording");
    }
    const Entry entry = largest(in, std::filesystem::file_size(zip), extension);
    const std::vector<char> header = readAt(in, entry.header, 30);
    if (number<std::uint32_t>(header, 0) != 0x04034b50) {
        damaged("an entry isn't where its directory says");
    }
    in.seekg(static_cast<std::streamoff>(entry.header + 30 + number<std::uint16_t>(header, 26) + number<std::uint16_t>(header, 28)));

    std::ofstream out(to, std::ios::binary);
    if (!out) {
        throw std::runtime_error("can't write to the temporary folder");
    }
    constexpr std::uint16_t kStored = 0;
    constexpr std::uint16_t kDeflated = 8;
    if (entry.method != kStored && entry.method != kDeflated) {
        throw std::runtime_error("the recording is packed in a way that isn't supported");
    }
    z_stream stream{};
    // newui's zlib is built with Z_SOLO: it has no allocator of its own.
    stream.zalloc = [](voidpf, uInt items, uInt size) -> voidpf { return std::calloc(items, size); };
    stream.zfree = [](voidpf, voidpf memory) { std::free(memory); };
    if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
        throw std::runtime_error("profile::unzipLargest: inflateInit2 failed");
    }
    const std::unique_ptr<z_stream, InflateEnd> ended(&stream);

    std::vector<char> packed(1 << 18);
    std::vector<char> plain(1 << 20);
    std::uint64_t left = entry.packed;
    std::uint64_t written = 0;
    uLong crc = crc32(0, nullptr, 0);
    const auto write = [&](const char* bytes, std::size_t count) {
        written += count;
        if (written > entry.size) {
            damaged("it unpacks to more than it says");
        }
        crc = crc32(crc, reinterpret_cast<const Bytef*>(bytes), static_cast<uInt>(count));
        out.write(bytes, static_cast<std::streamsize>(count));
    };
    while (left > 0) {
        const std::size_t count = static_cast<std::size_t>(left < packed.size() ? left : packed.size());
        in.read(packed.data(), static_cast<std::streamsize>(count));
        if (static_cast<std::size_t>(in.gcount()) != count) {
            damaged("it is cut off");
        }
        left -= count;
        if (entry.method == kStored) {
            write(packed.data(), count);
            continue;
        }
        stream.next_in = reinterpret_cast<Bytef*>(packed.data());
        stream.avail_in = static_cast<uInt>(count);
        do {
            stream.next_out = reinterpret_cast<Bytef*>(plain.data());
            stream.avail_out = static_cast<uInt>(plain.size());
            const int result = inflate(&stream, Z_NO_FLUSH);
            if (result != Z_OK && result != Z_STREAM_END && result != Z_BUF_ERROR) {
                damaged("it can't be unpacked");
            }
            write(plain.data(), plain.size() - stream.avail_out);
        } while (stream.avail_out == 0);
    }
    out.close();
    if (!out) {
        throw std::runtime_error("can't write to the temporary folder: is the disk full?");
    }
    if (written != entry.size || crc != entry.crc) {
        damaged("its checksum is wrong");
    }
}

} // namespace profile
