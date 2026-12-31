#include "ProfileSource.h"

#include <windows.h>

#include <bcrypt.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace codetools
{
    using profile::Checksum;

    SourceState sourceState(const profile::Profile::SourceFile& file)
    {
        std::ifstream in(std::filesystem::u8path(file.path), std::ios::binary);
        if (!in)
        {
            return SourceState::Missing;
        }
        BCRYPT_ALG_HANDLE algorithm = nullptr;   // a constant of Windows: nothing to close
        switch (file.checksum.kind)
        {
        case Checksum::Kind::Md5: algorithm = BCRYPT_MD5_ALG_HANDLE; break;
        case Checksum::Kind::Sha1: algorithm = BCRYPT_SHA1_ALG_HANDLE; break;
        case Checksum::Kind::Sha256: algorithm = BCRYPT_SHA256_ALG_HANDLE; break;
        default: return SourceState::Unknown;
        }
        std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
        std::vector<std::uint8_t> now(file.checksum.bytes.size());
        const NTSTATUS status = ::BCryptHash(algorithm, nullptr, 0, reinterpret_cast<PUCHAR>(text.data()), static_cast<ULONG>(text.size()), now.data(),
                                             static_cast<ULONG>(now.size()));
        if (status < 0)
        {
            return SourceState::Unknown;   // not a checksum of that kind
        }
        return now == file.checksum.bytes ? SourceState::Same : SourceState::Changed;
    }
}
