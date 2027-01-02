#include "ProfileSource.h"

#include <git/client.h>
#include <paths/paths.h>
#include <profile/aggregate.h>

#include <windows.h>

#include <bcrypt.h>

#include <fstream>
#include <iterator>
#include <set>
#include <system_error>

namespace codetools
{
    using profile::Checksum;

    namespace
    {
        constexpr std::uintmax_t kMostBytes = 32u << 20;   // a longer source isn't kept

        std::optional<std::string> bytesOf(const std::filesystem::path& file)
        {
            if (!mayRead(file))
            {
                return std::nullopt;
            }
            std::ifstream in(file, std::ios::binary);
            if (!in)
            {
                return std::nullopt;
            }
            return std::string{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
        }

        // Same, Changed or Unknown.
        SourceState compare(const Checksum& checksum, const std::string& bytes)
        {
            BCRYPT_ALG_HANDLE algorithm = nullptr;   // a constant of Windows: nothing to close
            switch (checksum.kind)
            {
            case Checksum::Kind::Md5: algorithm = BCRYPT_MD5_ALG_HANDLE; break;
            case Checksum::Kind::Sha1: algorithm = BCRYPT_SHA1_ALG_HANDLE; break;
            case Checksum::Kind::Sha256: algorithm = BCRYPT_SHA256_ALG_HANDLE; break;
            default: return SourceState::Unknown;
            }
            std::vector<std::uint8_t> now(checksum.bytes.size());
            const NTSTATUS status = ::BCryptHash(algorithm, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                                                 static_cast<ULONG>(bytes.size()), now.data(), static_cast<ULONG>(now.size()));
            if (status < 0)
            {
                return SourceState::Unknown;   // not a checksum of that kind
            }
            return now == checksum.bytes ? SourceState::Same : SourceState::Changed;
        }

        // A kept copy's name: nothing of the source's own name or folder.
        std::string keptName(const Checksum& checksum)
        {
            constexpr const char* kDigits = "0123456789abcdef";
            std::string name;
            for (const std::uint8_t byte : checksum.bytes)
            {
                name += kDigits[byte >> 4];
                name += kDigits[byte & 15];
            }
            return name;
        }

        // An opened profile can say anything, and this becomes an argument of git's.
        bool isCommit(const std::string& text)
        {
            return text.size() >= 40 && text.size() <= 64 && text.find_first_not_of("0123456789abcdef") == std::string::npos;
        }

        // The file's path in the repository, spelled as on disk: a PDB can have it in lower case. "" when it isn't in there.
        std::string pathInRepository(const git::Client& git, const std::filesystem::path& file)
        {
            std::error_code ec;
            const std::filesystem::path root = std::filesystem::weakly_canonical(git.repository().root, ec);
            const std::filesystem::path whole = ec ? std::filesystem::path() : std::filesystem::weakly_canonical(file, ec);
            const std::filesystem::path relative = ec ? std::filesystem::path() : whole.lexically_relative(root);
            const std::string path = relative.generic_u8string();
            return path.empty() || path == "." || path.compare(0, 2, "..") == 0 ? std::string() : path;
        }

        std::string withCrLf(const std::string& text)
        {
            std::string made;
            made.reserve(text.size() + text.size() / 32);
            for (std::size_t i = 0; i < text.size(); ++i)
            {
                if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r'))
                {
                    made += '\r';
                }
                made += text[i];
            }
            return made;
        }

        std::set<std::string> namesIn(const std::string& output)   // of a command with -z
        {
            std::set<std::string> names;
            for (std::size_t at = 0; at < output.size();)
            {
                const std::size_t end = output.find('\0', at);
                names.insert(output.substr(at, end == std::string::npos ? end : end - at));
                at = end == std::string::npos ? output.size() : end + 1;
            }
            return names;
        }

        // The files the commit has as they are on disk now.
        std::set<std::string> committedFiles(const SourcePlaces& places)
        {
            if (places.git == nullptr || !isCommit(places.commit))
            {
                return {};
            }
            const git::Output all = places.git->query({ "ls-tree", "-r", "-z", "--name-only", "--full-tree", places.commit });
            const git::Output changed = places.git->query({ "diff", "--name-only", "--no-renames", "-z", places.commit, "--" });
            if (!all.ok() || !changed.ok())
            {
                return {};
            }
            std::set<std::string> names = namesIn(all.out);
            for (const std::string& name : namesIn(changed.out))
            {
                names.erase(name);
            }
            return names;
        }
    }

    bool mayRead(const std::filesystem::path& file)
    {
        const paths::PathKind kind = paths::CheckedPath::check(file.wstring()).kind();
        return kind == paths::PathKind::LocalDrive || kind == paths::PathKind::RemoteDrive;
    }

    std::optional<std::string> readSource(const std::string& path)
    {
        return bytesOf(std::filesystem::u8path(path));
    }

    SourceState sourceState(const profile::Profile::SourceFile& file)
    {
        const std::optional<std::string> bytes = bytesOf(std::filesystem::u8path(file.path));
        return bytes ? compare(file.checksum, *bytes) : SourceState::Missing;
    }

    std::optional<std::string> compiledSource(const profile::Profile::SourceFile& file, const SourcePlaces& places)
    {
        const auto compiled = [&file](const std::string& bytes) { return compare(file.checksum, bytes) == SourceState::Same; };
        const std::filesystem::path path = std::filesystem::u8path(file.path);
        if (!mayRead(path))
        {
            return std::nullopt;
        }
        if (std::optional<std::string> bytes = bytesOf(path); bytes && compiled(*bytes))
        {
            return bytes;
        }
        if (!places.kept.empty() && !file.checksum.bytes.empty())
        {
            if (std::optional<std::string> bytes = bytesOf(places.kept / keptName(file.checksum)); bytes && compiled(*bytes))
            {
                return bytes;
            }
        }
        if (places.git == nullptr || !isCommit(places.commit))
        {
            return std::nullopt;
        }
        const std::string inRepository = pathInRepository(*places.git, path);
        if (inRepository.empty())
        {
            return std::nullopt;
        }
        const git::Output blob = places.git->blob(places.commit + ":" + inRepository, true);
        if (!blob.ok())
        {
            return std::nullopt;
        }
        // Whatever the settings for line ends were then.
        if (compiled(blob.out))
        {
            return blob.out;
        }
        std::string windows = withCrLf(blob.out);
        return compiled(windows) ? std::optional<std::string>(std::move(windows)) : std::nullopt;
    }

    std::size_t keepSources(const profile::Profile& profile, const SourcePlaces& places)
    {
        const std::set<std::string> committed = committedFiles(places);
        std::size_t copied = 0;
        for (const profile::Profile::SourceFile& file : profile.files)
        {
            const std::filesystem::path path = std::filesystem::u8path(file.path);
            std::error_code ec;
            if (profile::isSystemSource(file.path) || file.checksum.bytes.empty() || !mayRead(path) || std::filesystem::file_size(path, ec) > kMostBytes || ec ||
                (!committed.empty() && committed.count(pathInRepository(*places.git, path)) != 0))
            {
                continue;
            }
            const std::filesystem::path copy = places.kept / keptName(file.checksum);
            const std::optional<std::string> bytes = bytesOf(path);
            if (!bytes || compare(file.checksum, *bytes) != SourceState::Same || std::filesystem::exists(copy, ec))
            {
                continue;
            }
            std::filesystem::create_directories(places.kept, ec);
            std::ofstream out(copy, std::ios::binary);
            out.write(bytes->data(), static_cast<std::streamsize>(bytes->size()));
            out.close();
            if (out)
            {
                ++copied;
            }
            else
            {
                std::filesystem::remove(copy, ec);   // a full disk: half a file is of no use
            }
        }
        return copied;
    }

    LineMap::LineMap(const std::wstring& before, const std::wstring& after)
    {
        for (const git::LineChange& change : git::changesOf(before, after))
        {
            changes_.push_back(git::turnedAround(change));
        }
    }

    std::optional<std::size_t> LineMap::now(std::size_t line) const
    {
        std::size_t found = 0;
        if (line == 0 || !git::oldLineOf(changes_, line - 1, found))
        {
            return std::nullopt;
        }
        return found + 1;
    }

    std::optional<std::size_t> LineCounts::of(const std::string& path)
    {
        const std::filesystem::path file = std::filesystem::u8path(path);
        if (!mayRead(file))
        {
            return std::nullopt;
        }
        std::error_code noTime;
        std::error_code noSize;
        const std::filesystem::file_time_type written = std::filesystem::last_write_time(file, noTime);
        const std::uintmax_t bytes = std::filesystem::file_size(file, noSize);
        if (noTime || noSize)
        {
            known_.erase(path);
            return std::nullopt;
        }
        const auto known = known_.find(path);
        if (known != known_.end() && known->second.written == written && known->second.bytes == bytes)
        {
            return known->second.lines;
        }
        const std::optional<std::string> text = bytesOf(file);
        if (!text)
        {
            known_.erase(path);
            return std::nullopt;
        }
        ++filesRead_;
        std::size_t lines = text->empty() || text->back() == '\n' ? 0 : 1;
        for (const char at : *text)
        {
            lines += at == '\n' ? 1 : 0;
        }
        known_[path] = { written, bytes, lines };
        return lines;
    }
}
