#include "TextEncoding.h"

#include <algorithm>
#include <numeric>

namespace CodeToolsVsix
{
    std::wstring utf8ToWide(const std::string& utf8)
    {
        if (utf8.empty())
        {
            return std::wstring();
        }

        int chars = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (chars <= 0)
        {
            return std::wstring();
        }

        std::wstring result(static_cast<std::size_t>(chars), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), result.data(), chars);
        return result;
    }

    std::string wideToUtf8(const std::wstring& wstr)
    {
        return wideToUtf8(wstr.c_str(), wstr.length());
    }

    std::string wideToUtf8(const wchar_t* wide, std::size_t length)
    {
        if (!wide || length == 0)
        {
            return std::string();
        }

        int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
        if (bytes <= 0)
        {
            return std::string();
        }

        std::string result(static_cast<std::size_t>(bytes), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(length), result.data(), bytes, nullptr, nullptr);
        return result;
    }

    bool utf8OffsetToUtf16(const std::string& utf8, std::size_t byteOffset, std::size_t& utf16Offset)
    {
        if (byteOffset > utf8.size())
        {
            return false;
        }
        std::size_t units = 0;
        std::size_t i = 0;
        while (i < byteOffset)
        {
            const unsigned char lead = static_cast<unsigned char>(utf8[i]);
            std::size_t length = 1;
            std::size_t width = 1;
            if (lead >= 0xF0)
            {
                length = 4;
                width = 2;  // a surrogate pair
            }
            else if (lead >= 0xE0)
            {
                length = 3;
            }
            else if (lead >= 0xC0)
            {
                length = 2;
            }
            i += length;
            units += width;
        }
        if (i != byteOffset)
        {
            return false;  // byteOffset landed inside a multi-byte character
        }
        utf16Offset = units;
        return true;
    }

    namespace
    {
        // How many UTF-8 bytes wide[i] adds: a surrogate pair is 4 (all on its high half), a lone
        // surrogate 3 (WideCharToMultiByte writes U+FFFD for it).
        std::size_t utf8BytesAt(const std::wstring& wide, std::size_t i)
        {
            const wchar_t c = wide[i];
            if (c < 0x80) return 1;
            if (c < 0x800) return 2;
            if (c >= 0xD800 && c <= 0xDBFF)
            {
                return i + 1 < wide.size() && wide[i + 1] >= 0xDC00 && wide[i + 1] <= 0xDFFF ? 4 : 3;
            }
            if (c >= 0xDC00 && c <= 0xDFFF)
            {
                return i > 0 && wide[i - 1] >= 0xD800 && wide[i - 1] <= 0xDBFF ? 0 : 3;
            }
            return 3;
        }
    }

    std::size_t utf8LengthOf(const std::wstring& wide, std::size_t end)
    {
        end = end < wide.size() ? end : wide.size();
        std::size_t bytes = 0;
        for (std::size_t i = 0; i < end; ++i)
        {
            bytes += utf8BytesAt(wide, i);
        }
        return bytes;
    }

    std::vector<std::size_t> utf16OffsetsOf(const std::wstring& wide, const std::vector<std::size_t>& byteOffsets)
    {
        std::vector<std::size_t> order(byteOffsets.size());
        std::iota(order.begin(), order.end(), std::size_t(0));
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return byteOffsets[a] < byteOffsets[b]; });

        std::vector<std::size_t> result(byteOffsets.size(), wide.size());
        std::size_t bytes = 0;   // UTF-8 bytes before unit i
        std::size_t next = 0;
        for (std::size_t i = 0; i < wide.size() && next < order.size(); ++i)
        {
            const std::size_t width = utf8BytesAt(wide, i);
            // A pair's low half (0 bytes) isn't a character boundary.
            while (width != 0 && next < order.size() && byteOffsets[order[next]] <= bytes)
            {
                result[order[next++]] = i;
            }
            bytes += width;
        }
        return result;
    }
}
