#include "FileSearch.h"

#include <newui/utils.h>
#include <paths/paths.h>

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <set>

namespace codetools
{
    namespace fs = std::filesystem;

    namespace
    {
        char lowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

        std::string loweredAscii(std::string text)
        {
            for (char& c : text)
            {
                c = lowerAscii(c);
            }
            return text;
        }

        bool isTail(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

        // The bytes of UTF-8 a UTF-16 unit takes; a pair's 4 count with its first half.
        std::size_t bytesOf(const std::wstring& text, std::size_t at)
        {
            const unsigned c = static_cast<unsigned>(text[at]);
            if (c >= 0xDC00 && c < 0xE000)
            {
                return 0;
            }
            return c < 0x80 ? 1 : c < 0x800 ? 2 : c >= 0xD800 && c < 0xDC00 ? 4 : 3;
        }

        // The character that starts at `at`.
        wchar_t characterAt(const std::string& text, std::size_t at)
        {
            std::size_t end = at + 1;
            while (end < text.size() && isTail(text[end]))
            {
                ++end;
            }
            const std::wstring wide = newui::utf8ToWide(text.substr(at, end - at));
            return wide.size() == 1 ? wide.front() : L'\0';
        }
    }

    // ---- GlobFilter

    GlobFilter::GlobFilter(const std::string& patterns)
    {
        std::string part;
        const auto add = [&]() {
            const std::size_t from = part.find_first_not_of(" \t");
            const std::size_t to = part.find_last_not_of(" \t");
            std::string pattern = from == std::string::npos ? std::string() : newui::toLowerCase(part.substr(from, to - from + 1));
            part.clear();
            std::vector<std::string>* list = &only_;
            if (!pattern.empty() && pattern.front() == '!')
            {
                list = &leaveOut_;
                pattern.erase(0, 1);
            }
            std::replace(pattern.begin(), pattern.end(), '\\', '/');
            if (pattern.compare(0, 2, "./") == 0)
            {
                pattern.erase(0, 2);
            }
            if (!pattern.empty() && pattern.front() == '/')
            {
                pattern.erase(0, 1);
            }
            if (!pattern.empty() && pattern.back() == '/')
            {
                pattern += "**";   // a folder: all in it
            }
            if (!pattern.empty())
            {
                list->push_back(pattern);
            }
        };
        for (const char c : patterns)
        {
            if (c == ';' || c == ',')
            {
                add();
            }
            else
            {
                part += c;
            }
        }
        add();
    }

    bool GlobFilter::matches(const std::string& pattern, const std::string& text)
    {
        // Back to the last star when what follows it doesn't fit; a ** may take slashes.
        std::size_t p = 0;
        std::size_t t = 0;
        std::size_t star = std::string::npos;
        std::size_t starText = 0;
        std::size_t deep = std::string::npos;
        std::size_t deepText = 0;
        while (t < text.size() || p < pattern.size())
        {
            if (p < pattern.size() && pattern[p] == '*')
            {
                if (p + 1 < pattern.size() && pattern[p + 1] == '*')
                {
                    p += 2;
                    if (p < pattern.size() && pattern[p] == '/' && (t == 0 || text[t - 1] == '/'))
                    {
                        ++p;   // "**/x" is x here too
                    }
                    deep = p;
                    deepText = t;
                    star = std::string::npos;
                    continue;
                }
                star = ++p;
                starText = t;
                continue;
            }
            if (p < pattern.size() && t < text.size() && (pattern[p] == text[t] || (pattern[p] == '?' && text[t] != '/')))
            {
                ++p;
                ++t;
                continue;
            }
            if (star != std::string::npos && starText < text.size() && text[starText] != '/')
            {
                p = star;
                t = ++starText;
                continue;
            }
            if (deep != std::string::npos && deepText < text.size())
            {
                star = std::string::npos;
                p = deep;
                ++deepText;
                if (deep >= 1 && pattern[deep - 1] == '/')
                {
                    // Only from the start of a name.
                    while (deepText < text.size() && text[deepText - 1] != '/')
                    {
                        ++deepText;
                    }
                }
                t = deepText;
                continue;
            }
            return false;
        }
        return true;
    }

    bool GlobFilter::named(const std::string& pattern, const std::string& path)
    {
        if (pattern.find('/') != std::string::npos)
        {
            return matches(pattern, path);
        }
        const std::size_t slash = path.rfind('/');
        return matches(pattern, slash == std::string::npos ? path : path.substr(slash + 1));
    }

    bool GlobFilter::accepts(const std::string& path) const
    {
        const std::string lower = newui::toLowerCase(path);
        const auto fits = [&lower](const std::string& pattern) { return named(pattern, lower); };
        return (only_.empty() || std::any_of(only_.begin(), only_.end(), fits)) && std::none_of(leaveOut_.begin(), leaveOut_.end(), fits);
    }

    bool GlobFilter::leavesOutFolder(const std::string& path) const
    {
        const std::string lower = newui::toLowerCase(path);
        for (const std::string& pattern : leaveOut_)
        {
            const bool all = pattern.size() > 3 && pattern.compare(pattern.size() - 3, 3, "/**") == 0;
            if (all ? matches(pattern.substr(0, pattern.size() - 3), lower) : pattern.find('*') == std::string::npos && named(pattern, lower))
            {
                return true;
            }
        }
        return false;
    }

    // ---- TextMatcher

    bool TextMatcher::isWord(wchar_t c)
    {
        return c == L'_' || std::iswalnum(static_cast<wint_t>(c)) != 0;   // as the editor's find
    }

    std::wstring TextMatcher::folded(const std::wstring& text)
    {
        std::wstring lower = newui::utf8ToWide(newui::toLowerCase(newui::wideToUtf8(text)));
        return lower.size() == text.size() ? lower : text;
    }

    bool TextMatcher::wordEnds(const std::string& text, std::size_t from, std::size_t to)
    {
        if (from > 0)
        {
            std::size_t before = from - 1;
            while (before > 0 && isTail(text[before]))
            {
                --before;
            }
            if (isWord(characterAt(text, before)))
            {
                return false;
            }
        }
        return to >= text.size() || !isWord(characterAt(text, to));
    }

    bool TextMatcher::set(const Options& options, std::string& error)
    {
        options_ = options;
        regex_.reset();
        if (options.text.empty())
        {
            error = "nothing to search for";
            return false;
        }
        if (options.regex)
        {
            try
            {
                auto flags = std::regex_constants::ECMAScript | std::regex_constants::optimize;
                if (!options.matchCase)
                {
                    flags |= std::regex_constants::icase;
                }
                regex_.emplace(newui::utf8ToWide(options.text), flags);
            }
            catch (const std::regex_error& e)
            {
                error = std::string("not a regular expression: ") + e.what();
                return false;
            }
        }
        const bool ascii = std::all_of(options.text.begin(), options.text.end(), [](char c) { return (static_cast<unsigned char>(c) & 0x80) == 0; });
        wide_ = options.regex || (!ascii && !options.matchCase);
        plain_ = options.matchCase ? options.text : loweredAscii(options.text);
        wideText_ = folded(newui::utf8ToWide(options.text));
        return true;
    }

    std::vector<TextMatcher::Place> TextMatcher::find(const std::string& text, std::size_t limit) const
    {
        std::vector<Place> out;
        if (wide_)
        {
            findWide(text, limit, out);
        }
        else
        {
            findPlain(text, limit, out);
        }
        return out;
    }

    void TextMatcher::findPlain(const std::string& text, std::size_t limit, std::vector<Place>& out) const
    {
        const std::size_t size = plain_.size();
        if (size == 0 || size > text.size())
        {
            return;
        }
        // The next place of the first character, in either case: memchr is what makes a big folder quick.
        const char* const start = text.data();
        const char* const end = start + text.size();
        const char low = plain_.front();
        const char high = !options_.matchCase && low >= 'a' && low <= 'z' ? static_cast<char>(low - 'a' + 'A') : low;
        const auto seek = [end](const char* from, char c) {
            const void* found = from < end ? std::memchr(from, c, static_cast<std::size_t>(end - from)) : nullptr;
            return found != nullptr ? static_cast<const char*>(found) : end;
        };
        const char* nextLow = seek(start, low);
        const char* nextHigh = high == low ? end : seek(start, high);
        while (out.size() < limit)
        {
            const bool isLow = nextLow <= nextHigh;
            const char* at = isLow ? nextLow : nextHigh;
            if (static_cast<std::size_t>(end - at) < size)
            {
                return;
            }
            std::size_t same = 1;
            while (same < size && (options_.matchCase ? at[same] : lowerAscii(at[same])) == plain_[same])
            {
                ++same;
            }
            const std::size_t offset = static_cast<std::size_t>(at - start);
            const char* next = at + 1;
            if (same == size && (!options_.wholeWord || wordEnds(text, offset, offset + size)))
            {
                out.push_back(Place{ offset, size });
                next = at + size;
            }
            nextLow = nextLow < next ? seek(next, low) : nextLow;
            nextHigh = nextHigh < next ? seek(next, high) : nextHigh;
        }
    }

    void TextMatcher::findWide(const std::string& text, std::size_t limit, std::vector<Place>& out) const
    {
        std::size_t start = 0;
        while (start < text.size() && out.size() < limit)
        {
            std::size_t end = text.find('\n', start);
            end = end == std::string::npos ? text.size() : end;
            const std::size_t next = end + 1;
            if (end > start && text[end - 1] == '\r')
            {
                --end;
            }
            const std::string bytes = text.substr(start, end - start);
            const std::wstring line = newui::utf8ToWide(bytes);
            std::size_t unit = 0;      // where byte is
            std::size_t byte = start;
            const auto add = [&](std::size_t at, std::size_t length) {
                const auto to = [&](std::size_t wanted) {
                    for (; unit < wanted; ++unit)
                    {
                        byte += bytesOf(line, unit);
                    }
                    return byte;
                };
                const std::size_t from = to(at);
                const std::size_t past = to(at + length);
                if (past <= end && past > from && (!options_.wholeWord || wordEnds(text, from, past)))
                {
                    out.push_back(Place{ from, past - from });
                }
            };
            if (regex_)
            {
                for (std::wsregex_iterator it(line.begin(), line.end(), *regex_), last; it != last && out.size() < limit; ++it)
                {
                    if (it->length(0) > 0)
                    {
                        add(static_cast<std::size_t>(it->position(0)), static_cast<std::size_t>(it->length(0)));
                    }
                }
            }
            else
            {
                const std::wstring lower = folded(line);
                for (std::size_t at = lower.find(wideText_); at != std::wstring::npos && out.size() < limit; at = lower.find(wideText_, at + wideText_.size()))
                {
                    add(at, wideText_.size());
                }
            }
            start = next;
        }
    }

    std::string TextMatcher::replacement(const std::string& text, const Place& place, const std::string& with) const
    {
        if (!regex_)
        {
            return with;
        }
        // Matched again in its whole line, for what is around it (^, \b).
        const std::size_t before = place.offset == 0 ? std::string::npos : text.rfind('\n', place.offset - 1);
        const std::size_t start = before == std::string::npos ? 0 : before + 1;
        std::size_t end = text.find('\n', place.offset);
        end = end == std::string::npos ? text.size() : end;
        if (end > start && text[end - 1] == '\r')
        {
            --end;
        }
        const std::wstring line = newui::utf8ToWide(text.substr(start, end - start));
        const std::ptrdiff_t at = static_cast<std::ptrdiff_t>(newui::utf8ToWide(text.substr(start, place.offset - start)).size());
        for (std::wsregex_iterator it(line.begin(), line.end(), *regex_), last; it != last; ++it)
        {
            if (it->position(0) == at)
            {
                return newui::wideToUtf8(it->format(newui::utf8ToWide(with)));
            }
        }
        return with;
    }

    // ---- FileSearch

    std::string FileSearch::keyOf(const std::string& path)
    {
        return newui::toLowerCase(newui::normalizePath(path));
    }

    std::string FileSearch::valid(std::string text)
    {
        for (std::size_t i = 0; i < text.size();)
        {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            const std::size_t length = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
            bool good = length > 0 && i + length <= text.size();
            for (std::size_t k = 1; good && k < length; ++k)
            {
                good = isTail(text[i + k]);
            }
            if (!good)
            {
                text[i] = '?';
            }
            i += good ? length : 1;
        }
        return text;
    }

    void FileSearch::describe(const std::string& text, Match& match)
    {
        const std::size_t before = match.offset == 0 ? std::string::npos : text.rfind('\n', match.offset - 1);
        const std::size_t lineStart = before == std::string::npos ? 0 : before + 1;
        std::size_t end = text.find('\n', match.offset);
        end = end == std::string::npos ? text.size() : end;
        if (end > lineStart && text[end - 1] == '\r')
        {
            --end;
        }
        match.column = 1;
        for (std::size_t i = lineStart; i < match.offset; ++i)
        {
            match.column += isTail(text[i]) ? 0 : 1;
        }
        std::size_t start = lineStart;
        while (start < match.offset && (text[start] == ' ' || text[start] == '\t'))
        {
            ++start;
        }
        if (match.offset - start > kMaxLine / 2)
        {
            start = match.offset - kMaxLine / 2;
            while (start < match.offset && isTail(text[start]))
            {
                ++start;
            }
        }
        if (end - start > kMaxLine)
        {
            end = start + kMaxLine;
            while (end > start && isTail(text[end]))
            {
                --end;
            }
        }
        match.lineText = valid(text.substr(start, end - start));
        match.markAt = match.offset - start;
        const std::size_t room = match.markAt < match.lineText.size() ? match.lineText.size() - match.markAt : 0;
        match.markLength = match.length < room ? match.length : room;
    }

    std::string FileSearch::Progress::skipped(std::uint64_t maxBytes) const
    {
        std::string out;
        const auto add = [&out](std::size_t count, const std::string& what) {
            if (count > 0)
            {
                out += (out.empty() ? "" : ", ") + std::to_string(count) + " " + what;
            }
        };
        add(binary, "binary");
        add(tooLarge, "over " + (maxBytes >= 1024 * 1024 ? std::to_string(maxBytes / (1024 * 1024)) + " MB" : std::to_string(maxBytes) + " bytes"));
        add(links, links == 1 ? "link" : "links");
        add(unreadable, "unreadable");
        add(tooHard, "too hard for the expression");
        return out;
    }

    namespace
    {
        // The folder's files a search looks at, in name order, a folder's own before those of the folders in it. Never
        // follows a link or a junction. `file` returns false to stop.
        class Walk
        {
        public:
            using FileHandler = std::function<bool(const fs::path& path, const std::string& relative)>;

            Walk(const FileSearch::Query& query, const std::atomic<bool>& cancel, FileHandler file)
                : query_(query), globs_(query.globs), cancel_(cancel), file_(std::move(file))
            {
            }

            void run() { folder(fs::u8path(query_.folder), std::string()); }
            std::size_t links() const { return links_; }

        private:
            bool skipped(const std::string& name, bool isFolder) const
            {
                return name.empty() || name.front() == '.' || (query_.skips && query_.skips(name, isFolder));
            }

            bool folder(const fs::path& path, const std::string& relative)
            {
                std::map<std::string, std::pair<std::string, fs::path>> files;     // by name, lower case
                std::map<std::string, std::pair<std::string, fs::path>> folders;
                std::error_code ec;
                for (fs::directory_iterator it(path, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
                {
                    if (cancel_.load())
                    {
                        return false;
                    }
                    std::error_code statusError;
                    const fs::file_status status = it->symlink_status(statusError);
                    const std::string name = it->path().filename().u8string();
                    // Neither read nor followed: it may lead out of the folder, or to another computer.
                    const bool link = !statusError && status.type() != fs::file_type::regular && status.type() != fs::file_type::directory;
                    const bool isFolder = status.type() == fs::file_type::directory;
                    if (statusError || skipped(name, isFolder || link))
                    {
                        continue;
                    }
                    if (link)
                    {
                        ++links_;
                        continue;
                    }
                    (isFolder ? folders : files)[newui::toLowerCase(name) + '\n' + name] = { name, it->path() };
                }
                for (const auto& [key, entry] : files)
                {
                    const std::string inner = relative + entry.first;
                    if (globs_.accepts(inner) && (cancel_.load() || !file_(entry.second, inner)))
                    {
                        return false;
                    }
                }
                for (const auto& [key, entry] : folders)
                {
                    const std::string inner = relative + entry.first;
                    if (!globs_.leavesOutFolder(inner) && !folder(entry.second, inner + "/"))
                    {
                        return false;
                    }
                }
                return true;
            }

            const FileSearch::Query& query_;
            const GlobFilter globs_;
            const std::atomic<bool>& cancel_;
            FileHandler file_;
            std::size_t links_ = 0;
        };

        enum class Read { Text, Binary, TooLarge, Failed };

        Read readText(const fs::path& path, std::uint64_t maxBytes, std::string& text)
        {
            text.clear();
            std::error_code ec;
            const std::uintmax_t size = fs::file_size(path, ec);
            if (ec)
            {
                return Read::Failed;
            }
            if (maxBytes > 0 && size > maxBytes)
            {
                return Read::TooLarge;
            }
            std::ifstream in(path, std::ios::binary);
            if (!in)
            {
                return Read::Failed;
            }
            const std::size_t look = size < FileSearch::kBinaryLook ? static_cast<std::size_t>(size) : FileSearch::kBinaryLook;
            text.resize(look);
            in.read(text.data(), static_cast<std::streamsize>(look));
            text.resize(static_cast<std::size_t>(in.gcount()));
            if (text.find('\0') != std::string::npos)
            {
                return Read::Binary;
            }
            if (size > look && in)
            {
                const std::size_t had = text.size();
                text.resize(static_cast<std::size_t>(size));
                in.read(text.data() + had, static_cast<std::streamsize>(text.size() - had));
                text.resize(had + static_cast<std::size_t>(in.gcount()));
            }
            if (text.compare(0, 3, "\xEF\xBB\xBF") == 0)
            {
                text.erase(0, 3);   // as the editor has it
            }
            return Read::Text;
        }

        bool folderIsLocal(const std::string& folder)
        {
            return !folder.empty() && paths::CheckedPath::check(fs::u8path(folder).wstring()).isLocal();
        }
    }

    FileSearch::Progress FileSearch::run(const std::atomic<bool>& cancel, const Handler& handler) const
    {
        const Query& query = query_;
        Progress progress;
        TextMatcher matcher;
        if (!matcher.set(query.what, progress.error))
        {
            handler({}, progress);
            return progress;
        }
        if (!folderIsLocal(query.folder))
        {
            progress.error = query.folder.empty() ? "no folder is open" : "the folder isn't on this computer";
            handler({}, progress);
            return progress;
        }
        std::vector<File> found;
        auto said = std::chrono::steady_clock::now() - kBatch;   // the first matches show at once
        const auto say = [&](bool now) {
            const auto time = std::chrono::steady_clock::now();
            if (now || time - said >= kBatch)
            {
                said = time;
                handler(std::move(found), progress);
                found.clear();
            }
        };
        const auto look = [&](const std::string& path, const std::shared_ptr<const std::string>& text) {
            ++progress.searched;
            std::vector<TextMatcher::Place> places;
            try
            {
                const std::size_t left = query.maxMatches - progress.matches;
                places = matcher.find(*text, (left < kMaxFileMatches ? left : kMaxFileMatches) + 1);
                if (places.size() > left || places.size() > kMaxFileMatches)
                {
                    places.pop_back();
                    progress.cut = true;
                }
            }
            catch (const std::regex_error&)
            {
                ++progress.tooHard;
            }
            if (!places.empty())
            {
                File file;
                file.path = path;
                std::size_t line = 1;
                std::size_t at = 0;
                for (const TextMatcher::Place& place : places)
                {
                    line += static_cast<std::size_t>(std::count(text->begin() + static_cast<std::ptrdiff_t>(at),
                                                                text->begin() + static_cast<std::ptrdiff_t>(place.offset), '\n'));
                    at = place.offset;
                    Match match;
                    match.offset = place.offset;
                    match.length = place.length;
                    match.line = line;
                    describe(*text, match);
                    file.matches.push_back(std::move(match));
                }
                if (query.keepTexts)
                {
                    file.text = text;
                }
                progress.matches += file.matches.size();
                ++progress.files;
                found.push_back(std::move(file));
            }
            say(false);
            return progress.matches < query.maxMatches;
        };
        std::set<std::string> openSeen;
        const auto text = std::make_shared<std::string>();
        Walk walk(query, cancel, [&](const fs::path& path, const std::string&) {
            const std::string name = path.u8string();
            if (!query.open.empty())
            {
                const auto open = query.open.find(keyOf(name));
                if (open != query.open.end())
                {
                    openSeen.insert(open->first);
                    return look(name, open->second.second);
                }
            }
            const std::shared_ptr<std::string> read = query.keepTexts ? std::make_shared<std::string>() : text;
            switch (readText(path, query.maxBytes, *read))
            {
            case Read::Binary: ++progress.binary; break;
            case Read::TooLarge: ++progress.tooLarge; break;
            case Read::Failed: ++progress.unreadable; break;
            case Read::Text: return look(name, read);
            }
            say(false);
            return true;
        });
        walk.run();
        progress.links = walk.links();
        // Documents that aren't files yet.
        const GlobFilter globs(query.globs);
        const std::string folder = keyOf(query.folder) + "/";
        for (const auto& [key, document] : query.open)
        {
            if (cancel.load() || progress.matches >= query.maxMatches)
            {
                break;
            }
            std::error_code ec;
            if (openSeen.count(key) == 0 && key.compare(0, folder.size(), folder) == 0 && globs.accepts(key.substr(folder.size())) &&
                folderIsLocal(document.first) && !fs::exists(fs::u8path(document.first), ec) && !ec)
            {
                look(fs::u8path(document.first).make_preferred().u8string(), document.second);
            }
        }
        progress.cut = progress.cut || progress.matches >= query.maxMatches;
        progress.cancelled = cancel.load();
        say(true);
        return progress;
    }

    std::vector<std::string> FileSearch::list(std::size_t limit, const std::atomic<bool>& cancel) const
    {
        std::vector<std::string> out;
        if (folderIsLocal(query_.folder))
        {
            Walk walk(query_, cancel, [&](const fs::path&, const std::string& relative) {
                out.push_back(relative);
                return out.size() < limit;
            });
            walk.run();
        }
        return out;
    }
}
