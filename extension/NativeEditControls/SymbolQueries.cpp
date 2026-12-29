#include "SymbolQueries.h"

#include <newui/utils.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>

namespace CodeToolsVsix
{
    namespace
    {
        bool isContinuation(char c)
        {
            return (static_cast<unsigned char>(c) & 0xC0) == 0x80;
        }

        bool isNameChar(char c)
        {
            return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || static_cast<unsigned char>(c) >= 0x80;
        }
    }

    const char* useKindName(UseKind kind)
    {
        switch (kind) {
        case UseKind::Declaration: return "declaration";
        case UseKind::Definition: return "definition";
        case UseKind::Override: return "override";
        case UseKind::Implements: return "implements";
        case UseKind::Read: return "read";
        case UseKind::Write: return "write";
        case UseKind::Call: return "call";
        case UseKind::Send: return "send";
        case UseKind::TypeUse: return "type use";
        case UseKind::Import: return "import";
        case UseKind::Match: return "match";
        case UseKind::Other: break;
        }
        return "other";
    }

    UseKind useKindOf(const std::string& bobKind)
    {
        static const std::map<std::string, UseKind> kinds = {
            { "declaration", UseKind::Declaration }, { "read", UseKind::Read }, { "write", UseKind::Write },
            { "send", UseKind::Send }, { "override", UseKind::Override }, { "implements", UseKind::Implements },
            { "typeUse", UseKind::TypeUse }, { "import", UseKind::Import },
        };
        const auto found = kinds.find(bobKind);
        return found != kinds.end() ? found->second : UseKind::Other;
    }

    std::size_t SymbolReferences::fileCount() const
    {
        std::set<std::string> files;
        for (const SymbolUsePlace& use : uses) {
            files.insert(use.file);
        }
        return files.size();
    }

    std::string RenameRefusal::text() const
    {
        std::string out = message + (code.empty() ? "" : " [" + code + "]");
        if (!file.empty()) {
            out += " (" + std::filesystem::u8path(file).filename().u8string() + (line > 0 ? ":" + std::to_string(line) : "") + ")";
        }
        return out;
    }

    SymbolReferences SymbolRename::preview() const
    {
        SymbolReferences out;
        out.name = oldName + " to " + newName;
        out.uses = changes;
        out.notSearched = notes;
        return out;
    }

    void describeUse(SymbolUsePlace& use, const std::string& text, const std::vector<std::pair<std::size_t, std::size_t>>& parts)
    {
        const std::size_t at = use.offset < text.size() ? use.offset : text.size();
        std::size_t start = at;
        while (start > 0 && text[start - 1] != '\n') {
            --start;
        }
        std::size_t end = text.find_first_of("\r\n", at);
        end = end == std::string::npos ? text.size() : end;
        use.line = 1 + static_cast<std::size_t>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(start), '\n'));
        use.column = 1;
        for (std::size_t i = start; i < at; ++i) {
            use.column += isContinuation(text[i]) ? 0 : 1;
        }
        std::size_t first = start;
        while (first < at && (text[first] == ' ' || text[first] == '\t')) {
            ++first;
        }
        use.lineText = text.substr(first, end - first);
        use.marks.clear();
        const std::vector<std::pair<std::size_t, std::size_t>> own{ { use.offset, use.length } };
        for (const auto& part : parts.empty() ? own : parts) {
            if (part.second > 0 && part.first >= first && part.first + part.second <= end) {
                use.marks.push_back({ part.first - first, part.second });
            }
        }
    }

    void sortUses(std::vector<SymbolUsePlace>& uses)
    {
        std::stable_sort(uses.begin(), uses.end(), [](const SymbolUsePlace& a, const SymbolUsePlace& b) {
            return a.file != b.file ? a.file < b.file : a.offset < b.offset;
        });
        uses.erase(std::unique(uses.begin(), uses.end(), [](const SymbolUsePlace& a, const SymbolUsePlace& b) {
            return a.file == b.file && a.offset == b.offset;
        }), uses.end());
    }

    bool readFileText(const std::string& path, std::string& text)
    {
        std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
        if (!in) {
            return false;
        }
        text.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) {
            text.erase(0, 3);
        }
        return true;
    }

    std::size_t byteOffsetOf(const std::string& text, std::size_t line, std::size_t column)
    {
        std::size_t at = 0;
        for (std::size_t l = 1; l < line; ++l) {
            at = text.find('\n', at);
            if (at == std::string::npos) {
                return std::string::npos;
            }
            ++at;
        }
        for (std::size_t c = 1; c < column; ++c) {
            if (at >= text.size() || text[at] == '\n') {
                return std::string::npos;
            }
            ++at;
            while (at < text.size() && isContinuation(text[at])) {
                ++at;
            }
        }
        return at;
    }

    std::size_t findName(const std::string& text, const std::string& name, std::size_t line)
    {
        const std::vector<std::size_t> found = findNames(text, name, line, 1);
        return found.empty() ? std::string::npos : found.front();
    }

    std::vector<std::size_t> findNames(const std::string& text, const std::string& name, std::size_t line, std::size_t limit)
    {
        std::vector<std::size_t> out;
        const std::size_t from = line > 0 ? byteOffsetOf(text, line, 1) : 0;
        if (from == std::string::npos || name.empty()) {
            return out;
        }
        const std::size_t newline = line > 0 ? text.find('\n', from) : std::string::npos;
        const std::size_t end = newline == std::string::npos ? text.size() : newline;
        for (std::size_t at = text.find(name, from); at != std::string::npos && at + name.size() <= end && out.size() < limit;
             at = text.find(name, at + 1)) {
            const bool starts = at == 0 || !isNameChar(text[at - 1]) || !isNameChar(name.front());
            const bool ends = at + name.size() == text.size() || !isNameChar(text[at + name.size()]) || !isNameChar(name.back());
            if (starts && ends) {
                out.push_back(at);
            }
        }
        return out;
    }
}
