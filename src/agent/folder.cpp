#include "folder.h"

#include <mcp/json.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <utility>

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

namespace agent {

namespace {

constexpr std::size_t kPiece = 256u * 1024u;

// Without links; empty: errno.
std::string realPath(const std::string& path) {
    char* real = ::realpath(path.c_str(), nullptr);
    const std::string result = real == nullptr ? std::string() : real;
    std::free(real);
    return result;
}

std::string home() {
    const char* given = std::getenv("HOME");
    return given == nullptr || given[0] != '/' ? std::string() : realPath(given);
}

std::size_t numberIn(const json5::value& given) {
    const double number = given.is_number() ? given.get<double>() : -1;
    return number >= 0 && number <= 1e15 ? static_cast<std::size_t>(number) : 0;
}

std::string fieldsOf(mcp::ResultBuilder& builder) {
    return mcp::toJsonText(builder.finish());
}

} // namespace

std::string openProblem(const std::string& path, std::string& real) {
    if (path.empty() || path[0] != '/' || (real = realPath(path)).empty()) {
        return why("the folder can't be opened");
    }
    if (const std::string refusal = remote::folderRefusal(real, home()); !refusal.empty()) {
        return real + " can't be opened: " + refusal;
    }
    if (real != path) {
        return "the folder is really " + real;   // the user said yes to another name
    }
    if (Folder folder; !folder.openExisting(path)) {
        return why("the folder can't be opened");
    }
    return {};
}

FolderJob::FolderJob(remote::Link& link, const remote::Message& request, const build::Environment& env)
    : Job(link, request.channel), path_(request.text("path")), env_(env), folder_(path_) {
    worker_ = std::thread(&FolderJob::run, this);
}

FolderJob::~FolderJob() {
    kill();
    worker_.join();
}

void FolderJob::kill() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        killed_ = true;
    }
    changed_.notify_all();
}

bool FolderJob::message(remote::Message& message) {
    if (message.type == "kill") {
        kill();
        return true;
    }
    Request request;
    request.type = message.type;
    request.path = message.text("path");
    request.to = message.text("to");
    request.old = message.text("old");
    request.size = numberIn(message.field("size"));
    request.limit = numberIn(message.field("limit"));
    request.executable = message.field("executable").get_bool(false);
    request.data = std::move(message.data);
    const bool data = !request.data.empty();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        requests_.push_back(std::move(request));
    }
    changed_.notify_all();
    return !data;
}

bool FolderJob::next(Request& request) {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait(lock, [this]() { return killed_ || !requests_.empty(); });
    if (killed_) {
        return false;
    }
    request = std::move(requests_.front());
    requests_.pop_front();
    return true;
}

bool FolderJob::take(std::size_t size, std::string& bytes) {
    while (bytes.size() < size) {
        Request piece;
        if (!next(piece) || piece.type != "data" || piece.data.size() > size - bytes.size()) {
            return false;
        }
        bytes += piece.data;
        link_.consumed(channel_, piece.data.size());
    }
    return true;
}

bool FolderJob::list() {
    std::string text;
    bool there = true;
    const auto send = [&]() {
        there = there && link_.sendData(channel_, "data", text.data(), text.size());
        text.clear();
    };
    const ProjectFolder::ListResult result = folder_.list(env_, killed_, [&](const remote::Listed& file) {
        text += file.text();
        if (text.size() >= kPiece) {
            send();
        }
    });
    send();
    mcp::ResultBuilder fields(result.error.empty());
    fields.boolean("git", result.git).str("note", result.note);
    if (!result.error.empty()) {
        fields.str("error", result.error);
    }
    return link_.send(channel_, "result", fieldsOf(fields)) && there;
}

bool FolderJob::read(const std::string& names, std::size_t limit) {
    std::string text;
    std::string bytes;
    std::size_t index = 0;
    for (std::size_t at = 0, end = 0; (end = names.find('\0', at)) != std::string::npos && !killed_; at = end + 1, ++index) {
        remote::Fetched header;
        header.at = index;
        folder_.read(names.substr(at, end - at), limit < remote::kMaxFile ? limit : remote::kMaxFile, header, bytes);
        text += header.text();
        text += bytes;
        if (text.size() >= kPiece) {
            if (!link_.sendData(channel_, "data", text.data(), text.size())) {
                return false;
            }
            text.clear();
        }
    }
    return link_.sendData(channel_, "data", text.data(), text.size()) && link_.send(channel_, "result", "{\"ok\":true}");
}

bool FolderJob::ignored(const std::string& names) {
    std::string found;
    const bool git = folder_.ignored(env_, killed_, names, found);
    found = git ? found : std::string();
    return link_.sendData(channel_, "data", found.data(), found.size()) && link_.send(channel_, "result", git ? "{\"ok\":true,\"git\":true}" : "{\"ok\":true}");
}

void FolderJob::answer(const Change& change) {
    mcp::ResultBuilder fields(change.is == Change::Is::Done);
    fields.str("sum", change.sum).str("stamp", change.stamp);
    if (change.is == Change::Is::Conflict) {
        fields.boolean("conflict", true).boolean("other", change.other);
    } else if (change.is == Change::Is::Failed) {
        fields.str("error", change.error);
    }
    link_.send(channel_, "result", fieldsOf(fields));
}

bool FolderJob::serve(const Request& request) {
    if (request.type == "list") {
        return list();
    }
    std::string bytes;
    if (request.type == "read") {
        return request.size <= kMaxNames && take(request.size, bytes) && read(bytes, request.limit);
    }
    if (request.type == "ignored") {
        return request.size <= kMaxNames && take(request.size, bytes) && ignored(bytes);
    }
    if (request.type == "write") {
        // All of it first: with half a file nothing is begun.
        if (request.size > remote::kMaxFile || !take(request.size, bytes)) {
            return false;
        }
        answer(folder_.write(request.path, request.old, bytes, request.executable));
    } else if (request.type == "delete") {
        answer(folder_.remove(request.path, request.old));
    } else if (request.type == "rename") {
        answer(folder_.rename(request.path, request.to, request.old));
    } else if (request.type == "remove-folder") {
        answer(folder_.removeFolder(request.path));
    } else {
        return false;
    }
    return true;
}

void FolderJob::run() {
    std::string real;
    std::string error = openProblem(path_, real);
    if (error.empty()) {
        link_.send(channel_, "opened");
        Request request;
        while (next(request)) {
            if (!serve(request)) {
                error = killed_ ? std::string() : "a request that can't be read";
                break;
            }
        }
        real.clear();
    }
    mcp::ResultBuilder fields(error.empty());
    if (!error.empty()) {
        fields.str("error", error).str("real", real);
    }
    end(fieldsOf(fields));
}

BrowseJob::BrowseJob(remote::Link& link, const remote::Message& request) : Job(link, request.channel), path_(request.text("path")) {
    worker_ = std::thread(&BrowseJob::run, this);
}

BrowseJob::~BrowseJob() {
    kill();
    worker_.join();
}

bool BrowseJob::message(remote::Message& message) {
    if (message.type == "kill") {
        kill();
    }
    return true;
}

void BrowseJob::run() {
    const std::string own = home();
    const std::string path = path_.empty() ? own : path_[0] == '/' ? realPath(path_) : std::string();
    DIR* all = path.empty() ? nullptr : ::opendir(path.c_str());
    if (all == nullptr) {
        mcp::ResultBuilder fields(false);
        fields.str("error", why("the folder can't be opened"));
        end(fieldsOf(fields));
        return;
    }
    std::vector<std::string> names;
    bool more = false;
    while (const dirent* entry = killed_ || more ? nullptr : ::readdir(all)) {
        const std::string name = entry->d_name;
        struct stat info {};
        if (name != "." && name != ".." && ::fstatat(::dirfd(all), name.c_str(), &info, 0) == 0 && S_ISDIR(info.st_mode)) {
            more = names.size() == kMaxNames;
            if (!more) {
                names.push_back(name);
            }
        }
    }
    ::closedir(all);
    std::sort(names.begin(), names.end());
    std::string text;
    for (const std::string& name : names) {
        text += name;
        text += '\0';
    }
    link_.sendData(channel_, "data", text.data(), text.size());
    mcp::ResultBuilder fields;
    fields.str("path", path).str("refusal", remote::folderRefusal(path, own)).boolean("more", more);
    end(fieldsOf(fields));
}

} // namespace agent
