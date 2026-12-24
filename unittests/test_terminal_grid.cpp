// The terminal's screen and scrollback (ide/terminal/TerminalGrid.h): each sequence, and recorded output of real programs.
#include <terminal/TerminalGrid.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace codetools;

namespace {

using Lines = std::vector<std::string>;

std::string screenRow(const TerminalGrid& grid, std::size_t row) {
    const TerminalLine& line = grid.line(grid.scrollbackLines() + row);
    std::string text;
    for (const TerminalCell& cell : line.cells) {
        text += grid.cellText(cell);
    }
    text.erase(text.find_last_not_of(' ') + 1);
    return text;
}

Lines screen(const TerminalGrid& grid) {
    Lines rows;
    for (std::size_t r = 0; r < grid.size().rows; ++r) {
        rows.push_back(screenRow(grid, r));
    }
    return rows;
}

Lines history(const TerminalGrid& grid) {
    Lines lines;
    for (std::size_t i = 0; i < grid.scrollbackLines(); ++i) {
        lines.push_back(grid.lineText(i));
    }
    return lines;
}

// Everything that shows, styles included.
std::string state(const TerminalGrid& grid) {
    std::ostringstream out;
    for (std::size_t i = 0; i < grid.lineCount(); ++i) {
        for (const TerminalCell& cell : grid.line(i).cells) {
            const auto color = [&](const TerminalColor& c) { out << int(c.kind) << ',' << int(c.red) << ',' << int(c.green) << ',' << int(c.blue) << ' '; };
            out << grid.cellText(cell) << int(cell.width) << ' ' << cell.style.flags << ' ';
            color(cell.style.foreground);
            color(cell.style.background);
        }
        out << grid.line(i).wrapped << '\n';
    }
    out << grid.cursor().line << ' ' << grid.cursor().column << ' ' << grid.title() << ' ' << grid.modes().cursorVisible;
    return out.str();
}

// A small screen after `bytes`.
Lines shown(const std::string& bytes, TerminalSize size = {5, 3}) {
    TerminalGrid grid(size);
    grid.write(bytes);
    return screen(grid);
}

std::string at(const TerminalGrid& grid) {
    return std::to_string(grid.cursor().line) + "," + std::to_string(grid.cursor().column);
}

TerminalStyle styleAfter(const std::string& bytes) {
    TerminalGrid grid({5, 2});
    grid.write(bytes + "x");
    return grid.line(0).cells[0].style;
}

const std::string kFilled = "aaaaa\r\nbbbbb\r\nccccc";

} // namespace

TEST(TerminalGrid, WrapsWhenTheNextCharacterComes) {
    TerminalGrid grid({5, 3});
    grid.write("abcde");
    EXPECT_EQ(at(grid), "0,4");
    grid.write("\r\nx");
    EXPECT_EQ(screen(grid), (Lines{"abcde", "x", ""})) << "a full row and a line end are one line down";
    grid.write("\x1b[2J\x1b[H" "abcdefg");
    EXPECT_EQ(screen(grid), (Lines{"abcde", "fg", ""}));
    EXPECT_EQ(grid.lineText(0) + "|" + grid.text({0, 0}, {1, 5}), "abcde|abcdefg");
    EXPECT_EQ(shown("\x1b[?7labcdefg"), (Lines{"abcdg", "", ""}));
}

TEST(TerminalGrid, TextKeepsSpacesInsideAWrappedLineAndDropsThemAtItsEnd) {
    TerminalGrid grid({5, 3});
    grid.write("abc  de   \r\nxy");
    EXPECT_EQ(grid.text({0, 0}, {2, 5}), "abc  de\nxy");
    EXPECT_EQ(grid.text({0, 1}, {1, 1}), "bc  d");
}

TEST(TerminalGrid, ScrollsIntoAScrollbackThatIsHeldToItsLimit) {
    TerminalGrid grid({5, 2}, 3);
    for (int i = 1; i <= 7; ++i) {
        grid.write((i > 1 ? "\r\n" : "") + std::to_string(i));
    }
    EXPECT_EQ(history(grid), (Lines{"3", "4", "5"}));
    EXPECT_EQ(screen(grid), (Lines{"6", "7"}));
    EXPECT_EQ(grid.droppedLines(), 2u);
    grid.write("\x1b[3J");
    EXPECT_EQ(grid.scrollbackLines(), 0u);
    EXPECT_EQ(grid.droppedLines(), 5u);
    EXPECT_EQ(screen(grid), (Lines{"6", "7"}));
}

TEST(TerminalGrid, CursorMovementStaysOnTheScreen) {
    TerminalGrid grid({10, 5});
    const auto after = [&](const std::string& bytes) {
        grid.write(bytes);
        return at(grid);
    };
    EXPECT_EQ(after("\x1b[3;4H"), "2,3");
    EXPECT_EQ(after("\x1b[A"), "1,3");
    EXPECT_EQ(after("\x1b[2B"), "3,3");
    EXPECT_EQ(after("\x1b[3C"), "3,6");
    EXPECT_EQ(after("\x1b[0D"), "3,5");
    EXPECT_EQ(after("\x1b[99A\x1b[99D"), "0,0");
    EXPECT_EQ(after("\x1b[99B\x1b[99C"), "4,9");
    EXPECT_EQ(after("\x1b[2F"), "2,0");
    EXPECT_EQ(after("\x1b[E"), "3,0");
    EXPECT_EQ(after("\x1b[7G"), "3,6");
    EXPECT_EQ(after("\x1b[2d"), "1,6");
    EXPECT_EQ(after("\b\b"), "1,4");
    EXPECT_EQ(after("\x1b[99;99H"), "4,9");
    EXPECT_EQ(after("\x1b[H"), "0,0");
    EXPECT_EQ(after("\x1b[2;3H\x1b" "7\x1b[H\x1b" "8"), "1,2");
    EXPECT_EQ(after("\x1b[s\x1b[H\x1b[u"), "1,2");
}

TEST(TerminalGrid, Tabs) {
    TerminalGrid grid({20, 2});
    grid.write("\ta\tb\tc");
    EXPECT_EQ(screen(grid)[0], "        a       b  c");
    grid.write("\r\x1b[3g\x1b[5G\x1bH\r\t");
    EXPECT_EQ(at(grid), "0,4");
    grid.write("\x1b[15G\x1b[Z");
    EXPECT_EQ(at(grid), "0,4");
}

TEST(TerminalGrid, Erase) {
    EXPECT_EQ(shown(kFilled + "\x1b[2;3H\x1b[K"), (Lines{"aaaaa", "bb", "ccccc"}));
    EXPECT_EQ(shown(kFilled + "\x1b[2;3H\x1b[1K"), (Lines{"aaaaa", "   bb", "ccccc"}));
    EXPECT_EQ(shown(kFilled + "\x1b[2;3H\x1b[2K"), (Lines{"aaaaa", "", "ccccc"}));
    EXPECT_EQ(shown(kFilled + "\x1b[2;3H\x1b[J"), (Lines{"aaaaa", "bb", ""}));
    EXPECT_EQ(shown(kFilled + "\x1b[2;3H\x1b[1J"), (Lines{"", "   bb", "ccccc"}));
    EXPECT_EQ(shown(kFilled + "\x1b[2J"), (Lines{"", "", ""}));
    EXPECT_EQ(shown(kFilled + "\x1b[2;2H\x1b[2X"), (Lines{"aaaaa", "b  bb", "ccccc"}));
    TerminalGrid grid({5, 2});
    grid.write("\x1b[44m\x1b[K");
    EXPECT_EQ(grid.line(0).cells[4].style.background, TerminalColor::indexed(4)) << "in the current background";
}

TEST(TerminalGrid, InsertAndDelete) {
    EXPECT_EQ(shown("abcde\x1b[1;2H\x1b[2@"), (Lines{"a  bc", "", ""}));
    EXPECT_EQ(shown("abcde\x1b[1;2H\x1b[2P"), (Lines{"ade", "", ""}));
    EXPECT_EQ(shown("abcde\x1b[1;2H\x1b[99P"), (Lines{"a", "", ""}));
    EXPECT_EQ(shown("abc\r\x1b[4hx\x1b[4ly"), (Lines{"xybc", "", ""}));
    EXPECT_EQ(shown(kFilled + "\x1b[2;3H\x1b[L"), (Lines{"aaaaa", "", "bbbbb"}));
    EXPECT_EQ(shown(kFilled + "\x1b[2;3H\x1b[M"), (Lines{"aaaaa", "ccccc", ""}));
    EXPECT_EQ(shown("ab\x1b[3b"), (Lines{"abbbb", "", ""}));
}

TEST(TerminalGrid, Margins) {
    TerminalGrid grid({5, 4});
    grid.write("1\r\n2\r\n3\r\n4\x1b[2;3r");
    EXPECT_EQ(at(grid), "0,0");
    grid.write("\x1b[3;1H\nx");
    EXPECT_EQ(screen(grid), (Lines{"1", "3", "x", "4"}));
    grid.write("\x1b[2;1H\x1bMy");
    EXPECT_EQ(screen(grid), (Lines{"1", "y", "3", "4"}));
    grid.write("\x1b[S");
    EXPECT_EQ(screen(grid), (Lines{"1", "3", "", "4"}));
    grid.write("\x1b[T");
    EXPECT_EQ(screen(grid), (Lines{"1", "", "3", "4"}));
    grid.write("\x1b[?6h\x1b[1;1Ho\x1b[9;1Hp");
    EXPECT_EQ(screen(grid), (Lines{"1", "o", "p", "4"})) << "origin mode";
    EXPECT_EQ(grid.scrollbackLines(), 0u) << "only what leaves the top of the screen is kept";
}

TEST(TerminalGrid, AlternateScreenLeavesTheMainOneAsItWas) {
    TerminalGrid grid({5, 3});
    grid.write("a\r\nb\x1b[?1049h");
    EXPECT_TRUE(grid.alternateScreen());
    EXPECT_EQ(screen(grid), (Lines{"", "", ""}));
    grid.write("\x1b[H1\r\n2\r\n3\r\n4");
    EXPECT_EQ(screen(grid), (Lines{"2", "3", "4"}));
    EXPECT_EQ(grid.scrollbackLines(), 0u);
    grid.resize({8, 4});
    grid.write("\x1b[?1049l");
    EXPECT_FALSE(grid.alternateScreen());
    EXPECT_EQ(screen(grid), (Lines{"a", "b", "", ""}));
    EXPECT_EQ(at(grid), "1,1");
}

TEST(TerminalGrid, Styles) {
    using S = TerminalStyle;
    const auto rgb = [](int r, int g, int b) {
        return TerminalColor{TerminalColor::Kind::Rgb, std::uint8_t(r), std::uint8_t(g), std::uint8_t(b)};
    };
    EXPECT_EQ(styleAfter("\x1b[1;3;4;7m").flags, S::Bold | S::Italic | S::Underline | S::Inverse);
    EXPECT_EQ(styleAfter("\x1b[1;2;4;9m\x1b[22;24m").flags, S::Strike);
    EXPECT_EQ(styleAfter("\x1b[4:2m").flags, S::DoubleUnderline);
    EXPECT_EQ(styleAfter("\x1b[4:3m").flags, S::Underline);
    EXPECT_EQ(styleAfter("\x1b[4m\x1b[4:0m").flags, 0);
    EXPECT_EQ(styleAfter("\x1b[31;102m"), (S{TerminalColor::indexed(1), TerminalColor::indexed(10), 0}));
    EXPECT_EQ(styleAfter("\x1b[38;5;200;1m"), (S{TerminalColor::indexed(200), {}, S::Bold}));
    EXPECT_EQ(styleAfter("\x1b[38;2;1;2;3;48;2;4;5;6m"), (S{rgb(1, 2, 3), rgb(4, 5, 6), 0}));
    EXPECT_EQ(styleAfter("\x1b[38:2::1:2:3;1m"), (S{rgb(1, 2, 3), {}, S::Bold}));
    EXPECT_EQ(styleAfter("\x1b[38:2:1:2:3m"), (S{rgb(1, 2, 3), {}, 0}));
    EXPECT_EQ(styleAfter("\x1b[38:5:9m"), (S{TerminalColor::indexed(9), {}, 0}));
    EXPECT_EQ(styleAfter("\x1b[58;5;1;3m").flags, S::Italic) << "the underline colour is read past";
    EXPECT_EQ(styleAfter("\x1b[38;5m\x1b[38m\x1b[38;2;1m\x1b[38;5;300m"), S()) << "incomplete or out of range";
    EXPECT_EQ(styleAfter("\x1b[31;1;44m\x1b[39;49m").flags, S::Bold);
    EXPECT_EQ(styleAfter("\x1b[31;1;44m\x1b[m"), S());
}

TEST(TerminalGrid, WideCharacters) {
    const std::string ri = "\xE6\x97\xA5";
    TerminalGrid grid({5, 3});
    grid.write("ab" + ri + ri);
    EXPECT_EQ(screen(grid), (Lines{"ab" + ri, ri, ""})) << "one that does not fit goes to the next line";
    EXPECT_EQ(at(grid), "1,2");
    EXPECT_EQ(grid.text({0, 0}, {1, 5}), "ab" + ri + " " + ri);
    grid.write("\x1b[1;4Hx");
    EXPECT_EQ(screen(grid)[0], "ab x") << "writing on its right half takes the left one too";
    grid.write("\x1b[2;1Hx");
    EXPECT_EQ(screen(grid)[1], "x");
    grid.write("\x1b[3;1H" + ri + "\x1b[3;2H\x1b[P");
    EXPECT_EQ(screen(grid)[2], "");
}

TEST(TerminalGrid, MarksJoinTheCharacterBeforeThem) {
    const std::string acute = "\xCC\x81";
    TerminalGrid grid({3, 2});
    grid.write(acute + "e" + acute + "xy" + acute);
    EXPECT_EQ(screen(grid), (Lines{"e" + acute + "xy" + acute, ""}));
    EXPECT_EQ(at(grid), "0,2");
    std::string many = "\x1b[2;1Ho";
    for (int i = 0; i < 50; ++i) {
        many += acute;
    }
    grid.write(many);
    EXPECT_EQ(screen(grid)[1].size(), 1 + (TerminalGrid::kMaxJoined - 1) * acute.size());
}

TEST(TerminalGrid, LineDrawing) {
    EXPECT_EQ(shown("\x1b(0lqk\x1b(Bq"), (Lines{"\xE2\x94\x8C\xE2\x94\x80\xE2\x94\x90q", "", ""}));
    EXPECT_EQ(shown("\x1b)0q\x0Eq\x0Fq"), (Lines{"q\xE2\x94\x80q", "", ""}));
}

TEST(TerminalGrid, ModesTitleAndReplies) {
    TerminalGrid grid({10, 5});
    grid.write("\x1b[?25l\x1b[?1;2004;1004h\x1b[5 q\x1b]0;my title\x07\x1b[3;4H\x1b[6n\x1b[c\x1b[5n");
    EXPECT_FALSE(grid.modes().cursorVisible);
    EXPECT_TRUE(grid.modes().applicationCursorKeys);
    EXPECT_TRUE(grid.modes().bracketedPaste);
    EXPECT_TRUE(grid.modes().focusEvents);
    EXPECT_EQ(grid.modes().cursorShape, TerminalModes::CursorShape::Bar);
    EXPECT_EQ(grid.title(), "my title");
    EXPECT_EQ(grid.takeReplies(), "\x1b[3;4R\x1b[?1;2c\x1b[0n");
    EXPECT_EQ(grid.takeReplies(), "");
    grid.write("x\x1b" "c");
    EXPECT_TRUE(grid.modes().cursorVisible);
    EXPECT_EQ(at(grid), "0,0");
    EXPECT_EQ(screen(grid)[2], "");
}

TEST(TerminalGrid, ResizeRewrapsTheScreen) {
    TerminalGrid grid({6, 3});
    grid.write("abcdefgh\r\n> ");
    grid.resize({4, 3});
    EXPECT_EQ(screen(grid), (Lines{"abcd", "efgh", ">"}));
    EXPECT_EQ(at(grid), "2,2");
    grid.resize({3, 3});
    EXPECT_EQ(history(grid), (Lines{"abc"})) << "what no longer fits is kept";
    EXPECT_EQ(screen(grid), (Lines{"def", "gh", ">"}));
    grid.resize({8, 4});
    EXPECT_EQ(screen(grid), (Lines{"defgh", ">", "", ""})) << "and does not come back";
    EXPECT_EQ(at(grid), "1,2");
    grid.resize({8, 1});
    EXPECT_EQ(screen(grid), (Lines{">"}));
    EXPECT_EQ(grid.text({0, 0}, {2, 8}), "abcdefgh\n>");
    EXPECT_THROW(grid.resize({0, 1}), std::runtime_error);
    EXPECT_THROW(TerminalGrid({1, 0}), std::runtime_error);
}

// Any bytes at any size: nothing thrown, and the grid stays whole.
TEST(TerminalGrid, RandomInput) {
    std::mt19937 random(38);
    const std::string pool = std::string("\x1b\x1b\x1b[[[]?;;:0123456789 !(#") + "@ABCDEFGHIJKLMPSTXZbcdghlmnrsu78\r\n\t\b\x07\x18" + "ab\xE6\x97\xA5\xCC\x81\xF0\x9F";
    for (int round = 0; round < 300; ++round) {
        TerminalGrid grid({1 + random() % 12, 1 + random() % 6}, 20);
        for (int part = 0; part < 30; ++part) {
            std::string bytes;
            for (int i = 0; i < 60; ++i) {
                bytes += random() % 20 == 0 ? static_cast<char>(random()) : pool[random() % pool.size()];
            }
            grid.write(bytes);
            if (random() % 4 == 0) {
                grid.resize({1 + random() % 12, 1 + random() % 6});
            }
            ASSERT_LT(grid.cursor().line, grid.size().rows);
            ASSERT_LT(grid.cursor().column, grid.size().columns);
            ASSERT_LE(grid.scrollbackLines(), 20u);
            for (std::size_t r = 0; r < grid.size().rows; ++r) {
                const std::vector<TerminalCell>& cells = grid.line(grid.scrollbackLines() + r).cells;
                ASSERT_EQ(cells.size(), grid.size().columns);
                for (std::size_t c = 0; c < cells.size(); ++c) {
                    const bool wide = cells[c].width == TerminalCell::Width::Wide;
                    const bool trailNext = c + 1 < cells.size() && cells[c + 1].width == TerminalCell::Width::Trail;
                    ASSERT_EQ(wide, trailNext) << "half a wide character, round " << round;
                }
                ASSERT_NE(cells[0].width, TerminalCell::Width::Trail);
            }
        }
    }
}

// ---- recordings (fixtures/terminal): name.vt is what PtySession read, name.txt the resizes and what the Windows console
// host itself had on its screen, each at a byte of name.vt ----

namespace {

struct Event {
    bool resize = false;
    std::size_t offset = 0;
    TerminalSize size;
    std::size_t column = 0;
    std::size_t row = 0;
    Lines rows;
};

struct Recording {
    std::string bytes;
    std::vector<Event> events;

    explicit Recording(const std::string& name) {
        const std::filesystem::path base = std::filesystem::path(TERMINAL_FIXTURES) / name;
        std::ifstream vt(base.string() + ".vt", std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(vt), std::istreambuf_iterator<char>());
        std::ifstream in(base.string() + ".txt", std::ios::binary);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line[0] == '|') {
                events.back().rows.push_back(line.substr(1));
                continue;
            }
            Event event;
            std::istringstream words(line);
            std::string kind;
            words >> kind >> event.offset >> event.size.columns >> event.size.rows >> event.column >> event.row;
            event.resize = kind == "resize";
            events.push_back(event);
        }
    }

    // Plays it in pieces of `piece` bytes, checking the grid at every screen.
    void play(TerminalGrid& grid, std::size_t piece) const {
        std::size_t done = 0;
        for (const Event& event : events) {
            while (done < event.offset) {
                const std::size_t n = piece < event.offset - done ? piece : event.offset - done;
                grid.write(std::string_view(bytes).substr(done, n));
                done += n;
            }
            if (event.resize) {
                grid.resize(event.size);
                continue;
            }
            EXPECT_EQ(screen(grid), event.rows) << "at byte " << event.offset;
            EXPECT_EQ(at(grid), std::to_string(event.row) + "," + std::to_string(event.column)) << "at byte " << event.offset;
        }
        grid.write(std::string_view(bytes).substr(done));
    }
};

class TerminalRecording : public testing::TestWithParam<const char*> {};

const TerminalCell* findCell(const TerminalGrid& grid, const std::string& text) {
    for (std::size_t i = 0; i < grid.lineCount(); ++i) {
        const std::size_t column = grid.lineText(i).find(text);   // plain ASCII before it: bytes are columns
        if (column != std::string::npos) {
            return &grid.line(i).cells[column];
        }
    }
    return nullptr;
}

} // namespace

TEST_P(TerminalRecording, ShowsWhatTheConsoleHostShows) {
    const Recording recording(GetParam());
    ASSERT_GE(recording.events.size(), 2u);
    TerminalGrid whole({120, 30});
    recording.play(whole, recording.bytes.size());
    for (std::size_t piece : {1, 7}) {
        TerminalGrid grid({120, 30});
        recording.play(grid, piece);
        EXPECT_EQ(state(grid), state(whole)) << "in pieces of " << piece;
    }
}

INSTANTIATE_TEST_SUITE_P(Programs, TerminalRecording, testing::Values("powershell", "scroll", "resize", "cmd", "cmake", "ninja", "gtest", "git"),
                         [](const testing::TestParamInfo<const char*>& info) { return std::string(info.param); });

TEST(TerminalRecordings, Colours) {
    const auto foreground = [](const char* name, const std::string& text) {
        const Recording recording(name);
        TerminalGrid grid({120, 30});
        grid.write(recording.bytes);
        const TerminalCell* cell = findCell(grid, text);
        EXPECT_NE(cell, nullptr) << text;
        return cell != nullptr ? cell->style.foreground : TerminalColor();
    };
    EXPECT_EQ(foreground("gtest", "[       OK ]"), TerminalColor::indexed(10));
    EXPECT_EQ(foreground("ninja", "FAILED: "), TerminalColor::indexed(1));
    EXPECT_EQ(foreground("cmake", "CMake Warning"), TerminalColor::indexed(3));
}

TEST(TerminalRecordings, EveryLineThatScrolledAwayIsKeptOnce) {
    const Recording recording("scroll");
    TerminalGrid grid({120, 30});
    recording.play(grid, 4096);
    const std::string all = "\n" + grid.text({0, 0}, {grid.lineCount() - 1, 120}) + "\n";
    std::size_t from = 0;
    for (int i = 1; i <= 500; ++i) {
        const std::string line = "\nline " + std::to_string(i) + "\n";
        const std::size_t found = all.find(line);
        ASSERT_NE(found, std::string::npos) << line;
        ASSERT_GE(found, from) << line;
        ASSERT_EQ(all.find(line, found + 1), std::string::npos) << line;
        from = found;
    }
    for (int i = 1; i <= 60; ++i) {
        EXPECT_NE(all.find("\n" + std::to_string(i) + " " + std::string(150, 'z') + "\n"), std::string::npos) << "a wrapped line is one: " << i;
    }
}

TEST(TerminalRecordings, ResizingLosesNoLines) {
    const Recording recording("resize");
    TerminalGrid grid({120, 30});
    recording.play(grid, 4096);
    const std::string all = grid.text({0, 0}, {grid.lineCount() - 1, 120});
    for (int i = 1; i <= 40; ++i) {
        const std::string start = "row " + std::to_string(i) + " .";
        const std::size_t found = all.find(start);
        ASSERT_NE(found, std::string::npos) << start;
        EXPECT_EQ(all.find(start, found + 1), std::string::npos) << start << " twice";
    }
}
