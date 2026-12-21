#include "build/backend.h"

#include "build/cmakebackend.h"

namespace build {

const char* actionName(Action action) {
    switch (action) {
    case Action::Configure:
        return "Configure";
    case Action::Build:
        return "Build";
    case Action::Rebuild:
        return "Rebuild";
    case Action::Clean:
        return "Clean";
    }
    return "";
}

std::shared_ptr<Backend> detectBackend(const std::filesystem::path& folder, std::shared_ptr<DevEnvironmentSource> devEnv) {
    if (folder.empty()) {
        return nullptr;
    }
    std::error_code ec;
    const auto has = [&](const char* name) { return std::filesystem::exists(folder / name, ec); };
    // CMake first: a CMake project that builds bob code through custom commands is built with CMake (section 1).
    if (has("CMakeLists.txt") || has("CMakePresets.json") || has("CMakeUserPresets.json")) {
        return std::make_shared<CMakeBackend>(folder, std::move(devEnv));
    }
    // B-2: a bob project file -> BobBackend.
    return nullptr;
}

} // namespace build
