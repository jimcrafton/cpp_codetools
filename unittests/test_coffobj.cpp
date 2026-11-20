// parseCodeComdats / readCodeComdats: code COMDAT sizes from a COFF object. A real MSVC object, and built-by-hand
// images for the layouts it does not cover (long symbol names, /bigobj).

#include "cpptools_analysis/coffobj.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <vector>

using namespace cpptools_analysis;

namespace {

void put(std::string& out, std::uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) {
        out.push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
    }
}

struct Section {
    std::uint32_t flags;
    std::uint32_t size;
};
struct Symbol {
    std::string name;
    std::uint32_t section;
    std::uint8_t storage;
};

// A COFF image of `sections` and `symbols`; names over 8 bytes go in the string table.
std::string image(const std::vector<Section>& sections, const std::vector<Symbol>& symbols, bool big) {
    std::string strings;
    put(strings, 0, 4);   // the length, patched below
    std::string symbolTable;
    for (const Symbol& s : symbols) {
        if (s.name.size() <= 8) {
            symbolTable += s.name + std::string(8 - s.name.size(), '\0');
        } else {
            put(symbolTable, 0, 4);
            put(symbolTable, strings.size(), 4);
            strings += s.name;
            strings.push_back('\0');
        }
        put(symbolTable, 0, 4);                   // value
        put(symbolTable, s.section, big ? 4 : 2);
        put(symbolTable, 0x20, 2);                // type: function
        put(symbolTable, s.storage, 1);
        put(symbolTable, 0, 1);                   // no aux records
    }
    for (int i = 0; i < 4; ++i) {
        strings[i] = static_cast<char>((strings.size() >> (8 * i)) & 0xFF);
    }
    std::string table;
    for (const Section& s : sections) {
        table += std::string(8, '\0');            // name
        put(table, 0, 4);                         // virtual size
        put(table, 0, 4);                         // virtual address
        put(table, s.size, 4);                    // raw size
        put(table, 0, 12);                        // raw data, relocations, line numbers pointers
        put(table, 0, 4);                         // relocation and line number counts
        put(table, s.flags, 4);
    }
    const std::size_t headerSize = big ? 56 : 20;
    const std::size_t symbolsAt = headerSize + table.size();
    std::string out;
    if (big) {
        put(out, 0, 2);
        put(out, 0xFFFF, 2);
        put(out, 2, 2);
        put(out, 0x8664, 2);
        put(out, 0, 4);
        put(out, 0, 16);
        put(out, 0, 16);                          // size of data, flags, metadata size and offset
        put(out, sections.size(), 4);
        put(out, symbolsAt, 4);
        put(out, symbols.size(), 4);
    } else {
        put(out, 0x8664, 2);
        put(out, sections.size(), 2);
        put(out, 0, 4);
        put(out, symbolsAt, 4);
        put(out, symbols.size(), 4);
        put(out, 0, 2);
        put(out, 0, 2);
    }
    return out + table + symbolTable + strings;
}

constexpr std::uint32_t kCodeComdat = 0x1000 | 0x20;
constexpr std::uint32_t kExternal = 2;
constexpr std::uint32_t kStatic = 3;

}  // namespace

TEST(CoffObjTest, ReadsTheCodeComdatsOfARealMsvcObject) {
    CodeComdats found;
    ASSERT_TRUE(readCodeComdats((std::filesystem::path(ANALYSIS_TEST_DATA_DIR) / "box_msvc.obj").string(), found));
    EXPECT_EQ(found.size(), 9u);
    EXPECT_EQ(found.at("??$twice@H@demo@@YAHH@Z"), 17u);
    EXPECT_EQ(found.at("?get@?$Box@H@demo@@QEBAHXZ"), 14u);
}

TEST(CoffObjTest, OnlyCodeComdatsAreListedEachNamedByItsFirstExternalSymbol) {
    for (bool big : { false, true }) {
        const std::string data = image(
            { { kCodeComdat, 40 }, { 0x1000 | 0x40, 99 } /* a data COMDAT */, { 0x20, 77 } /* code, no COMDAT */, { kCodeComdat, 8 } },
            { { "?short", 1, kExternal }, { "?second@@YAXXZ", 1, kExternal }, { ".text", 1, kStatic },
              { "?data", 2, kExternal }, { "?plain", 3, kExternal }, { "?last@@", 4, kExternal } }, big);
        CodeComdats found;
        ASSERT_TRUE(parseCodeComdats(data, found)) << (big ? "bigobj" : "regular");
        ASSERT_EQ(found.size(), 2u) << (big ? "bigobj" : "regular");
        EXPECT_EQ(found.at("?short"), 40u);
        EXPECT_EQ(found.at("?last@@"), 8u);
    }
}

TEST(CoffObjTest, LongNamesComeFromTheStringTable) {
    CodeComdats found;
    ASSERT_TRUE(parseCodeComdats(image({ { kCodeComdat, 5 } }, { { "?a_long_symbol_name@@YAXXZ", 1, kExternal } }, false), found));
    EXPECT_EQ(found.at("?a_long_symbol_name@@YAXXZ"), 5u);
}

TEST(CoffObjTest, SomethingThatIsNotCoffIsRefused) {
    CodeComdats found;
    EXPECT_FALSE(parseCodeComdats("", found));
    EXPECT_FALSE(parseCodeComdats(std::string(64, 'x'), found));
    EXPECT_FALSE(parseCodeComdats(image({ { kCodeComdat, 5 } }, { { "?f", 1, kExternal } }, false).substr(0, 30), found)) << "truncated";
    EXPECT_FALSE(readCodeComdats("C:/definitely/not/here.obj", found));
}
