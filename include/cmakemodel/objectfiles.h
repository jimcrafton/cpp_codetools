#pragma once

// Where a build leaves the object file of a source: the paths CMake's generators use, looked for on disk.
// The File API does not say (it lists sources, not their outputs).

#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "model.h"

namespace cmakemodel
{
    struct ObjectFile
    {
        std::string path;            // forward slashes
        std::string configuration;   // "Debug"
        std::filesystem::file_time_type modified;
    };

    class ObjectFileIndex
    {
    public:
        explicit ObjectFileIndex(const Model& model);

        // The object files that exist for `source`, one per configuration built (a Visual Studio or Ninja
        // Multi-Config build dir keeps each configuration's; a Ninja or Makefiles one has the single configuration it was
        // configured with).
        // Empty for a file no target lists, or one never built. Reads the disk on every call.
        std::vector<ObjectFile> find(const std::string& source) const;

    private:
        struct Owner
        {
            std::string target;
            std::string sourceDir;       // absolute, of the directory that declared the target
            std::string buildDir;        // absolute, of the same directory in the build tree
            std::string sourcePath;      // the file as listed, absolute
        };

        bool visualStudio_ = false;
        bool ninjaMultiConfig_ = false;
        std::string configuration_;
        std::multimap<std::string, Owner> bySource_;   // canonical path
    };
}
