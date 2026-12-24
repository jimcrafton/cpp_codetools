// Splits a terminal's output into characters and VT/xterm control sequences (the DEC state machine, UTF-8 input). It knows
// how sequences are written, not what they do: that is its handler's (TerminalGrid). Std only. Bytes may be split anywhere.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace codetools
{
    struct VtParameter
    {
        std::size_t value = 0;
        bool given = false;   // false: left empty
        bool sub = false;     // follows a ':', so it belongs to the parameter before it (38:2::r:g:b)
    };

    // ESC [ prefix parameters intermediates final
    struct VtSequence
    {
        char prefix = 0;             // '?', '>', '<' or '='
        std::vector<VtParameter> parameters;
        std::string intermediates;
        char final = 0;

        // Parameter i, or fallback when it is missing or empty.
        std::size_t value(std::size_t i, std::size_t fallback = 0) const;
        // The same for a count or a position, where 0 means 1.
        std::size_t count(std::size_t i = 0) const;
    };

    class VtHandler
    {
    public:
        virtual ~VtHandler() = default;
        virtual void print(char32_t character) = 0;
        virtual void control(char code) = 0;   // C0: \r, \n, \b ...
        virtual void csi(const VtSequence& sequence) = 0;
        virtual void escape(const std::string& intermediates, char final) = 0;
        virtual void osc(const std::string& text) = 0;   // between ESC ] and its end
    };

    class VtParser
    {
    public:
        static constexpr std::size_t kMaxParameters = 32;       // more: the sequence is ignored
        static constexpr std::size_t kMaxValue = 65535;         // larger values are held at this
        static constexpr std::size_t kMaxIntermediates = 2;
        static constexpr std::size_t kMaxOscBytes = 4096;       // a longer one is ignored
        static constexpr char32_t kReplacement = 0xFFFD;

        // handler outlives the parser.
        explicit VtParser(VtHandler& handler) : handler_(handler) {}

        void feed(std::string_view bytes);

    private:
        enum class State { Ground, Escape, Csi, CsiIgnore, Osc, IgnoredString };

        void ground(unsigned char byte);
        void escape(unsigned char byte);
        void csi(unsigned char byte);
        void addParameterByte(char c);
        void dropCharacter();   // an unfinished UTF-8 character ends here

        VtHandler& handler_;
        State state_ = State::Ground;
        VtSequence sequence_;
        std::string osc_;
        // The UTF-8 character being read.
        char32_t character_ = 0;
        std::size_t missing_ = 0;       // continuation bytes still to come
        unsigned char low_ = 0x80;      // what the next one may be
        unsigned char high_ = 0xBF;
    };
}
