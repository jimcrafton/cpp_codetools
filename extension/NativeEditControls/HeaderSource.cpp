#include "HeaderSource.h"

#include <cpptools/projectindex.h>
#include <newui/utils.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <set>

namespace CodeToolsVsix
{
    namespace
    {
        std::string keyOf(const std::string& path)
        {
            return newui::toLowerCase(cpptools::ProjectIndex::normalizePath(path));
        }

        std::string extensionOf(const std::string& path)
        {
            return newui::toLowerCase(std::filesystem::u8path(path).extension().u8string());
        }

        std::string stemOf(const std::string& key)
        {
            return std::filesystem::u8path(key).stem().u8string();
        }

        std::string folderOf(const std::string& key)
        {
            return std::filesystem::u8path(key).parent_path().u8string();
        }

        struct Paired
        {
            std::string path;
            std::size_t count = 0;   // of the declarations paired
        };

        // The files of the other kind that have the other half of the file's declarations, most first; `total`: how many could.
        std::vector<Paired> pairedWith(const std::string& path, bool header, const cpptools::IndexSnapshot& index, std::size_t& total)
        {
            std::set<std::string> wanted;
            std::set<std::string> defined;
            for (const cpptools::IndexedSymbol& symbol : index.symbolsIn(path))
            {
                if (symbol.kind != cpptools::SymbolKind::Namespace)
                {
                    (symbol.isDefinition ? defined : wanted).insert(symbol.usr);
                }
            }
            if (header)
            {
                for (const std::string& usr : defined)
                {
                    wanted.erase(usr);
                }
            }
            else
            {
                wanted.swap(defined);
            }
            std::vector<Paired> found;
            std::set<std::string> matched;
            for (const std::string& file : index.files())
            {
                const cpptools::IndexedFile* other = (header ? isCppSource(file) : isCppHeader(file)) ? index.file(file) : nullptr;
                std::set<std::string> there;
                for (std::size_t i = 0; other != nullptr && i < other->symbols.size(); ++i)
                {
                    const cpptools::IndexedSymbol& symbol = other->symbols[i];
                    if (symbol.isDefinition == header && wanted.count(symbol.usr) != 0)
                    {
                        there.insert(symbol.usr);
                    }
                }
                if (!there.empty())
                {
                    found.push_back({ file, there.size() });
                    matched.insert(there.begin(), there.end());
                }
            }
            // Of what no other file has a half of (a field, a static function) nothing can be said.
            total = matched.size();
            std::stable_sort(found.begin(), found.end(), [](const Paired& a, const Paired& b) { return a.count > b.count; });
            return found;
        }
    }

    bool isCppHeader(const std::string& path)
    {
        static const std::set<std::string> extensions{ ".h", ".hpp", ".hh", ".hxx", ".h++" };
        return extensions.count(extensionOf(path)) != 0;
    }

    bool isCppSource(const std::string& path)
    {
        static const std::set<std::string> extensions{ ".cpp", ".cc", ".cxx", ".c++", ".c" };
        return extensions.count(extensionOf(path)) != 0;
    }

    Counterparts counterpartsOf(const std::string& path, const std::vector<std::string>& files, const cpptools::IndexSnapshot* index)
    {
        Counterparts result;
        const bool header = isCppHeader(path);
        if (!header && !isCppSource(path))
        {
            return result;
        }
        const std::string self = keyOf(path);
        std::map<std::string, std::string> named;   // by key: once each
        for (const std::string& file : files)
        {
            const std::string key = keyOf(file);
            if (key != self && (header ? isCppSource(key) : isCppHeader(key)) && stemOf(key) == stemOf(self))
            {
                named.emplace(key, cpptools::ProjectIndex::normalizePath(file));
            }
        }
        std::size_t total = 0;
        const std::vector<Paired> paired = index != nullptr ? pairedWith(path, header, *index, total) : std::vector<Paired>();
        const bool most = !paired.empty() && paired.front().count * 2 > total;
        const auto add = [&result](const std::string& file) {
            const auto same = [&file](const std::string& there) { return keyOf(there) == keyOf(file); };
            if (std::none_of(result.files.begin(), result.files.end(), same))
            {
                result.files.push_back(file);
            }
        };

        if (header && most)
        {
            return { { paired.front().path }, true };
        }
        if (!header && named.size() > 1)
        {
            std::vector<std::string> included;
            if (const cpptools::IndexedFile* indexed = index != nullptr ? index->file(path) : nullptr)
            {
                for (const cpptools::IncludeEdge& edge : indexed->includes)
                {
                    const auto it = named.find(keyOf(edge.included));
                    if (it != named.end() && std::find(included.begin(), included.end(), it->second) == included.end())
                    {
                        included.push_back(it->second);
                    }
                }
            }
            if (included.size() == 1)
            {
                return { included, true };
            }
        }
        // Beside it first.
        std::size_t beside = 0;
        for (const bool here : { true, false })
        {
            for (const auto& [key, file] : named)
            {
                if ((folderOf(key) == folderOf(self)) == here)
                {
                    beside += here ? 1 : 0;
                    add(file);
                }
            }
        }
        if (named.empty() || header)
        {
            for (const Paired& other : paired)
            {
                add(other.path);
            }
        }
        result.certain = result.files.size() == 1 || (!header && beside == 1) || (named.empty() && most);
        return result;
    }
}
