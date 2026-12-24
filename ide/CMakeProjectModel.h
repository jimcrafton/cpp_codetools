#pragma once

#include <ProjectModel.h>

namespace codetools
{
    // A CMake project for the Products view: what the explorer read of it, and what a "+" changes (cmakemodel's editor and
    // planNewTarget). Everything it adds needs a configure to show.
    // Base: CodeToolsVsix::ProjectModel. Owner: AddTargetController.
    class CMakeProjectModel : public CodeToolsVsix::ProjectModel
    {
    public:
        static constexpr const char* kExecutable = "executable";
        static constexpr const char* kStatic = "static";
        static constexpr const char* kShared = "shared";
        static constexpr const char* kGoogleTest = "googletest";

        void cmakeRead(const std::shared_ptr<const cmakemodel::Model>& cmake) override;
        void clear() override;
        std::vector<CodeToolsVsix::ProjectKind> kinds(const std::string& heading) const override;
        std::vector<std::string> suggestions(const CodeToolsVsix::ProjectAdd& where, const std::string& typed) const override;
        CodeToolsVsix::ProjectAddPlan plan(const CodeToolsVsix::ProjectAdd& where, const std::string& name,
                                           const cmakemodel::ReadText& read) const override;
        bool configures() const override { return true; }

        // The folder a target's new sources go in: where most of its own are, else where it is declared.
        std::filesystem::path sourceFolder(const std::string& target) const;

    private:
        CodeToolsVsix::ProjectAddPlan planTarget(const CodeToolsVsix::ProjectAdd& where, const std::string& name, const cmakemodel::ReadText& read) const;
        CodeToolsVsix::ProjectAddPlan planSource(const std::string& target, const std::string& name, const cmakemodel::ReadText& read) const;

        std::shared_ptr<const cmakemodel::Model> cmake_;
    };

    // Of `all`, those that contain `typed` (any case), the ones that start with it first.
    std::vector<std::string> matching(const std::vector<std::string>& all, const std::string& typed);
}
