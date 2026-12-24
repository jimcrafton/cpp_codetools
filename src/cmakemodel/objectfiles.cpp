#include <cmakemodel/objectfiles.h>

#include <algorithm>
#include <cctype>
#include <system_error>

namespace cmakemodel
{
    namespace fs = std::filesystem;

    namespace
    {
        std::string forward(std::string path)
        {
            std::replace(path.begin(), path.end(), '\\', '/');
            return path;
        }

        std::string canonical(std::string path)
        {
            path = forward(std::move(path));
            std::transform(path.begin(), path.end(), path.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return path;
        }

        bool isAbsolutePath(const std::string& path)
        {
            return (path.size() > 1 && path[1] == ':') || (!path.empty() && (path[0] == '/' || path[0] == '\\'));
        }

        std::string joined(const std::string& base, const std::string& relative)
        {
            if (relative.empty() || relative == ".") {
                return forward(base);
            }
            return isAbsolutePath(relative) ? forward(relative) : forward(base) + "/" + forward(relative);
        }

        void addIfThere(const fs::path& file, const std::string& configuration, std::vector<ObjectFile>& out)
        {
            std::error_code ec;
            if (!fs::is_regular_file(file, ec)) {
                return;
            }
            const fs::file_time_type modified = fs::last_write_time(file, ec);
            if (ec) {
                return;
            }
            out.push_back({ forward(file.generic_string()), configuration, modified });
        }
    }

    ObjectFileIndex::ObjectFileIndex(const Model& model)
        : visualStudio_(model.generator.rfind("Visual Studio", 0) == 0), ninjaMultiConfig_(model.generator == "Ninja Multi-Config"),
          configuration_(model.configuration)
    {
        for (const Target& target : model.targets) {
            if (target.type == TargetType::Utility || target.type == TargetType::Unknown) {
                continue;   // ALL_BUILD, ZERO_CHECK...
            }
            Owner owner;
            owner.target = target.name;
            owner.sourceDir = joined(model.sourceDir, target.directory);
            owner.buildDir = joined(model.buildDir, target.buildDirectory.empty() ? target.directory : target.buildDirectory);
            for (const SourceFile& source : target.sources) {
                owner.sourcePath = joined(model.sourceDir, source.path);
                bySource_.emplace(canonical(owner.sourcePath), owner);
            }
        }
    }

    std::vector<ObjectFile> ObjectFileIndex::find(const std::string& source) const
    {
        std::vector<ObjectFile> found;
        const auto range = bySource_.equal_range(canonical(source));
        for (auto it = range.first; it != range.second; ++it) {
            const Owner& owner = it->second;
            const fs::path file(owner.sourcePath);
            if (visualStudio_) {
                // <build>/<dir>/<target>.dir/<Config>/<name>.obj
                std::error_code ec;
                const fs::path targetDir = fs::path(owner.buildDir) / (owner.target + ".dir");
                for (fs::directory_iterator config(targetDir, ec), end; !ec && config != end; config.increment(ec)) {
                    if (config->is_directory(ec)) {
                        addIfThere(config->path() / (file.stem().string() + ".obj"), config->path().filename().string(), found);
                    }
                }
            } else {
                // <build>/<dir>/CMakeFiles/<target>.dir/<path from the source dir>.obj; a source above the dir has its ".." spelled "__"
                std::string relative = forward(fs::path(owner.sourcePath).lexically_relative(owner.sourceDir).generic_string());
                if (relative.empty()) {
                    continue;
                }
                for (std::size_t at = relative.find("../"); at != std::string::npos; at = relative.find("../")) {
                    relative.replace(at, 2, "__");
                }
                const fs::path targetDir = fs::path(owner.buildDir) / "CMakeFiles" / (owner.target + ".dir");
                if (!ninjaMultiConfig_) {
                    addIfThere(targetDir / (relative + ".obj"), configuration_, found);
                    continue;
                }
                // The same with a folder per configuration: <target>.dir/<Config>/<path from the source dir>.obj
                std::error_code ec;
                for (fs::directory_iterator config(targetDir, ec), end; !ec && config != end; config.increment(ec)) {
                    if (config->is_directory(ec)) {
                        addIfThere(config->path() / (relative + ".obj"), config->path().filename().string(), found);
                    }
                }
            }
        }
        return found;
    }
}
