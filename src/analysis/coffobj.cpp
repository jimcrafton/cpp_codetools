#include "cpptools_analysis/coffobj.h"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

namespace cpptools_analysis {

namespace {

constexpr std::uint32_t kSectionCode = 0x20;       // IMAGE_SCN_CNT_CODE
constexpr std::uint32_t kSectionComdat = 0x1000;   // IMAGE_SCN_LNK_COMDAT
constexpr std::uint8_t kClassExternal = 2;         // IMAGE_SYM_CLASS_EXTERNAL

// Little-endian reads that fail softly past the end.
class Reader {
public:
    explicit Reader(const std::string& image) : image_(image) {}

    bool has(std::size_t offset, std::size_t length) const {
        return offset <= image_.size() && length <= image_.size() - offset;
    }
    std::uint32_t u16(std::size_t offset) const { return read(offset, 2); }
    std::uint32_t u32(std::size_t offset) const { return read(offset, 4); }
    std::uint8_t u8(std::size_t offset) const { return static_cast<std::uint8_t>(read(offset, 1)); }
    const std::string& image() const { return image_; }

private:
    std::uint32_t read(std::size_t offset, std::size_t length) const {
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < length; ++i) {
            value |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(image_[offset + i])) << (8 * i);
        }
        return value;
    }

    const std::string& image_;
};

struct Layout {
    std::size_t sectionTable = 0;
    std::uint32_t sectionCount = 0;
    std::size_t symbolTable = 0;
    std::uint32_t symbolCount = 0;
    std::size_t symbolSize = 18;       // 20 in a bigobj
    std::size_t sectionNumberSize = 2; // 4 in a bigobj
};

bool layoutOf(const Reader& in, Layout& out) {
    if (!in.has(0, 20)) {
        return false;
    }
    // A bigobj starts with two zero-ish words: Sig1 = 0 (IMAGE_FILE_MACHINE_UNKNOWN), Sig2 = 0xFFFF.
    if (in.u16(0) == 0 && in.u16(2) == 0xFFFF) {
        if (!in.has(0, 56)) {
            return false;
        }
        out.sectionCount = in.u32(44);
        out.symbolTable = in.u32(48);
        out.symbolCount = in.u32(52);
        out.sectionTable = 56;
        out.symbolSize = 20;
        out.sectionNumberSize = 4;
        return true;
    }
    const std::uint32_t machine = in.u16(0);
    if (machine != 0x8664 && machine != 0x14C && machine != 0xAA64 && machine != 0x1C4) {
        return false;
    }
    out.sectionCount = in.u16(2);
    out.symbolTable = in.u32(8);
    out.symbolCount = in.u32(12);
    out.sectionTable = 20 + in.u16(16);
    return true;
}

}  // namespace

bool parseCodeComdats(const std::string& image, CodeComdats& out) {
    const Reader in(image);
    Layout layout;
    if (!layoutOf(in, layout)) {
        return false;
    }
    if (!in.has(layout.sectionTable, static_cast<std::size_t>(layout.sectionCount) * 40)) {
        return false;
    }
    const std::size_t stringTable = layout.symbolTable + static_cast<std::size_t>(layout.symbolCount) * layout.symbolSize;
    if (layout.symbolCount > 0 && !in.has(layout.symbolTable, stringTable - layout.symbolTable)) {
        return false;
    }

    // Section number (1-based) -> size, for the code COMDATs only.
    std::map<std::uint32_t, std::size_t> comdatSize;
    for (std::uint32_t i = 0; i < layout.sectionCount; ++i) {
        const std::size_t header = layout.sectionTable + static_cast<std::size_t>(i) * 40;
        const std::uint32_t flags = in.u32(header + 36);
        if ((flags & kSectionComdat) != 0 && (flags & kSectionCode) != 0) {
            comdatSize[i + 1] = in.u32(header + 16);   // SizeOfRawData
        }
    }

    const auto symbolName = [&](std::size_t symbol) {
        if (in.u32(symbol) == 0) {   // long name: 4 zero bytes, then an offset into the string table
            const std::size_t at = stringTable + in.u32(symbol + 4);
            if (!in.has(at, 1)) {
                return std::string();
            }
            const std::size_t end = image.find('\0', at);
            return image.substr(at, (end == std::string::npos ? image.size() : end) - at);
        }
        std::size_t length = 0;
        while (length < 8 && image[symbol + length] != '\0') {
            ++length;
        }
        return image.substr(symbol, length);
    };

    CodeComdats found;
    std::map<std::uint32_t, bool> named;   // a section is named by its first external symbol
    for (std::uint32_t i = 0; i < layout.symbolCount;) {
        const std::size_t symbol = layout.symbolTable + static_cast<std::size_t>(i) * layout.symbolSize;
        const std::uint32_t section = layout.sectionNumberSize == 4 ? in.u32(symbol + 12) : in.u16(symbol + 12);
        const std::size_t classOffset = symbol + 12 + layout.sectionNumberSize + 2;
        const std::uint8_t storage = in.u8(classOffset);
        const std::uint8_t aux = in.u8(classOffset + 1);
        const auto size = comdatSize.find(section);
        if (storage == kClassExternal && size != comdatSize.end() && !named[section]) {
            const std::string name = symbolName(symbol);
            if (!name.empty()) {
                named[section] = true;
                found[name] = size->second;
            }
        }
        i += 1 + aux;
    }
    out = std::move(found);
    return true;
}

bool readCodeComdats(const std::string& path, CodeComdats& out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    const std::string image((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return parseCodeComdats(image, out);
}

}  // namespace cpptools_analysis
