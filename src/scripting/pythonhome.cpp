#include <scripting/scriptconsole.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace scripting
{
    std::filesystem::path executableDirectory()
    {
        std::wstring path(MAX_PATH, L'\0');
        while (true)
        {
            const DWORD length = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
            if (length == 0)
            {
                return {};
            }
            if (length < path.size())
            {
                path.resize(length);
                return std::filesystem::path(path).parent_path();
            }
            path.resize(path.size() * 2);
        }
    }

    std::filesystem::path findPythonHome(const std::filesystem::path& executableDir, const std::filesystem::path& developmentHome)
    {
        const std::filesystem::path bundled = executableDir / "claude" / "python";
        std::error_code ignored;
        if (!executableDir.empty() && std::filesystem::exists(bundled / "Lib" / "os.py", ignored))
        {
            return bundled;
        }
        return developmentHome;
    }
}
