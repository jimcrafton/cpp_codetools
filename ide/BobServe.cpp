#include "BobServe.h"

#include "BuildController.h"

#include <Settings.h>

#include <build/bobbackend.h>

namespace codetools
{
    std::string BobServeSetup::key() const
    {
        std::string out = bobc.u8string();
        for (const std::string& folder : options.modulePaths)
        {
            out += "|" + folder;
        }
        return out;
    }

    BobServeSetup bobServeSetup(BuildController& build)
    {
        BobServeSetup setup;
        const auto bob = std::dynamic_pointer_cast<build::BobBackend>(build.session().backend());
        const build::bob::Project project = bob != nullptr ? bob->project() : build::bob::Project{};
        setup.bobc = bob != nullptr ? bob->bobc() : std::filesystem::path();
        if (setup.bobc.empty())
        {
            const std::wstring root = CodeToolsVsix::Settings::instance().getString(CodeToolsVsix::Settings::kBobRoot);
            setup.bobc = build::bob::findBobc(project, std::filesystem::path(root), setup.looked);
        }
        for (const std::filesystem::path& folder : project.moduleFolders)
        {
            setup.options.modulePaths.push_back(folder.u8string());
        }
        const std::string profile = build.session().selected();
        if (bob != nullptr && !profile.empty())
        {
            setup.options.modulePaths.push_back(project.moduleDir(profile).u8string());
        }
        return setup;
    }

    bool bobServeOptionsFor(BuildController& build, const std::string& path, const build::BobServeOptions& common,
                            build::BobServeOptions& out)
    {
        const auto bob = std::dynamic_pointer_cast<build::BobBackend>(build.session().backend());
        if (bob == nullptr)
        {
            return false;
        }
        const build::bob::Project project = bob->project();
        std::error_code ec;
        for (const build::bob::Target& target : project.targets)
        {
            if (!std::filesystem::equivalent(target.main, std::filesystem::u8path(path), ec))
            {
                continue;
            }
            if (target.kind == build::bob::TargetKind::Uefi || target.kind == build::bob::TargetKind::Freestanding)
            {
                out = common;
                out.profile = target.kind == build::bob::TargetKind::Uefi ? "uefi" : "freestanding";
                out.entry = target.entry;
                return true;
            }
        }
        return false;
    }
}
