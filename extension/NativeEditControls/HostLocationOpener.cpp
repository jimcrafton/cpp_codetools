#include "HostLocationOpener.h"

namespace CodeToolsVsix
{
    HostLocationOpener& HostLocationOpener::instance()
    {
        static HostLocationOpener opener;
        return opener;
    }

    bool HostLocationOpener::open(const std::wstring& path, std::size_t line, std::size_t column, std::size_t endLine,
                                  std::size_t endColumn, std::uint64_t mark) const
    {
        const HostOpenLocationCallback callback = callback_.load();
        if (callback == nullptr || path.empty()) {
            return false;
        }
        const HostOpenRangeCallback range = rangeCallback_.load();
        if (range != nullptr && mark != 0 && line > 0) {
            range(path.c_str(), path.size(), static_cast<std::uint64_t>(line), static_cast<std::uint64_t>(column),
                  static_cast<std::uint64_t>(endLine), static_cast<std::uint64_t>(endColumn), mark);
            return true;
        }
        callback(path.c_str(), path.size(), static_cast<std::uint64_t>(line), static_cast<std::uint64_t>(column));
        return true;
    }
}
