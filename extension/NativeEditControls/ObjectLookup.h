#pragma once

#include <cmakemodel/objectfiles.h>

#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // Which object file of a source the analyses should read.
    struct ObjectChoice
    {
        enum class Status
        {
            Unavailable, // not a CMake project: nothing says where objects would be
            NotBuilt,    // no configuration has built it
            OutOfDate,   // built, but the source or something it includes changed since (path: the newest of them)
            Found,       // built and up to date
        };

        Status status = Status::Unavailable;
        std::string path;
        std::string configuration;
        std::vector<std::string> built;   // every configuration with an object file, sorted
    };

    // Picks among `candidates` (the object files that exist, one per configuration). An object is up to date when it
    // is at least as new as every file in `inputs` (the source and the project files it includes; ones missing from
    // disk are ignored). Of the up-to-date ones `preferred` wins when it is among them, else the most recently built.
    ObjectChoice chooseObjectFile(const std::vector<cmakemodel::ObjectFile>& candidates, const std::vector<std::string>& inputs,
                                  const std::string& preferred = std::string());
}
