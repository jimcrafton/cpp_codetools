// SHA-256, for telling whether two copies of a file are the same (the agent on a host, pushed files).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace remote {

class Sha256 {
public:
    Sha256();
    void add(const void* data, std::size_t size);
    // 64 hexadecimal digits. Once.
    std::string finish();

    static std::string of(const std::string& data);

private:
    static constexpr std::size_t kBlock = 64;

    void block(const unsigned char* data);

    std::array<std::uint32_t, 8> state_;
    std::array<unsigned char, kBlock> buffer_{};
    std::size_t buffered_ = 0;
    std::uint64_t total_ = 0;
};

} // namespace remote
