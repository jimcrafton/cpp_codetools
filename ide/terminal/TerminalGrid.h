// The terminal's screen and scrollback: takes the output's bytes and keeps what a terminal would show. Not a newui::Model
// and not thread-safe: the terminal panel's model owns one and feeds it on the UI thread (TM-2). Std only.
#pragma once

#include "TerminalSize.h"
#include "VtParser.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace codetools
{
    struct TerminalColor
    {
        enum class Kind : std::uint8_t { Default, Indexed, Rgb };

        Kind kind = Kind::Default;
        std::uint8_t red = 0;     // Indexed: the index, 0 to 255
        std::uint8_t green = 0;
        std::uint8_t blue = 0;

        static TerminalColor indexed(std::uint8_t index) { return {Kind::Indexed, index, 0, 0}; }
        bool operator==(const TerminalColor& o) const { return kind == o.kind && red == o.red && green == o.green && blue == o.blue; }
        bool operator!=(const TerminalColor& o) const { return !(*this == o); }
    };

    struct TerminalStyle
    {
        enum Flag : std::uint16_t
        {
            Bold = 1, Faint = 2, Italic = 4, Underline = 8, DoubleUnderline = 16, Blink = 32, Inverse = 64, Hidden = 128, Strike = 256,
            Overline = 512
        };

        TerminalColor foreground;
        TerminalColor background;
        std::uint16_t flags = 0;

        bool operator==(const TerminalStyle& o) const { return foreground == o.foreground && background == o.background && flags == o.flags; }
        bool operator!=(const TerminalStyle& o) const { return !(*this == o); }
    };

    struct TerminalCell
    {
        enum class Width : std::uint8_t { Single, Wide, Trail };   // Trail: the right half of the Wide one before it

        char32_t character = U' ';   // or TerminalGrid's number for several joined ones: read it with cellText()
        TerminalStyle style;
        Width width = Width::Single;

        bool operator==(const TerminalCell& o) const { return character == o.character && style == o.style && width == o.width; }
        bool operator!=(const TerminalCell& o) const { return !(*this == o); }
    };

    struct TerminalLine
    {
        std::vector<TerminalCell> cells;   // in the scrollback without the blanks at its end, and as wide as it was then
        bool wrapped = false;              // the next line continues it
    };

    struct TerminalPosition
    {
        std::size_t line = 0;     // as TerminalGrid::line(): the scrollback, then the screen
        std::size_t column = 0;
    };

    // What programs asked for that the panel's input and caret need.
    struct TerminalModes
    {
        enum class CursorShape { Block, Underline, Bar };

        bool cursorVisible = true;
        bool cursorBlinks = true;
        CursorShape cursorShape = CursorShape::Block;
        bool applicationCursorKeys = false;   // ?1
        bool bracketedPaste = false;          // ?2004
        bool focusEvents = false;             // ?1004
    };

    class TerminalGrid : private VtHandler
    {
    public:
        static constexpr std::size_t kDefaultScrollback = 10000;
        static constexpr std::size_t kMaxJoined = 8;          // characters in one cell; more are dropped
        static constexpr std::size_t kMaxClusters = 65536;    // different joined texts kept; more lose their marks

        // Throws std::runtime_error for a size without columns or rows.
        explicit TerminalGrid(TerminalSize size, std::size_t maxScrollback = kDefaultScrollback);
        TerminalGrid(const TerminalGrid&) = delete;
        TerminalGrid& operator=(const TerminalGrid&) = delete;

        // The program's output, split anywhere.
        void write(std::string_view bytes);
        // Rewraps the screen as the Windows console host does, which then redraws it; the scrollback keeps its lines as they are.
        void resize(TerminalSize size);

        TerminalSize size() const { return size_; }
        std::size_t scrollbackLines() const { return scrollback_.size(); }
        std::size_t lineCount() const { return scrollback_.size() + size_.rows; }
        // Lines that left the scrollback's top: droppedLines() + i names line i for good.
        std::size_t droppedLines() const { return dropped_; }
        const TerminalLine& line(std::size_t i) const;
        // On the screen (row 0 is its top).
        TerminalPosition cursor() const { return {cursor_.row, cursor_.column}; }
        const TerminalModes& modes() const { return modes_; }
        bool alternateScreen() const { return onAlternate_; }
        const std::string& title() const { return title_; }
        std::string cellText(const TerminalCell& cell) const;   // UTF-8
        // The text from one position up to another: a wrapped line is one line, and blanks at a line's end are left out.
        std::string text(TerminalPosition from, TerminalPosition to) const;
        std::string lineText(std::size_t i) const;
        // Answers to what the program asked the terminal (cursor position, identity), to send back to it. Empties them.
        std::string takeReplies();

    private:
        static constexpr std::size_t kTabWidth = 8;
        static constexpr char32_t kFirstCluster = 0x80000000;   // cell characters from here on are clusters_ indices

        struct Cursor
        {
            std::size_t row = 0;
            std::size_t column = 0;
            bool wrapPending = false;   // the last column is written: the next character goes to the next line
            bool origin = false;        // ?6: rows count from the margin
            bool lineDrawing[2] = {false, false};
            std::size_t charset = 0;    // G0 or G1
            TerminalStyle style;
        };
        struct Screen
        {
            std::vector<TerminalLine> rows;
            Cursor saved;
        };

        void print(char32_t character) override;
        void control(char code) override;
        void csi(const VtSequence& sequence) override;
        void escape(const std::string& intermediates, char final) override;
        void osc(const std::string& text) override;

        Screen& screen() { return onAlternate_ ? alternate_ : main_; }
        const Screen& screen() const { return onAlternate_ ? alternate_ : main_; }
        TerminalLine& row() { return screen().rows[cursor_.row]; }
        TerminalCell blank() const;          // in the current background
        TerminalLine blankLine() const;
        void join(char32_t character);       // a mark onto the character before the cursor
        void eraseCells(TerminalLine& line, std::size_t from, std::size_t to);
        void insertCells(std::size_t count);
        void deleteCells(std::size_t count);
        void eraseInLine(std::size_t what);
        void eraseInDisplay(std::size_t what);
        // Rows top to bottom_ move; what leaves the screen's top goes to the scrollback when keep.
        void scrollUp(std::size_t top, std::size_t count, bool keep);
        void scrollDown(std::size_t top, std::size_t count);
        void keepLine(TerminalLine line);
        void lineFeed();
        void reverseLineFeed();
        void moveTo(std::size_t row, std::size_t column);        // held within the screen
        void moveToAddressed(std::size_t row, std::size_t column);   // from the margin in origin mode
        void moveRows(bool down, std::size_t count);
        void tab(bool forward, std::size_t count);
        void setMargins(const VtSequence& sequence);
        void setStyle(const VtSequence& sequence);
        void setMode(const VtSequence& sequence, bool on);
        void switchScreen(bool alternate);
        void softReset();
        void reset();
        void resetTabs(std::size_t from);
        void rewrap(TerminalSize size, std::size_t& cursorRow, std::size_t& cursorColumn);

        VtParser parser_{*this};
        TerminalSize size_;
        std::size_t maxScrollback_;
        std::deque<TerminalLine> scrollback_;
        std::size_t dropped_ = 0;
        Screen main_;
        Screen alternate_;
        bool onAlternate_ = false;
        Cursor cursor_;
        std::size_t top_ = 0;       // the scrolling margins, both included
        std::size_t bottom_ = 0;
        std::vector<bool> tabs_;
        bool insert_ = false;       // 4
        bool autoWrap_ = true;      // ?7
        TerminalModes modes_;
        std::string title_;
        std::string replies_;
        char32_t lastPrinted_ = 0;
        std::vector<std::u32string> clusters_;
        std::map<std::u32string, std::size_t> clusterIndex_;
    };
}
