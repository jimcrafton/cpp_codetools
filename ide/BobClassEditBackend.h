#pragma once

#include "BobClasses.h"
#include "BobServe.h"

#include <ClassEditBackend.h>

#include <newui/delegate.h>

#include <map>
#include <memory>
#include <optional>
#include <string>

namespace codetools
{
    // The folder's bob files as one edit's check reads them.
    struct BobFolder
    {
        struct File
        {
            std::shared_ptr<const std::string> text;
            std::optional<build::BobServeOptions> options;   // its own, for a uefi target's main file
        };
        BobServeSetup setup;
        std::map<std::string, File> files;   // by path, as ProjectIndex::normalizePath writes it
    };

    // Class edits of bob classes (docs/class-view-plan.md section 7, CL-6): access, delete, add field, add method; the other
    // operations are refused, and the views leave them out. Edits are planned on bobc's answers for exactly the file's text,
    // and their check is bobc's own errors before and after. ClassEdits owns it; BobClassesController answers its queries.
    class BobClassEditBackend : public CodeToolsVsix::ClassEditBackend
    {
    public:
        // Query (path, text, source, error): bobc's answers for this text of the file, waiting briefly; else `error`.
        mutable newui::Delegate<const BobClassEditBackend, const std::string&, const std::string&, bobclasses::Source&, std::string&>
            onSourceWanted;
        // Query (folder): the folder's files and how bobc is run; no bobc in it: no check.
        mutable newui::Delegate<const BobClassEditBackend, BobFolder&> onFolderWanted;

        std::string language() const override { return "bob"; }
        bool supports(CodeToolsVsix::MemberEditRequest::Op op) const override;
        std::string notEditable(const classmodel::Type&, const std::string&) const override { return std::string(); }
        std::vector<std::pair<std::string, std::string>> overridable(const CodeToolsVsix::ClassSnapshot&, const std::string&) const override
        {
            return {};
        }
        std::string memberText(const std::string&, const std::string&, CodeToolsVsix::MemberText,
                               const CodeToolsVsix::EditContext&) const override
        {
            return std::string();
        }
        std::vector<CodeToolsVsix::EditCheck> checksFor(const CodeToolsVsix::MemberEditRequest& request,
                                                        const CodeToolsVsix::EditContext& context) const override;
        bool plan(const CodeToolsVsix::MemberEditRequest& request, const CodeToolsVsix::EditContext& context, CodeToolsVsix::ClassEdit& edit,
                  std::string& error) const override;

    private:
        // The files an edit of `path` can break or needs: it, its importers, and all their imports.
        static BobFolder around(const BobFolder& folder, const std::string& path);
    };
}
