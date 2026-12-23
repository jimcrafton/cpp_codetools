#include "VtParser.h"

namespace codetools
{
    namespace
    {
        constexpr unsigned char kCancel = 0x18;       // CAN
        constexpr unsigned char kSubstitute = 0x1A;   // SUB
        constexpr unsigned char kEscape = 0x1B;
        constexpr unsigned char kBell = 0x07;
        constexpr unsigned char kDelete = 0x7F;
    }

    std::size_t VtSequence::value(std::size_t i, std::size_t fallback) const
    {
        return i < parameters.size() && parameters[i].given ? parameters[i].value : fallback;
    }

    std::size_t VtSequence::count(std::size_t i) const
    {
        const std::size_t n = value(i, 1);
        return n == 0 ? 1 : n;
    }

    void VtParser::feed(std::string_view bytes)
    {
        for (char c : bytes)
        {
            const unsigned char byte = static_cast<unsigned char>(c);
            if (byte == kEscape)
            {
                // Also what ends an OSC: its ESC \ is the ESC here and an escape sequence nobody handles.
                dropCharacter();
                if (state_ == State::Osc && osc_.size() <= kMaxOscBytes)
                {
                    handler_.osc(osc_);
                }
                state_ = State::Escape;
                sequence_ = VtSequence();
                continue;
            }
            if (byte == kCancel || byte == kSubstitute)
            {
                dropCharacter();
                state_ = State::Ground;
                continue;
            }
            switch (state_)
            {
            case State::Ground:
                ground(byte);
                break;
            case State::Escape:
                escape(byte);
                break;
            case State::Csi:
            case State::CsiIgnore:
                csi(byte);
                break;
            case State::Osc:
                if (byte == kBell)
                {
                    if (osc_.size() <= kMaxOscBytes)
                    {
                        handler_.osc(osc_);
                    }
                    state_ = State::Ground;
                }
                else if (byte >= 0x20 && osc_.size() <= kMaxOscBytes)   // one past the limit marks it as too long
                {
                    osc_ += c;
                }
                break;
            case State::IgnoredString:   // until its ESC \.
                break;
            }
        }
    }

    void VtParser::dropCharacter()
    {
        if (missing_ > 0)
        {
            missing_ = 0;
            handler_.print(kReplacement);
        }
    }

    void VtParser::ground(unsigned char byte)
    {
        if (missing_ > 0)
        {
            if (byte >= low_ && byte <= high_)
            {
                character_ = (character_ << 6) | (byte & 0x3Fu);
                low_ = 0x80;
                high_ = 0xBF;
                --missing_;
                if (missing_ == 0 && character_ >= 0xA0)   // U+0080 to U+009F are controls: not acted on, not drawn
                {
                    handler_.print(character_);
                }
                return;
            }
            dropCharacter();   // and this byte starts afresh
        }
        if (byte < 0x20)
        {
            handler_.control(static_cast<char>(byte));
        }
        else if (byte < kDelete)
        {
            handler_.print(byte);
        }
        else if (byte == kDelete)
        {
            return;
        }
        else if (byte < 0xC2 || byte > 0xF4)
        {
            handler_.print(kReplacement);
        }
        else
        {
            missing_ = byte >= 0xF0 ? 3 : byte >= 0xE0 ? 2 : 1;
            character_ = byte & (0x3Fu >> missing_);
            // No overlong forms, no surrogates, nothing past U+10FFFF (Unicode's table 3-7).
            low_ = byte == 0xE0 ? 0xA0 : byte == 0xF0 ? 0x90 : 0x80;
            high_ = byte == 0xED ? 0x9F : byte == 0xF4 ? 0x8F : 0xBF;
        }
    }

    void VtParser::escape(unsigned char byte)
    {
        if (byte < 0x20)
        {
            handler_.control(static_cast<char>(byte));
            return;
        }
        if (byte < 0x30)
        {
            if (sequence_.intermediates.size() <= kMaxIntermediates)
            {
                sequence_.intermediates += static_cast<char>(byte);
            }
            return;
        }
        if (byte == kDelete)
        {
            return;
        }
        state_ = State::Ground;
        if (byte > kDelete)
        {
            ground(byte);
            return;
        }
        if (sequence_.intermediates.empty())
        {
            switch (byte)
            {
            case '[':
                state_ = State::Csi;
                return;
            case ']':
                state_ = State::Osc;
                osc_.clear();
                return;
            case 'P':   // DCS, SOS, PM, APC
            case 'X':
            case '^':
            case '_':
                state_ = State::IgnoredString;
                return;
            default:
                break;
            }
        }
        if (sequence_.intermediates.size() <= kMaxIntermediates)
        {
            handler_.escape(sequence_.intermediates, static_cast<char>(byte));
        }
    }

    void VtParser::csi(unsigned char byte)
    {
        const char c = static_cast<char>(byte);
        if (byte < 0x20)
        {
            handler_.control(c);   // acted on in the middle of a sequence, as a DEC terminal does
        }
        else if (byte < 0x30)
        {
            sequence_.intermediates += c;
            if (sequence_.intermediates.size() > kMaxIntermediates)
            {
                state_ = State::CsiIgnore;
                sequence_.intermediates.clear();
            }
        }
        else if (byte < 0x40)
        {
            if (!sequence_.intermediates.empty())
            {
                state_ = State::CsiIgnore;
            }
            else if (byte >= '<')
            {
                if (sequence_.prefix != 0 || !sequence_.parameters.empty())
                {
                    state_ = State::CsiIgnore;
                }
                sequence_.prefix = c;
            }
            else
            {
                addParameterByte(c);
            }
        }
        else if (byte < kDelete)
        {
            const bool ignored = state_ == State::CsiIgnore;
            state_ = State::Ground;
            sequence_.final = c;
            if (!ignored)
            {
                handler_.csi(sequence_);
            }
        }
        else if (byte > kDelete)
        {
            state_ = State::Ground;   // not a sequence after all
            ground(byte);
        }
    }

    void VtParser::addParameterByte(char c)
    {
        std::vector<VtParameter>& parameters = sequence_.parameters;
        if (parameters.empty())
        {
            parameters.emplace_back();
        }
        if (c == ';' || c == ':')
        {
            if (parameters.size() == kMaxParameters)
            {
                state_ = State::CsiIgnore;
                return;
            }
            parameters.emplace_back();
            parameters.back().sub = c == ':';
            return;
        }
        VtParameter& last = parameters.back();
        last.given = true;
        last.value = last.value * 10 + static_cast<std::size_t>(c - '0');
        if (last.value > kMaxValue)
        {
            last.value = kMaxValue;
        }
    }
}
