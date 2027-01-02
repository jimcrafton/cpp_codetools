// The events of a Windows trace (.etl) that a CPU profile needs, from their bytes.
#pragma once

#include <profile/trace.h>

#include <cstddef>
#include <cstdint>

namespace profile {

struct EtlEvent {
    std::uint32_t provider = 0;   // the first part of its GUID, which is enough to tell ours apart
    std::uint8_t opcode = 0;
    std::uint8_t version = 0;
    std::uint64_t time = 0;
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

enum class EtlResult {
    Used,
    Ignored,        // not one a CPU profile needs
    Damaged,        // shorter than it must be
    CachedStack,    // names a stack stored elsewhere (Windows 10 21H2 and later can do so): not supported
};

// Hands the event to `builder`. For 64-bit traces only.
EtlResult addEtlEvent(const EtlEvent& event, TraceBuilder& builder);

} // namespace profile
