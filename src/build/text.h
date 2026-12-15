// UTF-8 <-> UTF-16 for the build lib (std + Win32 only, so not newui/utils.h).
#pragma once

#include <string>

namespace build::text {

std::wstring widen(const std::string& s);
std::string narrow(const std::wstring& w);
// Valid UTF-8 as is; anything else read as the OEM code page (what console tools write to a pipe).
std::string toUtf8(const std::string& bytes);
// The process environment variable, UTF-8; empty when unset.
std::string getEnv(const std::string& name);
std::string lower(std::string s);
std::string trim(const std::string& s);

} // namespace build::text
