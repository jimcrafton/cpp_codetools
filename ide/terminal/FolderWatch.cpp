#include "FolderWatch.h"

#include <paths/paths.h>

#include <windows.h>

#include <future>
#include <stdexcept>

namespace codetools
{
    namespace
    {
        std::wstring keyOf(const std::filesystem::path& path)
        {
            std::wstring key = path.wstring();
            ::CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));
            return key;
        }

        unsigned long long numberOf(const FILETIME& time)
        {
            return (static_cast<unsigned long long>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
        }

        bool isThere(const std::filesystem::path& path)
        {
            return ::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
        }
    }

    void FolderWatch::HandleCloser::operator()(void* handle) const
    {
        ::CloseHandle(handle);
    }

    FolderWatch::~FolderWatch()
    {
        stop();
    }

    void FolderWatch::start(const std::filesystem::path& folder, std::vector<std::filesystem::path> skipped)
    {
        stop();
        folder_ = folder;
        skipped_ = std::move(skipped);
        seen_.clear();
        buildFolders_.clear();
        dropped_ = false;
        stopped_ = false;
        done_ = nullptr;
        FILETIME now{};
        ::GetSystemTimeAsFileTime(&now);
        started_ = numberOf(now);
        end_.reset(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!end_)
        {
            throw std::runtime_error("FolderWatch::start: no event");
        }
        std::promise<void> ready;
        thread_ = std::thread([this, &ready]() { run([&ready]() { ready.set_value(); }); });
        ready.get_future().wait();
    }

    void FolderWatch::finish(Handler done)
    {
        if (!thread_.joinable())
        {
            throw std::runtime_error("FolderWatch::finish: not started");
        }
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            done_ = std::move(done);
        }
        ::SetEvent(end_.get());
    }

    void FolderWatch::stop()
    {
        stopped_ = true;
        if (thread_.joinable())
        {
            ::SetEvent(end_.get());
            thread_.join();
        }
    }

    void FolderWatch::run(const std::function<void()>& ready)
    {
        // Shared for everything, so nothing the command does to the folder fails because of this.
        const HANDLE opened = ::CreateFileW(folder_.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        const Handle directory(opened == INVALID_HANDLE_VALUE ? nullptr : opened);
        const Handle arrived(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
        std::vector<unsigned char> buffer(kBufferBytes);
        OVERLAPPED overlapped{};
        overlapped.hEvent = arrived.get();
        const auto ask = [&]() {
            ::ResetEvent(arrived.get());
            constexpr DWORD kWhat = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE;
            return directory && arrived &&
                   ::ReadDirectoryChangesExW(directory.get(), buffer.data(), kBufferBytes, TRUE, kWhat, nullptr, &overlapped, nullptr,
                                             ReadDirectoryNotifyExtendedInformation) != FALSE;
        };
        bool asking = ask();
        dropped_ = !asking;
        ready();
        bool ending = false;
        ULONGLONG until = 0;
        while (asking && (!ending || ::GetTickCount64() < until))
        {
            const HANDLE handles[] = {arrived.get(), end_.get()};
            const DWORD got = ending ? ::WaitForSingleObject(arrived.get(), kSettleMs) : ::WaitForMultipleObjects(2, handles, FALSE, INFINITE);
            if (got == WAIT_OBJECT_0)
            {
                DWORD bytes = 0;
                asking = false;
                const bool read = ::GetOverlappedResult(directory.get(), &overlapped, &bytes, FALSE) != FALSE;
                if (read && bytes > 0)
                {
                    take(buffer.data());
                }
                else
                {
                    dropped_ = true;   // more changed than Windows kept (ERROR_NOTIFY_ENUM_DIR, or no bytes)
                }
                // What failed for another reason (the folder is gone) would fail again.
                if (read || ::GetLastError() == ERROR_NOTIFY_ENUM_DIR)
                {
                    asking = ask();
                    dropped_ = dropped_ || !asking;
                }
            }
            else if (!ending && got == WAIT_OBJECT_0 + 1)
            {
                ending = true;
                until = ::GetTickCount64() + kMaxSettleMs;
            }
            else
            {
                break;
            }
            if (stopped_)
            {
                break;
            }
        }
        if (asking)
        {
            DWORD ignored = 0;
            ::CancelIoEx(directory.get(), &overlapped);
            ::GetOverlappedResult(directory.get(), &overlapped, &ignored, TRUE);   // the buffer is Windows' until then
        }
        ::WaitForSingleObject(end_.get(), INFINITE);
        if (stopped_)
        {
            return;
        }
        FolderChanges result = changes();
        Handler done;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            done = std::move(done_);
        }
        if (!stopped_ && done)
        {
            done(std::move(result));
        }
    }

    void FolderWatch::take(const unsigned char* buffer)
    {
        for (const unsigned char* at = buffer;;)
        {
            const auto& info = *reinterpret_cast<const FILE_NOTIFY_EXTENDED_INFORMATION*>(at);
            if ((info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
            {
                const std::filesystem::path path = folder_ / std::wstring(info.FileName, info.FileNameLength / sizeof(wchar_t));
                const std::wstring key = keyOf(path);
                if (seen_.count(key) == 0 && !skips(path))
                {
                    if (seen_.size() == kMaxPaths)
                    {
                        dropped_ = true;
                    }
                    else
                    {
                        seen_[key] = Seen{path, info.Action == FILE_ACTION_ADDED || info.Action == FILE_ACTION_RENAMED_NEW_NAME};
                    }
                }
            }
            if (info.NextEntryOffset == 0)
            {
                return;
            }
            at += info.NextEntryOffset;
        }
    }

    bool FolderWatch::skips(const std::filesystem::path& path)
    {
        for (const std::filesystem::path& folder : skipped_)
        {
            if (!folder.empty() && paths::isUnder(path.wstring(), folder.wstring()))
            {
                return true;
            }
        }
        // .git may be a file (a worktree's): that is git's too.
        for (const std::filesystem::path& part : path.lexically_relative(folder_))
        {
            if (keyOf(part) == L".git")
            {
                return true;
            }
        }
        return false;
    }

    FolderChanges FolderWatch::changes()
    {
        if (dropped_)
        {
            walk(folder_);
        }
        FolderChanges result;
        result.incomplete = dropped_;
        for (const auto& [key, seen] : seen_)
        {
            // Asked now, not when it changed: the command may have made the folder a build folder after writing in it.
            bool built = false;
            for (std::filesystem::path at = seen.path.parent_path(); !built && at.native().size() > folder_.native().size(); at = at.parent_path())
            {
                const auto [found, added] = buildFolders_.try_emplace(keyOf(at), false);
                if (added)
                {
                    found->second = isThere(at / "CMakeCache.txt");
                }
                built = found->second;
            }
            const bool there = !built && isThere(seen.path);
            if (!built && (there || !seen.createdHere))   // made and deleted again: nothing changed
            {
                result.files.push_back({seen.path, !there});
            }
        }
        return result;
    }

    void FolderWatch::walk(const std::filesystem::path& folder)
    {
        WIN32_FIND_DATAW found{};
        const HANDLE search = ::FindFirstFileExW((folder / "*").c_str(), FindExInfoBasic, &found, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (search == INVALID_HANDLE_VALUE)
        {
            return;
        }
        std::vector<std::filesystem::path> inside;
        do
        {
            const std::wstring name = found.cFileName;
            const std::filesystem::path path = folder / name;
            if (name == L"." || name == L".." || skips(path))
            {
                continue;
            }
            if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
            {
                // Not through links: they can lead out of the folder, and to another computer.
                if ((found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0 && !isThere(path / "CMakeCache.txt"))
                {
                    inside.push_back(path);
                }
            }
            else if (numberOf(found.ftLastWriteTime) >= started_ || numberOf(found.ftCreationTime) >= started_)
            {
                seen_.try_emplace(keyOf(path), Seen{path, false});
            }
        } while (!stopped_ && ::FindNextFileW(search, &found));
        ::FindClose(search);
        for (const std::filesystem::path& next : inside)
        {
            if (stopped_)
            {
                return;
            }
            walk(next);
        }
    }
}
