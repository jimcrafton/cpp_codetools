#include "ProfileStore.h"

#include <algorithm>
#include <ctime>
#include <system_error>

namespace codetools
{
    namespace
    {
        constexpr const char* kExtension = ".ctprofile";
        constexpr const char* kStampShape = "0000-00-00 00-00-00 ";   // 0: a digit

        constexpr const char* kSources = ".sources";

        bool ours(const std::filesystem::path& file, const char* extension = kExtension)
        {
            const std::string name = file.filename().u8string();
            const std::string shape = kStampShape;
            if (file.extension() != extension || name.size() <= shape.size())
            {
                return false;
            }
            for (std::size_t i = 0; i < shape.size(); ++i)
            {
                const bool digit = name[i] >= '0' && name[i] <= '9';
                if (shape[i] == '0' ? !digit : name[i] != shape[i])
                {
                    return false;
                }
            }
            return true;
        }
    }

    std::filesystem::path ProfileStore::newFile(const std::filesystem::path& program, std::chrono::system_clock::time_point at) const
    {
        const std::time_t seconds = std::chrono::system_clock::to_time_t(at);
        std::tm local{};
        ::localtime_s(&local, &seconds);
        char stamp[32] = {};
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H-%M-%S ", &local);
        const std::string name = stamp + program.stem().u8string();
        std::filesystem::path file = folder_ / std::filesystem::u8path(name + kExtension);
        std::error_code ec;
        for (std::size_t i = 2; std::filesystem::exists(file, ec); ++i)
        {
            file = folder_ / std::filesystem::u8path(name + " (" + std::to_string(i) + ")" + kExtension);
        }
        return file;
    }

    std::filesystem::path ProfileStore::sourcesOf(const std::filesystem::path& file)
    {
        std::filesystem::path folder = file;
        return folder.replace_extension(kSources);
    }

    std::vector<std::filesystem::path> ProfileStore::files() const
    {
        std::vector<std::filesystem::path> found;
        std::error_code ec;
        for (std::filesystem::directory_iterator at(folder_, ec), end; !ec && at != end; at.increment(ec))
        {
            if (ours(at->path()))
            {
                found.push_back(at->path());
            }
        }
        std::sort(found.begin(), found.end(), [](const std::filesystem::path& a, const std::filesystem::path& b) { return b < a; });   // by time: names start with it
        return found;
    }

    void ProfileStore::tidy() const
    {
        std::error_code ec;
        const std::vector<std::filesystem::path> kept = files();
        for (std::size_t i = kKept; i < kept.size(); ++i)
        {
            std::filesystem::remove(kept[i], ec);
        }
        const std::string prefix = kWorkPrefix;
        std::vector<std::filesystem::path> left;
        for (std::filesystem::directory_iterator at(folder_, ec), end; !ec && at != end; at.increment(ec))
        {
            std::error_code gone;
            if (at->is_directory(gone) && at->path().filename().u8string().compare(0, prefix.size(), prefix) == 0 &&
                std::filesystem::last_write_time(at->path(), gone) + std::chrono::hours(24) < std::filesystem::file_time_type::clock::now() && !gone)
            {
                left.push_back(at->path());
            }
            std::filesystem::path profile = at->path();
            if (ours(at->path(), kSources) && at->is_directory(gone) && !std::filesystem::exists(profile.replace_extension(kExtension), gone) && !gone)
            {
                left.push_back(at->path());
            }
        }
        for (const std::filesystem::path& folder : left)
        {
            std::filesystem::remove_all(folder, ec);
        }
    }
}
