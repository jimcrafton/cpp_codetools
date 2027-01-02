#include "hostfiles.h"

#include <cstddef>
#include <stdexcept>

#include <windows.h>

namespace remote {

bool windowsName(const std::string& part) {
    if (part.empty() || part.find_first_of("\\:*?\"<>|") != std::string::npos || part.back() == '.' || part.back() == ' ') {
        return false;
    }
    for (const char c : part) {
        if (static_cast<unsigned char>(c) < ' ') {
            return false;
        }
    }
    // A device, whatever follows a dot; spaces before the dot don't count.
    std::string name = part.substr(0, part.find('.'));
    name.erase(name.find_last_not_of(' ') + 1);
    for (char& c : name) {
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }
    for (const char* device : {"con", "prn", "aux", "nul", "conin$", "conout$"}) {
        if (name == device) {
            return false;
        }
    }
    const std::string port = name.substr(0, 3);
    if (port != "com" && port != "lpt") {
        return true;
    }
    const std::string number = name.substr(3);
    // Superscript 1, 2 and 3 in UTF-8: Windows takes them for the digits.
    return !(number.size() == 1 && number[0] >= '0' && number[0] <= '9') && number != "\xC2\xB9" && number != "\xC2\xB2" && number != "\xC2\xB3";
}

std::string foldedName(const std::string& name) {
    if (name.empty()) {
        return {};
    }
    const int size = static_cast<int>(name.size());
    std::wstring wide(name.size(), L'\0');   // never more units than bytes
    wide.resize(static_cast<std::size_t>(::MultiByteToWideChar(CP_UTF8, 0, name.data(), size, wide.data(), size)));
    for (wchar_t& unit : wide) {
        if (unit < 0x80) {
            unit = unit >= L'a' && unit <= L'z' ? static_cast<wchar_t>(unit - L'a' + L'A') : unit;
            continue;
        }
        // Without LCMAP_LINGUISTIC_CASING these are the file system's rules. Each unit alone: NTFS knows no surrogate pairs.
        wchar_t upper = unit;
        if (::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, &unit, 1, &upper, 1, nullptr, nullptr, 0) != 1) {
            throw std::runtime_error("remote::foldedName: a name can't be folded");
        }
        unit = upper;
    }
    std::string out(wide.size() * 3, '\0');
    out.resize(static_cast<std::size_t>(::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr)));
    return out;
}

} // namespace remote
