#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace cpptools
{
    class IndexSnapshot;
}

namespace CodeToolsVsix
{
    // Switch Header/Source: the other half of a C++ file.
    struct Counterparts
    {
        std::vector<std::string> files;   // UTF-8, the likeliest first; none: there isn't one
        bool certain = false;             // the first is it: nothing to ask
    };

    bool isCppHeader(const std::string& path);
    bool isCppSource(const std::string& path);

    // For a source: the headers with its name (the ones it includes, else beside it), else the ones that declare what it
    // defines. For a header: the source that defines most of what it declares, else the ones with its name. `files`: the ones
    // to look through for a name, absolute; `index` may be null. Any thread.
    Counterparts counterpartsOf(const std::string& path, const std::vector<std::string>& files, const cpptools::IndexSnapshot* index);
}
