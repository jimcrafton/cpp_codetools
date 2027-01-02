#include "remote/copy.h"

#include "remote/push.h"

#include "hostfiles.h"
#include "remote/sha256.h"

#include <algorithm>
#include <system_error>
#include <utility>

#include <io.h>
#include <share.h>

namespace remote {

namespace fs = std::filesystem;

namespace {

constexpr const char* kHeader = "codetools-copy-1";
constexpr const char* kListFile = "files";
constexpr const char* kBaseFile = "base";
constexpr std::size_t kSlack = 16u << 20;   // of old versions in "base" that isn't worth a rewrite

// The files and folders that have a place here, by what Windows takes for the same name.
class Spellings {
public:
    void add(const std::string& path) {
        each(path, [this](const std::string& part) {
            seen_.emplace(foldedName(part), part);
            return true;
        });
    }
    // The one that has the place of this path, or of a folder it is in, with other capitals. Empty: none.
    std::string other(const std::string& path) const {
        std::string found;
        each(path, [this, &found](const std::string& part) {
            const auto there = seen_.find(foldedName(part));
            found = there != seen_.end() && there->second != part ? there->second : std::string();
            return found.empty();
        });
        return found;
    }

private:
    // "a", "a/b", "a/b/c" until `visit` says false.
    template <typename Visit>
    static void each(const std::string& path, Visit visit) {
        for (std::size_t at = path.find('/'); at != std::string::npos; at = path.find('/', at + 1)) {
            if (!visit(path.substr(0, at))) {
                return;
            }
        }
        visit(path);
    }

    std::map<std::string, std::string> seen_;
};

// Has a name on Windows, all of it.
bool windowsPath(const std::string& path) {
    for (std::size_t at = 0; at <= path.size();) {
        const std::size_t end = path.find('/', at) == std::string::npos ? path.size() : path.find('/', at);
        if (!windowsName(path.substr(at, end - at))) {
            return false;
        }
        at = end + 1;
    }
    return true;
}

bool isUtf8(const std::string& text) {
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        const std::size_t more = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : text.size();
        if (i + more >= text.size()) {
            return false;
        }
        for (std::size_t k = 1; k <= more; ++k) {
            if ((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) {
                return false;
            }
        }
        i += more + 1;
    }
    return true;
}

std::string shown(const std::string& path) {
    std::string out;
    for (const char c : path.substr(0, 300)) {
        out += static_cast<unsigned char>(c) < ' ' || c == 0x7f ? '?' : c;
    }
    return isUtf8(out) ? out : "a name that is no UTF-8";
}

bool isText(const std::string& bytes) {
    return bytes.find('\0') == std::string::npos;
}

std::int64_t ticks(fs::file_time_type time) {
    return static_cast<std::int64_t>(time.time_since_epoch().count());
}

fs::file_time_type timeOf(std::int64_t ticks) {
    return fs::file_time_type(fs::file_time_type::duration(ticks));
}

std::string parentOf(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

} // namespace

fs::path HostCopy::placeFor(const fs::path& root, const std::string& host, const std::string& path) {
    const auto name = [](const std::string& text) {
        const std::string safe = nameFrom(text);
        return windowsName(safe) ? safe : safe + "_";
    };
    constexpr std::size_t kDigits = 10;
    return root / name(host) / (name(path.substr(path.rfind('/') + 1)) + "-" + Sha256::of(host + "\n" + path).substr(0, kDigits));
}

HostCopy::HostCopy(fs::path folder, std::string host, std::string path) : HostCopy(std::move(folder), std::move(host), std::move(path), Limits()) {}

HostCopy::HostCopy(fs::path folder, std::string host, std::string path, Limits limits)
    : folder_(std::move(folder)), records_(fs::path(folder_).concat(L".host")), host_(std::move(host)), path_(std::move(path)), limits_(limits) {}

HostCopy::~HostCopy() {
    for (std::FILE* file : {list_, base_}) {
        if (file != nullptr) {
            std::fclose(file);
        }
    }
}

// ---- the records ----
// "codetools-copy-1 <host>\n<path>\0", then "= <x|-> <sum> <size> <stamp> <time> <base> <path>\0", or "- <path>\0" for one that is gone.

bool HostCopy::open(std::string& error) {
    std::error_code ec;
    fs::create_directories(folder_, ec);
    fs::create_directories(records_, ec);
    root_ = fs::canonical(folder_, ec);
    if (ec) {
        error = folder_.u8string() + " can't be made";
        return false;
    }
    const std::string header = std::string(kHeader) + " " + host_ + "\n" + path_;
    list_ = ::_wfsopen((records_ / kListFile).c_str(), L"a+b", _SH_DENYWR);
    base_ = list_ == nullptr ? nullptr : ::_wfsopen((records_ / kBaseFile).c_str(), L"a+b", _SH_DENYWR);
    if (base_ == nullptr) {
        error = fs::exists(records_ / kListFile, ec) ? "the folder is open in another window" : records_.u8string() + " can't be written";
        return false;
    }
    const std::string text = readFile(records_ / kListFile);
    std::size_t entries = 0;
    std::size_t at = 0;
    for (std::size_t end = 0; (end = text.find('\0', at)) != std::string::npos; at = end + 1, ++entries) {
        const std::string entry = text.substr(at, end - at);
        if (at == 0) {
            if (entry != header) {
                error = records_.u8string() + " is for another folder";
                return false;
            }
        } else if (entry.rfind("- ", 0) == 0) {
            entries_.erase(entry.substr(2));
        } else {
            char executable = 0;
            char sum[65] = {};
            char stamp[101] = {};
            unsigned long long size = 0;
            long long time = 0;
            unsigned long long base = 0;
            int path = 0;
            if (::sscanf_s(entry.c_str(), "= %c %64s %llu %100s %lld %llu%n", &executable, 1u, sum, static_cast<unsigned>(sizeof(sum)), &size, stamp,
                           static_cast<unsigned>(sizeof(stamp)), &time, &base, &path) == 6 &&
                safeInFolder(entry.substr(static_cast<std::size_t>(path) + 1))) {
                entries_[entry.substr(static_cast<std::size_t>(path) + 1)] = {executable == 'x', sum, static_cast<std::size_t>(size), stamp, time, base};
            }
        }
    }
    if (at == 0) {
        std::fwrite(header.c_str(), 1, header.size() + 1, list_);
        std::fflush(list_);
    }
    // The copy itself was deleted: that isn't a wish to delete the files on the host.
    if (!entries_.empty() && std::none_of(entries_.begin(), entries_.end(), [this](const auto& entry) { return find(entry.first).has_value(); })) {
        entries_.clear();
        return rewrite(error);
    }
    std::uintmax_t live = 0;
    for (const auto& [path, entry] : entries_) {
        live += entry.base != 0 ? entry.size : 0;
    }
    const std::uintmax_t base = fs::file_size(records_ / kBaseFile, ec);
    const bool cut = at != text.size();   // the last entry wasn't written to its end
    return cut || entries > 2 * entries_.size() + 100 || (!ec && base > 2 * live + kSlack) ? rewrite(error) : true;
}

bool HostCopy::rewrite(std::string& error) {
    std::string list = std::string(kHeader) + " " + host_ + "\n" + path_ + '\0';
    const fs::path newBase = records_ / "base.new";
    const fs::path newList = records_ / "files.new";
    bool ok = true;
    {
        std::ofstream base(newBase, std::ios::binary | std::ios::trunc);
        std::uint64_t at = 0;
        for (auto& [path, entry] : entries_) {
            const std::string bytes = baseOf(entry);
            const bool kept = entry.base != 0 && bytes.size() == entry.size;
            entry.base = kept ? at + 1 : 0;
            if (kept) {
                base.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                at += bytes.size();
            }
            list += std::string("= ") + (entry.executable ? "x " : "- ") + entry.sum + " " + std::to_string(entry.size) + " " + entry.stamp + " " + std::to_string(entry.time) + " " +
                    std::to_string(entry.base) + " " + path + '\0';
        }
        base.close();
        ok = !base.fail() && writeFile(newList, list);
    }
    std::fclose(list_);
    std::fclose(base_);
    // Between the two, "base" has other places than the list says: baseOf() notices by the sums.
    std::error_code ec;
    if (ok) {
        fs::rename(newBase, records_ / kBaseFile, ec);
    }
    if (ok && !ec) {
        fs::rename(newList, records_ / kListFile, ec);
    }
    list_ = ::_wfsopen((records_ / kListFile).c_str(), L"a+b", _SH_DENYWR);
    base_ = ::_wfsopen((records_ / kBaseFile).c_str(), L"a+b", _SH_DENYWR);
    if (!ok || ec || list_ == nullptr || base_ == nullptr) {
        error = records_.u8string() + " can't be written";
        return false;
    }
    return true;
}

std::string HostCopy::baseOf(const Entry& entry) const {
    std::string bytes;
    if (entry.base == 0 || entry.size > kMaxFile) {
        return bytes;
    }
    std::ifstream in(records_ / kBaseFile, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(entry.base - 1));
    bytes.resize(entry.size);
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return static_cast<std::size_t>(in.gcount()) == entry.size && Sha256::of(bytes) == entry.sum ? bytes : std::string();
}

void HostCopy::record(const std::string& path, Entry entry, const std::string& bytes) {
    entry.base = 0;
    if (isText(bytes)) {
        ::_fseeki64(base_, 0, SEEK_END);
        const std::int64_t at = ::_ftelli64(base_);
        if (at >= 0 && std::fwrite(bytes.data(), 1, bytes.size(), base_) == bytes.size() && std::fflush(base_) == 0) {
            entry.base = static_cast<std::uint64_t>(at) + 1;
        }
    }
    record(path, entry);
}

void HostCopy::record(const std::string& path, const Entry& entry) {
    entries_[path] = entry;
    const std::string text = std::string("= ") + (entry.executable ? "x " : "- ") + entry.sum + " " + std::to_string(entry.size) + " " + entry.stamp + " " + std::to_string(entry.time) +
                             " " + std::to_string(entry.base) + " " + path;
    std::fwrite(text.c_str(), 1, text.size() + 1, list_);
    std::fflush(list_);   // lost: the next compare finds both sides the same, or asks
}

void HostCopy::forget(const std::string& path) {
    if (entries_.erase(path) != 0) {
        const std::string text = "- " + path;
        std::fwrite(text.c_str(), 1, text.size() + 1, list_);
        std::fflush(list_);
    }
}

// ---- the files here ----

fs::path HostCopy::local(const std::string& path) const {
    return folder_ / fs::u8path(path).make_preferred();
}

std::optional<HostCopy::Here> HostCopy::find(const std::string& path) const {
    std::error_code ec;
    const fs::path file = local(path);
    if (!fs::is_regular_file(fs::symlink_status(file, ec)) || ec) {
        return std::nullopt;
    }
    // Its real place: a link on the way leads elsewhere, and "a.cpp" isn't there when it is "A.cpp" now.
    const fs::path real = fs::canonical(file, ec);
    if (ec || real != root_ / fs::u8path(path).make_preferred()) {
        return std::nullopt;
    }
    Here here;
    here.size = static_cast<std::size_t>(fs::file_size(file, ec));
    here.time = ec ? 0 : ticks(fs::last_write_time(file, ec));
    return ec ? std::nullopt : std::optional<Here>(here);
}

void HostCopy::scan(const std::string& below, std::map<std::string, Here>& found) const {
    std::error_code ec;
    const fs::path start = below.empty() ? folder_ : local(below);
    if (!below.empty()) {
        if (fs::canonical(start, ec) != root_ / fs::u8path(below).make_preferred() || ec) {
            return;
        }
    }
    fs::recursive_directory_iterator it(start, fs::directory_options::skip_permission_denied, ec);
    for (const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec)) {
        std::error_code one;
        const std::string name = foldedName(it->path().filename().u8string());
        const fs::file_type type = it->symlink_status(one).type();
        if (name == foldedName(".git") || name == foldedName(".codetools")) {
            if (type == fs::file_type::directory) {
                it.disable_recursion_pending();
            }
            continue;
        }
        if (type != fs::file_type::regular) {
            if (type != fs::file_type::directory) {
                it.disable_recursion_pending();   // a junction
            }
            continue;
        }
        Here here;
        here.size = static_cast<std::size_t>(it->file_size(one));
        here.time = one ? 0 : ticks(it->last_write_time(one));
        const std::string path = it->path().lexically_relative(folder_).generic_u8string();
        if (!one && safeInFolder(path)) {
            found[path] = here;
        }
    }
}

bool HostCopy::readHere(const std::string& path, std::string& bytes, Here& here) const {
    const std::optional<Here> before = find(path);
    if (!before) {
        return false;
    }
    const bool tells = tellsChanges(timeOf(before->time));
    bytes = readFile(local(path));
    const std::optional<Here> after = find(path);
    here = *before;
    here.time = tells ? here.time : 0;
    return after && after->size == before->size && after->time == before->time && bytes.size() == before->size;
}

HostCopy::Is HostCopy::compare(const std::string& path, const std::optional<Here>& here) const {
    if (!here) {
        return Is::Missing;
    }
    const auto entry = entries_.find(path);
    if (entry == entries_.end()) {
        return Is::Changed;
    }
    if (here->size != entry->second.size) {
        return Is::Changed;
    }
    if (here->time != 0 && here->time == entry->second.time) {
        return Is::Same;
    }
    const bool tells = tellsChanges(timeOf(here->time));
    if (Sha256::of(readFile(local(path))) != entry->second.sum) {
        return Is::Changed;
    }
    if (tells) {
        entry->second.time = here->time;   // not read again
    }
    return Is::Same;
}

bool HostCopy::folderFor(const std::string& path) {
    const std::string parent = parentOf(path);
    if (checked_.count(parent) != 0) {
        return true;
    }
    std::error_code ec;
    const fs::path to = (root_ / fs::u8path(path).make_preferred()).parent_path();
    fs::create_directories(to, ec);
    const fs::path real = fs::canonical(to, ec);
    // It may be written with other capitals here; another place it may not be.
    if (ec || foldedName(real.u8string()) != foldedName(to.u8string())) {
        return false;
    }
    checked_.insert(parent);
    return true;
}

bool HostCopy::writeHere(const std::string& path, const Fetched& file, const std::string& bytes, const std::optional<Here>& before, Result& result) {
    const fs::path to = local(path);
    const fs::path fresh = records_ / "new";
    std::error_code ec;
    if (!folderFor(path)) {
        result.notes.push_back("Not written here, as a link leads out of the folder: " + shown(path));
        return false;
    }
    // Written beside the folder first: half a file would look like a change that is to be sent.
    const std::optional<Here> now = find(path);
    const bool untouched = now.has_value() == before.has_value() && (!now || (now->size == before->size && now->time == before->time));
    if (!untouched || !writeFile(fresh, bytes)) {
        result.notes.push_back(untouched ? "Can't be written here: " + shown(path) : "Changed here meanwhile, so not replaced: " + shown(path));
        return false;
    }
    // A moment older than any write that follows, so that one always shows; where the disk doesn't keep that, it is read again.
    const fs::file_time_type time = fs::last_write_time(fresh, ec) - fs::file_time_type::duration(1);
    fs::last_write_time(fresh, time, ec);
    fs::rename(fresh, to, ec);
    const std::optional<Here> written = ec ? std::nullopt : find(path);
    if (!written) {
        fs::remove(fresh, ec);
        result.notes.push_back("Can't be written here: " + shown(path));
        return false;
    }
    record(path, Entry{file.executable, file.sum, bytes.size(), file.stamp, written->time == ticks(time) ? written->time : 0, 0}, bytes);
    result.fetched.push_back(path);
    return true;
}

void HostCopy::removeHere(const std::string& path, Result& result) {
    std::error_code ec;
    if (find(path)) {
        fs::remove(local(path), ec);
        if (ec) {
            result.notes.push_back("Can't be deleted here: " + shown(path));
            return;
        }
        result.removed.push_back(path);
    }
    forget(path);
    for (std::string folder = parentOf(path); !folder.empty(); folder = parentOf(folder)) {
        if (!fs::is_empty(local(folder), ec) || ec || !fs::remove(local(folder), ec)) {
            break;
        }
        checked_.erase(folder);
    }
}

// ---- both sides ----

HostCopy::Result HostCopy::sync(HostFolder& host, const Allowed& allowed, const std::atomic<bool>& cancel, const Progress& progress) {
    Result result;
    checked_.clear();
    const HostFolder::List list = host.list();
    if (!list.error.empty()) {
        result.error = list.error;
        return result;
    }
    if (!list.git) {
        result.notes.push_back("Without git there, build folders, build output and files that look like keys are left out");
    }
    std::map<std::string, Here> here;
    scan({}, here);
    std::vector<std::string> changed;
    std::vector<std::string> missing;
    std::map<std::string, Listed> there;
    if (!bring(host, list.files, &here, allowed, cancel, progress, there, changed, missing, result)) {
        return result;
    }
    std::vector<std::string> fresh;
    for (const auto& [path, file] : here) {
        if (entries_.count(path) == 0 && there.count(path) == 0 && !conflict(path) && find(path)) {
            fresh.push_back(path);
        }
    }
    send(host, changed, std::move(missing), fresh, allowed, cancel, result);
    return result;
}

HostCopy::Result HostCopy::receive(HostFolder& host, const std::vector<Listed>& files, const Allowed& allowed, const std::atomic<bool>& cancel) {
    Result result;
    checked_.clear();
    std::vector<std::string> changed;
    std::vector<std::string> missing;   // the watcher here has told of those
    std::map<std::string, Listed> there;
    if (bring(host, files, nullptr, allowed, cancel, {}, there, changed, missing, result) && !changed.empty()) {
        send(host, changed, {}, {}, allowed, cancel, result);
    }
    return result;
}

void HostCopy::setBusy(const std::vector<std::string>& paths) {
    busy_.clear();
    for (const std::string& path : paths) {
        busy_.insert(foldedName(path));
    }
}

bool HostCopy::bring(HostFolder& host, const std::vector<Listed>& files, const std::map<std::string, Here>* here, const Allowed& allowed, const std::atomic<bool>& cancel,
                     const Progress& progress, std::map<std::string, Listed>& there, std::vector<std::string>& changed, std::vector<std::string>& missing, Result& result) {
    const bool all = here != nullptr;
    std::vector<std::string> links;
    std::vector<std::string> modules;
    std::vector<std::string> names;
    std::vector<std::string> large;
    std::vector<std::string> twice;
    std::set<std::string> old;
    Spellings spelled;
    std::size_t bytes = 0;
    for (const Listed& file : files) {
        const auto entry = entries_.find(file.path);
        const bool known = entry != entries_.end();
        if (!all) {
            const std::optional<Conflict> open = conflict(file.path);
            const bool gone = file.kind == Listed::Kind::Gone;
            if (gone ? open && open->gone : (known && entry->second.stamp == file.stamp) || (open && !open->gone && open->stamp == file.stamp)) {
                old.insert(file.path);   // our own change, or one that is known already
                continue;
            }
        }
        if (file.kind == Listed::Kind::Gone) {
            continue;
        }
        if (file.kind == Listed::Kind::Link) {
            links.push_back(shown(file.path));
        } else if (file.kind == Listed::Kind::Module) {
            modules.push_back(shown(file.path));
        } else if (!safeInFolder(file.path) || !isUtf8(file.path) || !windowsPath(file.path)) {
            names.push_back(shown(file.path));
        } else if (file.size > limits_.fileBytes) {
            large.push_back(shown(file.path));
        } else if (const std::string other = spelled.other(file.path); !other.empty()) {
            twice.push_back(shown(file.path) + " / " + shown(other));
        } else {
            spelled.add(file.path);
            bytes += !known || entry->second.stamp != file.stamp ? file.size : 0;
            there[file.path] = file;
        }
    }
    note(result.notes, links, "Links stay on the host");
    note(result.notes, modules, "Submodules stay on the host");
    note(result.notes, names, "Windows can't have these names, so they stay on the host");
    note(result.notes, large, "Files over " + std::to_string(limits_.fileBytes >> 20) + " MB stay on the host");
    note(result.notes, twice, "Windows can't tell two names apart, so the first stays on the host");
    const std::size_t count = there.size() + (all ? 0 : entries_.size());
    if (!allowed.large && !there.empty() && (count > limits_.files || bytes > limits_.bytes)) {
        result.askFiles = count;
        result.askBytes = bytes;
        return false;
    }

    const auto hereOf = [this, here](const std::string& path) {
        if (here == nullptr) {
            return find(path);
        }
        const auto found = here->find(path);
        return found == here->end() ? std::nullopt : std::optional<Here>(found->second);
    };
    if (all) {
        std::lock_guard<std::mutex> lock(mutex_);
        conflicts_.clear();   // found again
    }

    // What the host doesn't list may still be there (git ignores it now). Only what is gone is deleted here.
    std::vector<std::string> unlisted;
    if (all) {
        for (const auto& [path, entry] : entries_) {
            if (there.count(path) == 0) {
                unlisted.push_back(path);
            }
        }
    } else {
        for (const Listed& file : files) {
            if (entries_.count(file.path) != 0 && there.count(file.path) == 0 && old.count(file.path) == 0) {
                unlisted.push_back(file.path);
            }
        }
    }
    std::vector<std::string> kept;
    std::vector<std::string> gone;
    const auto arrived = [&](const std::string& path, const Fetched& file, std::string& text) {
        const std::optional<Here> mine = hereOf(path);
        const auto entry = entries_.find(path);
        const bool known = entry != entries_.end();
        const Is is = compare(path, mine);
        if (file.error.empty()) {
            dropConflict(path);   // it is found again, when it still is one
        }
        if (!file.error.empty()) {
            if (known && file.error == Fetched::kGone) {
                gone.push_back(path);
            } else if (known) {
                kept.push_back(shown(path) + " (" + file.error + ")");
            }
        } else if (known && file.sum == entry->second.sum) {
            if (entry->second.stamp != file.stamp || entry->second.executable != file.executable) {
                Entry now = entry->second;
                now.stamp = file.stamp;
                now.executable = file.executable;
                record(path, now);
            }
            if (is == Is::Changed) {
                changed.push_back(path);
            } else if (is == Is::Missing) {
                missing.push_back(path);
            }
        } else if (is != Is::Changed && busy_.count(foldedName(path)) != 0) {
            Listed later;
            later.kind = file.executable ? Listed::Kind::Program : Listed::Kind::File;
            later.size = file.size;
            later.stamp = file.stamp;
            later.path = path;
            result.postponed.push_back(later);
        } else if (is != Is::Changed) {
            writeHere(path, file, text, mine, result);   // deleted here but changed there: it comes back
        } else if (mine->size == text.size() && Sha256::of(readFile(local(path))) == file.sum) {
            record(path, Entry{file.executable, file.sum, text.size(), file.stamp, 0, 0}, text);
        } else {
            addConflict(path, file, std::move(text), result);
        }
    };
    if (!unlisted.empty() &&
        !host.read(unlisted, limits_.fileBytes, [&](const Fetched& file, std::string& text) { arrived(unlisted[file.at], file, text); }, result.error)) {
        return false;
    }
    note(result.notes, kept, "These can't be read on the host any more, and stay as they are");
    for (const std::string& path : gone) {
        const Is is = compare(path, hereOf(path));
        if (is == Is::Changed) {
            Fetched file;
            file.error = Fetched::kGone;
            addConflict(path, file, {}, result);
        } else if (busy_.count(foldedName(path)) != 0) {
            Listed later;
            later.kind = Listed::Kind::Gone;
            later.stamp = entries_[path].stamp;
            later.path = path;
            result.postponed.push_back(later);
        } else {
            removeHere(path, result);   // before the others: a folder of that name may follow
        }
    }

    if (!all) {
        // Beside a name that Windows can't tell from it. The whole list shows that by itself.
        Spellings names;
        for (const auto& [path, entry] : entries_) {
            names.add(path);
        }
        std::vector<std::string> beside;
        for (auto it = there.begin(); it != there.end();) {
            const std::string other = entries_.count(it->first) == 0 ? names.other(it->first) : std::string();
            const bool out = !other.empty();
            if (out) {
                beside.push_back(shown(it->first) + " / " + shown(other));
            }
            it = out ? there.erase(it) : std::next(it);
        }
        note(result.notes, beside, "Windows can't tell two names apart, so the first stays on the host");
    }
    std::vector<std::string> wanted;
    for (const auto& [path, file] : there) {
        const auto entry = entries_.find(path);
        if (entry == entries_.end() || entry->second.stamp != file.stamp) {
            wanted.push_back(path);
            continue;
        }
        const Is is = compare(path, hereOf(path));
        if (is == Is::Changed) {
            changed.push_back(path);
        } else if (is == Is::Missing) {
            missing.push_back(path);
        }
    }
    if (!wanted.empty()) {
        const bool came = host.read(wanted, limits_.fileBytes, [&](const Fetched& file, std::string& text) {
            arrived(wanted[file.at], file, text);
            if (progress) {
                progress(file.at + 1, wanted.size());
            }
            if (cancel) {
                host.cancel();
            }
        }, result.error);
        if (!came) {
            return false;
        }
    }
    return true;
}

std::set<std::string> HostCopy::filesOf(const std::vector<std::string>& among) const {
    std::set<std::string> paths;
    for (const std::string& path : among) {
        if (!safeInFolder(path)) {
            continue;
        }
        // A file, a folder, or what was one of them until now.
        if (entries_.count(path) != 0 || find(path)) {
            paths.insert(path);
        }
        for (auto it = entries_.lower_bound(path + "/"); it != entries_.end() && it->first.rfind(path + "/", 0) == 0; ++it) {
            paths.insert(it->first);
        }
        std::error_code ec;
        if (fs::is_directory(fs::symlink_status(local(path), ec))) {
            std::map<std::string, Here> found;
            scan(path, found);
            for (const auto& [file, here] : found) {
                paths.insert(file);
            }
        }
    }
    return paths;
}

bool HostCopy::builtHere(const std::string& path) const {
    for (std::string folder = parentOf(path); !folder.empty(); folder = parentOf(folder)) {
        std::error_code ec;
        if (fs::exists(local(folder + "/CMakeCache.txt"), ec)) {
            return true;
        }
    }
    return false;
}

std::vector<std::string> HostCopy::changed() const {
    std::map<std::string, Here> here;
    scan({}, here);
    std::vector<std::string> paths;
    for (const auto& [path, file] : here) {
        if (compare(path, file) == Is::Changed && (entries_.count(path) != 0 || !builtHere(path))) {
            paths.push_back(path);
        }
    }
    for (const auto& [path, entry] : entries_) {
        if (here.count(path) == 0) {
            paths.push_back(path);
        }
    }
    return paths;
}

std::vector<std::string> HostCopy::changed(const std::vector<std::string>& among) const {
    std::vector<std::string> paths;
    for (const std::string& path : filesOf(among)) {
        if (compare(path, find(path)) != Is::Same && (entries_.count(path) != 0 || !builtHere(path))) {
            paths.push_back(path);
        }
    }
    return paths;
}

HostCopy::Result HostCopy::send(HostFolder& host, const std::vector<std::string>& changedHere, const Allowed& allowed, const std::atomic<bool>& cancel) {
    Result result;
    checked_.clear();
    const std::set<std::string> paths = filesOf(changedHere);
    std::vector<std::string> changed;
    std::vector<std::string> missing;
    std::vector<std::string> fresh;
    for (const std::string& path : paths) {
        if (conflict(path)) {
            continue;   // the user has to say
        }
        const std::optional<Here> here = find(path);
        const bool known = entries_.count(path) != 0;
        const Is is = compare(path, here);
        if (!known && here) {
            fresh.push_back(path);
        } else if (known && is == Is::Changed) {
            changed.push_back(path);
        } else if (known && is == Is::Missing) {
            missing.push_back(path);
        }
    }
    send(host, changed, std::move(missing), fresh, allowed, cancel, result);
    return result;
}

std::vector<std::string> HostCopy::wanted(HostFolder& host, const std::vector<std::string>& fresh, Result& result) {
    std::vector<std::string> candidates;
    std::vector<std::string> names;
    for (const std::string& path : fresh) {
        if (!builtHere(path)) {
            candidates.push_back(path);
        }
    }
    if (candidates.empty()) {
        return candidates;
    }
    std::vector<std::string> ignored;
    bool git = false;
    if (!host.ignored(candidates, ignored, git, result.error)) {
        return {};
    }
    const std::set<std::string> left(ignored.begin(), ignored.end());
    std::vector<std::string> kept;
    std::vector<std::string> stay;
    for (const std::string& path : candidates) {
        bool out = left.count(path) != 0;
        if (!git) {
            out = leftOutFile(path.substr(path.rfind('/') + 1));
            for (std::string folder = parentOf(path); !folder.empty() && !out; folder = parentOf(folder)) {
                out = leftOutFolder(folder.substr(folder.rfind('/') + 1));
            }
        }
        (out ? stay : kept).push_back(path);
    }
    note(result.notes, stay, git ? "Not sent, as git ignores them there" : "Not sent, as they look like build output or keys");
    return kept;
}

void HostCopy::send(HostFolder& host, const std::vector<std::string>& changed, std::vector<std::string> missing, const std::vector<std::string>& fresh, const Allowed& allowed,
                    const std::atomic<bool>& cancel, Result& result) {
    std::error_code ec;
    if (!fs::is_directory(folder_, ec)) {
        result.error = folder_.u8string() + " is gone";   // a drive that was taken out: nobody deleted these files
        return;
    }
    std::vector<std::string> added = wanted(host, fresh, result);
    std::vector<std::string> large;
    std::vector<std::string> scripts;
    const auto lost = [&](const HostFolder::Change& change) {
        if (cancel || host.ended()) {
            result.error = cancel ? "stopped" : change.error;
        } else {
            result.notes.push_back("Not changed on the host: " + change.error);
        }
        return !result.error.empty();
    };

    // One that is missing and one that is new with the same bytes: it was renamed, and keeps its mode there.
    std::map<std::string, std::string> bySum;
    for (const std::string& path : missing) {
        bySum.emplace(entries_[path].sum, path);
    }
    for (std::size_t i = 0; i < added.size() && !bySum.empty() && result.error.empty(); ++i) {
        std::string bytes;
        Here here;
        if (!readHere(added[i], bytes, here)) {
            continue;
        }
        const auto from = bySum.find(Sha256::of(bytes));
        if (from == bySum.end() || cancel) {
            continue;
        }
        const HostFolder::Change change = host.rename(from->second, added[i], from->first);
        if (change.is == HostFolder::Change::Is::Done) {
            const std::string old = from->second;
            Entry entry = entries_[old];
            entry.stamp = change.stamp;
            entry.time = here.time;
            record(added[i], entry);
            forget(old);
            missing.erase(std::find(missing.begin(), missing.end(), old));
            result.sent.push_back(added[i]);
            result.deleted.push_back(old);
            added[i].clear();
        } else if (change.is == HostFolder::Change::Is::Failed && lost(change)) {
            return;
        }
        bySum.erase(from);
    }

    // Deleted before written: a file may take the place of a folder, or the other way round.
    const bool many = missing.size() > limits_.deletes || (missing.size() > 1 && missing.size() == entries_.size());   // or all there is
    if (many && allowed.deletes == Allowed::Deletes::Ask) {
        result.askDeletes = missing;
    } else if (allowed.deletes == Allowed::Deletes::Restore && !missing.empty()) {
        if (!host.read(missing, limits_.fileBytes, [&](const Fetched& file, std::string& bytes) {
                if (file.error.empty()) {
                    writeHere(missing[file.at], file, bytes, std::nullopt, result);
                }
            }, result.error)) {
            return;
        }
    } else {
        std::set<std::string> folders;
        for (const std::string& path : missing) {
            if (!result.error.empty()) {
                return;
            }
            const HostFolder::Change change = host.remove(path, entries_[path].sum);
            if (change.is == HostFolder::Change::Is::Done) {
                forget(path);
                result.deleted.push_back(path);
                for (std::string folder = parentOf(path); !folder.empty(); folder = parentOf(folder)) {
                    std::error_code ec;
                    if (!fs::exists(local(folder), ec)) {
                        folders.insert(folder);
                    }
                }
            } else if (change.is == HostFolder::Change::Is::Conflict) {
                // Changed there: it comes back.
                host.read({path}, limits_.fileBytes, [&](const Fetched& file, std::string& bytes) {
                    if (file.error.empty()) {
                        writeHere(path, file, bytes, std::nullopt, result);
                    }
                }, result.error);
            } else if (lost(change)) {
                return;
            }
        }
        for (auto it = folders.rbegin(); it != folders.rend() && result.error.empty(); ++it) {
            host.removeFolder(*it);   // with something in it, it stays
        }
    }

    for (const std::vector<std::string>* paths : {&changed, static_cast<const std::vector<std::string>*>(&added)}) {
        for (const std::string& path : *paths) {
            if (path.empty() || !result.error.empty()) {
                continue;
            }
            if (cancel) {
                result.error = "stopped";
                return;
            }
            std::string bytes;
            Here here;
            const std::optional<Here> now = find(path);
            if (now && now->size > limits_.fileBytes) {
                large.push_back(path);
                continue;
            }
            if (!readHere(path, bytes, here)) {
                continue;   // it is being written: the watcher tells again
            }
            const auto entry = entries_.find(path);
            const bool known = entry != entries_.end();
            const std::string sum = Sha256::of(bytes);
            const HostFolder::Change change = host.write(path, known ? entry->second.sum : std::string(), bytes);
            if (change.is == HostFolder::Change::Is::Done) {
                if (!known && bytes.rfind("#!", 0) == 0 && bytes.find("\r\n") < bytes.find('\n')) {
                    scripts.push_back(path);
                }
                record(path, Entry{known && entry->second.executable, sum, bytes.size(), change.stamp, here.time, 0}, bytes);
                result.sent.push_back(path);
            } else if (change.is == HostFolder::Change::Is::Conflict) {
                refused(host, path, result);
            } else if (lost(change)) {
                return;
            }
        }
    }
    note(result.notes, large, "Not sent, as they are over " + std::to_string(limits_.fileBytes >> 20) + " MB");
    note(result.notes, scripts, "Scripts with Windows line ends don't run on Linux");
}

void HostCopy::refused(HostFolder& host, const std::string& path, Result& result) {
    host.read({path}, limits_.fileBytes, [&](const Fetched& file, std::string& bytes) {
        if (file.error.empty() || file.error == Fetched::kGone) {
            addConflict(path, file, std::move(bytes), result);
        } else {
            result.notes.push_back("Not sent, as something else has the name there: " + shown(path) + " (" + file.error + ")");
        }
    }, result.error);
}

void HostCopy::addConflict(const std::string& path, const Fetched& file, std::string bytes, Result& result) {
    Conflict conflict;
    conflict.path = path;
    conflict.gone = !file.error.empty();
    conflict.sum = conflict.gone ? std::string() : file.sum;
    conflict.stamp = file.stamp;
    conflict.executable = file.executable;
    conflict.theirs = std::move(bytes);
    const auto entry = entries_.find(path);
    conflict.base = entry != entries_.end() ? baseOf(entry->second) : std::string();
    result.conflicts.push_back(path);
    std::lock_guard<std::mutex> lock(mutex_);
    conflicts_[path] = std::move(conflict);
}

std::vector<std::string> HostCopy::conflicts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> paths;
    for (const auto& [path, conflict] : conflicts_) {
        paths.push_back(path);
    }
    return paths;
}

std::optional<HostCopy::Conflict> HostCopy::conflict(const std::string& path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = conflicts_.find(path);
    return found == conflicts_.end() ? std::nullopt : std::optional<Conflict>(found->second);
}

void HostCopy::dropConflict(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    conflicts_.erase(path);
}

bool HostCopy::keepMine(const std::string& path, const std::string& sum) {
    const std::optional<Conflict> conflict = this->conflict(path);
    if (!conflict || conflict->sum != sum) {
        return false;
    }
    if (conflict->gone) {
        forget(path);
    } else {
        // Time 0: what is here is another one, whatever its size.
        record(path, Entry{conflict->executable, conflict->sum, conflict->theirs.size(), conflict->stamp, 0, 0}, conflict->theirs);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    conflicts_.erase(path);
    return true;
}

bool HostCopy::takeTheirs(const std::string& path, std::string& error) {
    const std::optional<Conflict> conflict = this->conflict(path);
    if (!conflict) {
        error = "there is no conflict in " + path;
        return false;
    }
    checked_.clear();
    Result result;
    if (conflict->gone) {
        removeHere(path, result);
    } else {
        Fetched file;
        file.executable = conflict->executable;
        file.sum = conflict->sum;
        file.stamp = conflict->stamp;
        writeHere(path, file, conflict->theirs, find(path), result);
    }
    if (!result.notes.empty()) {
        error = result.notes.front();
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    conflicts_.erase(path);
    return true;
}

} // namespace remote
