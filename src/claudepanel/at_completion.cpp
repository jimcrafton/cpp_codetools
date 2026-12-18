#include "claudepanel/at_completion.h"

#include <paths/paths.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <filesystem>

namespace claudepanel {

namespace {

std::string lowered(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string utf8(const std::wstring& w) {
    return std::filesystem::path(w).u8string();
}

std::wstring wide(const std::string& s) {
    return std::filesystem::u8path(s).wstring();
}

} // namespace

std::optional<AtCompletion::Query> AtCompletion::at(const std::wstring& text, std::size_t caret) {
    if (caret > text.size()) {
        return std::nullopt;
    }
    std::size_t start = caret;
    while (start > 0 && !std::iswspace(text[start - 1]) && text[start - 1] != L'@') {
        --start;
    }
    if (start == 0 || text[start - 1] != L'@') {
        return std::nullopt;
    }
    --start;
    if (start > 0 && !std::iswspace(text[start - 1])) {
        return std::nullopt;   // an e-mail address, not a mention
    }
    Query q;
    q.start = start;
    q.length = caret - start;
    std::wstring word = text.substr(start + 1, caret - start - 1);
    for (const auto& [prefix, want] : {std::make_pair(std::wstring(L"file:"), Want::File),
                                       std::make_pair(std::wstring(L"symbol:"), Want::Symbol)}) {
        if (word.compare(0, prefix.size(), prefix) == 0) {
            q.want = want;
            word.erase(0, prefix.size());
            break;
        }
    }
    q.word = utf8(word);
    return q;
}

std::vector<AtCompletion::FileItem> AtCompletion::files(const std::string& folder, const std::vector<std::string>& candidates,
                                                        const std::string& word, std::size_t limit) {
    std::vector<FileItem> found;
    if (folder.empty()) {
        return found;
    }
    const paths::CheckedPath root = paths::CheckedPath::check(wide(folder));
    if (!root.isLocal()) {
        return found;
    }
    const std::string needle = lowered(word);
    const std::filesystem::path base(root.target());
    for (const std::string& candidate : candidates) {
        const paths::CheckedPath checked = paths::CheckedPath::check(wide(candidate));
        if (!checked.isLocal() || !paths::isUnder(checked, root)) {
            continue;
        }
        const std::filesystem::path rel = std::filesystem::path(checked.target()).lexically_relative(base);
        const std::string relative = rel.generic_u8string();
        if (relative.empty() || relative.rfind("..", 0) == 0) {
            continue;
        }
        if (!needle.empty() && lowered(relative).find(needle) == std::string::npos) {
            continue;
        }
        found.push_back(FileItem{candidate, relative});
    }
    auto nameStarts = [&needle](const FileItem& f) {
        const std::size_t slash = f.relative.find_last_of('/');
        const std::string name = lowered(slash == std::string::npos ? f.relative : f.relative.substr(slash + 1));
        return !needle.empty() && name.compare(0, needle.size(), needle) == 0;
    };
    std::stable_sort(found.begin(), found.end(), [&](const FileItem& a, const FileItem& b) {
        const bool aStarts = nameStarts(a);
        const bool bStarts = nameStarts(b);
        if (aStarts != bStarts) {
            return aStarts;
        }
        return lowered(a.relative) < lowered(b.relative);
    });
    if (found.size() > limit) {
        found.resize(limit);
    }
    return found;
}

} // namespace claudepanel
