#pragma once

#include <ProjectModel.h>

#include <build/bobproject.h>

namespace codetools
{
    // A bob project for the Products view: bob.json5's targets, each with the modules its main file imports. A "+" adds an entry
    // to bob.json5 with a starter file, or an import (and its module, when it is a new one). Nothing to configure.
    // Base: CodeToolsVsix::ProjectModel. Owner: AddTargetController.
    class BobProjectModel : public CodeToolsVsix::ProjectModel
    {
    public:
        // The folder's bob.json5 and sources, as they are on disk.
        void read(const std::filesystem::path& folder);

        void clear() override;
        void cmakeRead(const std::shared_ptr<const cmakemodel::Model>&) override {}   // the folder's bob.json5 is what counts
        std::string message() const override { return problem_; }
        void filesChanged() override;
        std::vector<CodeToolsVsix::ProjectKind> kinds(const std::string& heading) const override;
        std::vector<std::string> suggestions(const CodeToolsVsix::ProjectAdd& where, const std::string& typed) const override;
        CodeToolsVsix::ProjectAddPlan plan(const CodeToolsVsix::ProjectAdd& where, const std::string& name,
                                           const cmakemodel::ReadText& read) const override;

    private:
        CodeToolsVsix::ProjectAddPlan planTarget(const CodeToolsVsix::ProjectAdd& where, const std::string& name, const cmakemodel::ReadText& read) const;
        CodeToolsVsix::ProjectAddPlan planModule(const std::string& target, const std::string& name, const cmakemodel::ReadText& read) const;
        // The folder a new target's main file goes in: where most of that sort (programs or libraries) are.
        std::filesystem::path mainFolder(bool program) const;
        // The module units a target's main file can import, by name: those beside it and in the module folders.
        std::vector<build::bob::Unit> modulesFor(const build::bob::Target& target) const;

        std::filesystem::path folder_;   // empty: no project
        build::bob::Project project_;
        std::string problem_;
    };
}
