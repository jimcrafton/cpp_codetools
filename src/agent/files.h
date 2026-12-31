// Files on the host, reached one name at a time and never through a link: the work folders, and the user's own folder that codetools works in.
#pragma once

#include <build/process.h>
#include <remote/work.h>

#include <atomic>
#include <cstddef>
#include <functional>
#include <string>
#include <utility>

#include <sys/stat.h>

namespace agent {

long long modifiedAt(const struct stat& info);   // nanoseconds
bool writeAll(int file, const char* data, std::size_t size);
// The Sha256 of what is left to read; empty: errno.
std::string sumOf(int file);
// "what: <errno's text>"
std::string why(const std::string& what);

class Folder {
public:
    Folder() = default;
    ~Folder();
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;

    // `relative` in `base` (which may be reached through links), made when missing. False: errno says why.
    bool open(const std::string& base, const std::string& relative);
    // One that is there, without a link anywhere in its absolute path.
    bool openExisting(const std::string& path);
    int descriptor() const { return folder_; }
    // The folder that `path` is in, as a descriptor the caller closes; `name`: the last part. -1: errno.
    int parentOf(const std::string& path, std::string& name, bool make) const;
    // Removes a file, and the folders that are empty without it.
    bool remove(const std::string& path) const;

private:
    int folder_ = -1;
};

// What became of a change that was asked for.
struct Change {
    enum class Is { Done, Conflict, Failed };   // but for Done, nothing was changed

    Is is = Is::Failed;
    std::string sum;      // of the file as it is there now; empty: there is none
    std::string stamp;    // with it (remote::Listed)
    bool other = false;   // Conflict: a link, a folder or something else has the name, or a folder's name on the way there
    std::string error;    // Failed
};

// The user's own folder on the host. codetools may write here because the user opened it (docs/remote-host-plan.md, "Writing safely on the host"):
// each change names the content it replaces. The folder is looked up again for each call, so one that was moved away isn't written to.
class ProjectFolder {
public:
    static constexpr std::size_t kMaxFiles = 200000;

    explicit ProjectFolder(std::string path) : path_(std::move(path)) {}

    struct ListResult {
        std::string error;
        std::string note;   // without git: why
        bool git = false;
    };
    // Calls add for each file: git's and those it doesn't ignore, or without git what a walk finds.
    ListResult list(const build::Environment& env, const std::atomic<bool>& killed, const std::function<void(const remote::Listed&)>& add) const;
    // header.at is the caller's. bytes: when there is no header.error. A file that changes meanwhile is read again.
    void read(const std::string& path, std::size_t maxSize, remote::Fetched& header, std::string& bytes) const;

    // Which of these paths (a NUL after each) git ignores there, in the same form. False: git can't say.
    bool ignored(const build::Environment& env, const std::atomic<bool>& killed, const std::string& paths, std::string& found) const;

    // old: the sum of what is replaced; empty: no file may be there. executable: for a new file.
    // One that has the new content already is Done.
    Change write(const std::string& path, const std::string& old, const std::string& bytes, bool executable) const;
    // One that is gone is Done.
    Change remove(const std::string& path, const std::string& old) const;
    // Never onto another file.
    Change rename(const std::string& from, const std::string& to, const std::string& old) const;
    // Only an empty one: with anything in it, a Conflict.
    Change removeFolder(const std::string& path) const;

private:
    const std::string path_;
};

} // namespace agent
