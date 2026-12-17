#include "StateFile.h"

#include <fstream>
#include <iterator>

namespace codetools::statefile
{
    bool read(const std::filesystem::path& path, std::string& text)
    {
        std::ifstream in(path, std::ios::binary);
        if (path.empty() || !in)
        {
            return false;
        }
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        return !in.bad();
    }

    bool write(const std::filesystem::path& path, const std::string& text)
    {
        if (path.empty())
        {
            return false;
        }
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::filesystem::path temp = path;
        temp += L".tmp";
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            out << text;
            out.flush();
            if (!out)
            {
                return false;
            }
        }
        std::filesystem::rename(temp, path, ec);
        if (ec)
        {
            std::error_code ignored;
            std::filesystem::remove(temp, ignored);
            return false;
        }
        return true;
    }
}
