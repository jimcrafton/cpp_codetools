#pragma once

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace cpptools {

// Keeps clang on this computer (docs/ide-mcp-security.md 7): an #include, a -I or a link in a hostile folder that leads to
// \\server would make Windows send the user's sign-in there. Every parse passes its flags through guard(). It drops the
// ones that name a place on another computer (paths::CheckedPath), said once each in the log, and adds a clang overlay
// (-ivfsoverlay) that holds nothing but this computer's drives, minus the links below the roots that lead away: whatever
// asks for a file elsewhere, a macro's text and __has_include too, is told there is none, and nothing is touched.
// A file that is itself on another computer (the user opened it there) may also read from its own mapped drive; one opened by a
// \\server path has its flags checked and no overlay. Any thread.
class LocalFiles {
public:
    static LocalFiles& instance();
    ~LocalFiles();

    // The open folders. Their links are looked for by the next guard(), which can take a second in a large folder.
    void setRoots(std::vector<std::string> roots);

    // `args` as clang may have them for `path`. Throws when the overlay can't be written: don't parse then.
    std::vector<std::string> guard(const std::string& path, const std::vector<std::string>& args);

private:
    LocalFiles() = default;

    // The rest want the lock.
    void findLinks();
    bool leadsAway(const std::string& path, const std::string& ownRoot);
    std::string overlayFor(const std::string& ownRoot);

    std::mutex mutex_;
    std::vector<std::string> roots_;
    bool rootsRead_ = true;
    std::vector<std::string> links_;                // the ones that lead away, with backslashes
    std::map<std::string, std::string> overlays_;   // by content: the file
    std::map<std::string, bool> away_;              // leadsAway(), for a moment
    unsigned long long awaySince_ = 0;
    std::map<std::string, bool> said_;
};

} // namespace cpptools
