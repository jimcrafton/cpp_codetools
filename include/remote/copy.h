// This computer's copy of a folder on a host (docs/remote-host-plan.md, RH-6). The host's folder is the real one. For each file the copy's records
// say what both sides last had in common; that decides what goes which way, and what was changed on both sides and needs the user. Nothing is
// written to the host but what changed here, and nothing here over a file that changed here.
// Blocking: one worker thread uses it. The conflicts can be asked for from any thread.
#pragma once

#include "remote/folder.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace remote {

class HostCopy {
public:
    struct Limits {
        std::size_t fileBytes = 10u << 20;   // larger files stay on the host
        std::size_t files = 50000;           // above these the user is asked
        std::size_t bytes = std::size_t(1) << 30;
        std::size_t deletes = 20;            // at once, on the host
    };
    // What the user said to a question that a Result asked.
    struct Allowed {
        enum class Deletes { Ask, Yes, Restore };   // Restore: the files come back here

        bool large = false;
        Deletes deletes = Deletes::Ask;
    };
    struct Result {
        std::string error;                      // it isn't finished; what was done counts
        std::vector<std::string> notes;         // for the user: files that stay behind, or couldn't be written
        std::vector<std::string> fetched;       // written here
        std::vector<std::string> removed;       // deleted here, as they are gone there
        std::vector<std::string> sent;
        std::vector<std::string> deleted;       // on the host
        std::vector<std::string> conflicts;     // new ones
        std::size_t askFiles = 0;               // so many files and bytes: nothing was done, Allowed::large is needed
        std::size_t askBytes = 0;
        std::vector<std::string> askDeletes;    // not deleted there yet: Allowed::deletes
        std::vector<Listed> postponed;          // changed there, but busy here
    };
    // A file that was changed on both sides.
    struct Conflict {
        std::string path;
        bool gone = false;        // the host deleted it
        std::string theirs;       // the host's bytes
        std::string sum;          // and what tells them
        std::string stamp;
        bool executable = false;
        std::string base;         // the last common ones; empty when there are none, or they are no text
    };
    using Progress = std::function<void(std::size_t done, std::size_t all)>;

    // Where the copy of `path` on `host` (Host::shown()) goes in `root`; always the same.
    static std::filesystem::path placeFor(const std::filesystem::path& root, const std::string& host, const std::string& path);

    // Its records are beside the folder, where nothing that works in the folder writes: "<folder>.host".
    HostCopy(std::filesystem::path folder, std::string host, std::string path);
    HostCopy(std::filesystem::path folder, std::string host, std::string path, Limits limits);
    ~HostCopy();
    HostCopy(const HostCopy&) = delete;
    HostCopy& operator=(const HostCopy&) = delete;

    const std::filesystem::path& folder() const { return folder_; }
    // Reads the records, or begins them. False: they are for another folder, or in use by another window.
    bool open(std::string& error);
    // Compares everything and brings both sides together.
    Result sync(HostFolder& host, const Allowed& allowed, const std::atomic<bool>& cancel, const Progress& progress);
    // Brings what changed on the host: what HostWatch told, or a Result postponed.
    Result receive(HostFolder& host, const std::vector<Listed>& changed, const Allowed& allowed, const std::atomic<bool>& cancel);
    // Files with unsaved edits in an editor: the host's version isn't written here, nor its deletion done, so that saving them finds the conflict.
    void setBusy(const std::vector<std::string>& paths);
    // Sends what changed here among these files and folders (relative, '/').
    Result send(HostFolder& host, const std::vector<std::string>& changed, const Allowed& allowed, const std::atomic<bool>& cancel);

    // What send() would look at closer: files here that aren't what both sides last had, and those that are gone. Without the host, so files that git
    // ignores there are among them. The second: among these files and folders only.
    std::vector<std::string> changed() const;
    std::vector<std::string> changed(const std::vector<std::string>& among) const;

    std::vector<std::string> conflicts() const;
    std::optional<Conflict> conflict(const std::string& path) const;
    // The user has seen the host's version, and what is here now is to replace it: send() does it. False: no such conflict, or its version there
    // isn't `sum` any more.
    bool keepMine(const std::string& path, const std::string& sum);
    // The host's version replaces the one here (or its deletion does). False: error.
    bool takeTheirs(const std::string& path, std::string& error);

private:
    // What both sides had last.
    struct Entry {
        bool executable = false;
        std::string sum;
        std::size_t size = 0;
        std::string stamp;           // the host's
        mutable std::int64_t time = 0;   // of the file here: with the size, whether it must be read again; 0: it must (tellsChanges())
        std::uint64_t base = 0;      // where its bytes are in the "base" file, and 1 more; 0: not kept
    };
    // A file here.
    struct Here {
        std::size_t size = 0;
        std::int64_t time = 0;
    };
    enum class Is { Missing, Same, Changed };   // against its entry

    std::filesystem::path local(const std::string& path) const;
    // The file here, by exactly this name and not through a link. nullopt: there is none.
    std::optional<Here> find(const std::string& path) const;
    // Everything here but links, ".git" and ".codetools"; below one folder ("": all).
    void scan(const std::string& below, std::map<std::string, Here>& found) const;
    // The files these files and folders are, here or in the records.
    std::set<std::string> filesOf(const std::vector<std::string>& among) const;
    // Brings the host's version of these files. here: all files here, when `files` is the whole list; null: only some.
    // there: those of them that belong here. Adds what is to be sent. False: it isn't finished, or a question comes first.
    bool bring(HostFolder& host, const std::vector<Listed>& files, const std::map<std::string, Here>* here, const Allowed& allowed, const std::atomic<bool>& cancel,
               const Progress& progress, std::map<std::string, Listed>& there, std::vector<std::string>& changed, std::vector<std::string>& missing, Result& result);
    void dropConflict(const std::string& path);
    // What was built here is this computer's: it is never sent.
    bool builtHere(const std::string& path) const;
    bool readHere(const std::string& path, std::string& bytes, Here& here) const;   // false: gone, or it changes. here.time: as in Entry
    Is compare(const std::string& path, const std::optional<Here>& here) const;   // and learns its time
    // Makes the folder a file goes into. False: a link leads elsewhere.
    bool folderFor(const std::string& path);
    // False: said in the notes.
    bool writeHere(const std::string& path, const Fetched& file, const std::string& bytes, const std::optional<Here>& before, Result& result);
    void removeHere(const std::string& path, Result& result);
    // changed, missing: against their entries. fresh: without one.
    void send(HostFolder& host, const std::vector<std::string>& changed, std::vector<std::string> missing, const std::vector<std::string>& fresh, const Allowed& allowed,
              const std::atomic<bool>& cancel, Result& result);
    // What git would not take along stays here.
    std::vector<std::string> wanted(HostFolder& host, const std::vector<std::string>& fresh, Result& result);
    void refused(HostFolder& host, const std::string& path, Result& result);   // the host's file is another: a conflict
    void addConflict(const std::string& path, const Fetched& file, std::string bytes, Result& result);

    void record(const std::string& path, Entry entry, const std::string& bytes);   // both sides have these bytes
    void record(const std::string& path, const Entry& entry);
    void forget(const std::string& path);
    std::string baseOf(const Entry& entry) const;
    bool rewrite(std::string& error);   // the records, without what is out of date

    const std::filesystem::path folder_;
    const std::filesystem::path records_;
    const std::string host_;
    const std::string path_;
    const Limits limits_;
    std::filesystem::path root_;            // folder_, without links
    std::set<std::string> busy_;            // lower-cased
    std::set<std::string> checked_;         // folders of it that no link leads out of; for one sync() or send()
    std::map<std::string, Entry> entries_;
    std::FILE* list_ = nullptr;    // the entries, the last one of a file counts; held so that nobody else writes it
    std::FILE* base_ = nullptr;
    mutable std::mutex mutex_;     // conflicts_
    std::map<std::string, Conflict> conflicts_;
};

} // namespace remote
