// What the debugger knows about bob programs: the runtime functions a trap ends up in, and what their arguments say.
#pragma once

#include <cstdint>
#include <string>

namespace dbg {

// Called with the reason alone: bobRuntimeTrap(int32 reason).
inline constexpr const char* kBobTrapFunction = "bobRuntimeTrap";
// bobContractFailed(int32 part, char* message, char* text, char* file, int32 line, int32 column): `check that:` too.
inline constexpr const char* kBobContractFunction = "bobContractFailed";

// The text for a reason ("index out of range"), for a program built by a bobc from before 2026-12-28, whose runtime has no
// bobTrapReasonText to read; "trap reason N" for one this table doesn't know. New reasons aren't added here.
std::string bobTrapText(std::int32_t reason);
// "precondition failed in 'Robot move:': steps <= self remaining".
std::string bobContractText(std::int32_t part, const std::string& message, const std::string& text);

} // namespace dbg
