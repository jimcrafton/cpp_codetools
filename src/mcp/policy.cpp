#include "mcp/policy.h"

#include <algorithm>
#include <cctype>
#include <vector>

namespace mcp {

const char* policyName(PolicyLevel level) {
    switch (level) {
    case PolicyLevel::ReadOnly:
        return "read-only";
    case PolicyLevel::Standard:
        return "standard";
    case PolicyLevel::Full:
        return "full";
    }
    return "?";
}

bool parsePolicy(const std::string& text, PolicyLevel& level) {
    std::string lower = text;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "read-only" || lower == "readonly") {
        level = PolicyLevel::ReadOnly;
    } else if (lower == "standard") {
        level = PolicyLevel::Standard;
    } else if (lower == "full") {
        level = PolicyLevel::Full;
    } else {
        return false;
    }
    return true;
}

bool localSymbolPath(const std::string& symbolPath)
{
    const auto trim = [](std::string text) {
        const std::size_t first = text.find_first_not_of(" \t");
        const std::size_t last = text.find_last_not_of(" \t");
        return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
    };
    const auto split = [](const std::string& text, char separator) {
        std::vector<std::string> parts;
        std::size_t start = 0;
        for (std::size_t at = text.find(separator); at != std::string::npos; at = text.find(separator, start))
        {
            parts.push_back(text.substr(start, at - start));
            start = at + 1;
        }
        parts.push_back(text.substr(start));
        return parts;
    };
    const auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };
    // C:\folder or C:/folder; not \\server, \\?\, a URL or a relative path.
    const auto localFolder = [](const std::string& text) {
        return text.size() >= 3 && std::isalpha(static_cast<unsigned char>(text[0])) && text[1] == ':' && (text[2] == '\\' || text[2] == '/') &&
               text.find("://") == std::string::npos;
    };
    const auto microsoftServer = [&lower](std::string text) {
        text = lower(text);
        while (!text.empty() && text.back() == '/')
        {
            text.pop_back();
        }
        return text == "https://msdl.microsoft.com/download/symbols";
    };
    for (const std::string& raw : split(symbolPath, ';'))
    {
        const std::string element = trim(raw);
        if (element.empty())
        {
            continue;
        }
        if (element.find('*') == std::string::npos)
        {
            if (!localFolder(element))
            {
                return false;
            }
            continue;
        }
        const std::vector<std::string> parts = split(element, '*');
        const std::string kind = lower(trim(parts.front()));
        if (kind != "srv" && kind != "cache")
        {
            return false;
        }
        for (std::size_t i = 1; i < parts.size(); ++i)
        {
            const std::string part = trim(parts[i]);
            if (!part.empty() && !localFolder(part) && !microsoftServer(part))
            {
                return false;
            }
        }
    }
    return true;
}

} // namespace mcp
