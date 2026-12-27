#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <utility>
#include <vector>

namespace codetools
{
    // Which files a search looks at: "*.h; *.cpp; !build/**". Patterns are separated by ; or , and one starting with ! leaves
    // files out. One without a slash is a name's, in any folder ("*.h", "!tests": that folder too); one with a slash is a
    // path's from the open folder. * is anything but a slash, ** anything, ? one character. Any case.
    class GlobFilter
    {
    public:
        GlobFilter() = default;
        explicit GlobFilter(const std::string& patterns);

        // `path` is relative to the folder, with forward slashes.
        bool accepts(const std::string& path) const;
        // Whether everything in a folder is left out: not worth walking.
        bool leavesOutFolder(const std::string& path) const;
        static bool matches(const std::string& pattern, const std::string& text);

    private:
        static bool named(const std::string& pattern, const std::string& path);   // by the pattern's kind

        std::vector<std::string> only_;       // lower case
        std::vector<std::string> leaveOut_;
    };

    // What to find in a text. The editor's find bar has no regular expressions; these are std::regex's ECMAScript, a line
    // at a time. Offsets are bytes of UTF-8.
    class TextMatcher
    {
    public:
        struct Options
        {
            std::string text;
            bool matchCase = false;
            bool wholeWord = false;
            bool regex = false;
        };
        struct Place
        {
            std::size_t offset = 0;
            std::size_t length = 0;
        };

        // False, with why: nothing to find, or not a regular expression.
        bool set(const Options& options, std::string& error);
        // Every match, in order, `limit` at most; none is empty. Throws std::regex_error for a text it is too hard for.
        std::vector<Place> find(const std::string& text, std::size_t limit) const;
        // What replaces the match at `place`: `with` as it is, or for a regular expression with its $1, $& and $$.
        std::string replacement(const std::string& text, const Place& place, const std::string& with) const;

    private:
        static bool isWord(wchar_t c);
        static std::wstring folded(const std::wstring& text);   // lower case, each letter in its place
        static bool wordEnds(const std::string& text, std::size_t from, std::size_t to);
        void findPlain(const std::string& text, std::size_t limit, std::vector<Place>& out) const;
        void findWide(const std::string& text, std::size_t limit, std::vector<Place>& out) const;   // a line at a time

        Options options_;
        bool wide_ = false;               // a regular expression, or letters outside ASCII in any case
        std::string plain_;               // lower case unless matchCase
        std::wstring wideText_;
        std::optional<std::wregex> regex_;
    };

    // One search of a folder's files, in the order it finds them. No UI: run() is a worker's, and its handler runs there.
    class FileSearch
    {
    public:
        static constexpr std::size_t kBinaryLook = 8192;          // a NUL in the first so many bytes: not text
        static constexpr std::size_t kMaxMatches = 10000;         // then it stops, and says so
        static constexpr std::size_t kMaxFileMatches = 2000;      // in one file
        static constexpr std::size_t kMaxLine = 400;              // bytes of a match's line shown
        static constexpr std::chrono::milliseconds kBatch{ 100 }; // between two calls of the handler

        struct Query
        {
            std::string folder;               // absolute, on this computer
            TextMatcher::Options what;
            std::string globs;
            std::uint64_t maxBytes = 0;       // larger files are skipped; 0: none
            std::size_t maxMatches = kMaxMatches;
            // The open documents' texts with unsaved edits, by keyOf(): searched instead of the disk's.
            std::map<std::string, std::pair<std::string, std::shared_ptr<const std::string>>> open;
            // The explorer's rule: names of folders and files it doesn't show.
            std::function<bool(const std::string& name, bool folder)> skips;
            bool keepTexts = false;           // for a replace
        };
        struct Match
        {
            std::size_t offset = 0;
            std::size_t length = 0;
            std::size_t line = 0;             // from 1
            std::size_t column = 0;           // from 1, in characters
            std::string lineText;             // without its indentation; cut around the match when it is long
            std::size_t markAt = 0;           // the match in lineText
            std::size_t markLength = 0;
        };
        struct File
        {
            std::string path;
            std::vector<Match> matches;
            std::shared_ptr<const std::string> text;   // with keepTexts
        };
        struct Progress
        {
            std::size_t searched = 0;
            std::size_t matches = 0;
            std::size_t files = 0;            // with matches
            std::size_t binary = 0;
            std::size_t tooLarge = 0;
            std::size_t links = 0;
            std::size_t unreadable = 0;
            std::size_t tooHard = 0;          // for the regular expression
            bool cut = false;                 // stopped at maxMatches
            bool cancelled = false;
            std::string error;                // it couldn't start
            // "2 binary, 1 over 16 MB"; "" for none.
            std::string skipped(std::uint64_t maxBytes) const;
        };
        // Files with matches since the last call, and how far it is.
        using Handler = std::function<void(std::vector<File> found, const Progress& progress)>;

        explicit FileSearch(Query query) : query_(std::move(query)) {}

        // Returns when done or cancelled; the handler had everything by then.
        Progress run(const std::atomic<bool>& cancel, const Handler& handler) const;
        // The files a search would look at, by path relative to the folder, `limit` at most (Quick Open).
        std::vector<std::string> list(std::size_t limit, const std::atomic<bool>& cancel) const;

        // A path as Query::open has it: forward slashes, lower case.
        static std::string keyOf(const std::string& path);
        // `text` with bytes that aren't UTF-8 as '?'.
        static std::string valid(std::string text);
        static void describe(const std::string& text, Match& match);

    private:
        Query query_;
    };
}
