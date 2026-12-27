#pragma once

#include "BobClasses.h"
#include <build/bobanalysis.h>

#include <ClassEditBackend.h>

#include <newui/delegate.h>

#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace codetools
{
    // What went wrong in the checks' front ends, from their threads to BobService's poll.
    class BobFaults
    {
    public:
        void put(const build::BobFault& fault)
        {
            std::lock_guard lock(mutex_);
            faults_.push_back(fault);
        }
        std::vector<build::BobFault> take()
        {
            std::lock_guard lock(mutex_);
            return std::exchange(faults_, {});
        }

    private:
        std::mutex mutex_;
        std::vector<build::BobFault> faults_;
    };

    // The folder's bob files as one edit's check reads them.
    struct BobFolder
    {
        struct File
        {
            std::shared_ptr<const std::string> text;
            std::optional<build::BobOptions> options;   // its own, for a uefi target's main file
        };
        build::BobOptions options;
        // Where and how the check's own front end runs, as the shared one does.
        bool separateProcess = false;
        std::filesystem::path bobc;
        build::BobContainment containment;
        std::map<std::string, File> files;   // by path, as ProjectIndex::normalizePath writes it
    };

    // Class edits of bob classes (docs/class-view-plan.md section 7, CL-6): access, delete, rename, add field, add method; the other
    // operations are refused, and the views leave them out. Edits are planned on bob's answers for exactly the file's text,
    // and their check is bob's own errors before and after. ClassEdits owns it; BobClassesController answers its queries.
    class BobClassEditBackend : public CodeToolsVsix::ClassEditBackend
    {
    public:
        // Query (path, text, source, error): bob's answers for this text of the file, waiting briefly; else `error`.
        mutable newui::Delegate<const BobClassEditBackend, const std::string&, const std::string&, bobclasses::Source&, std::string&>
            onSourceWanted;
        // Query (folder): the folder's files and the options they are read with.
        mutable newui::Delegate<const BobClassEditBackend, BobFolder&> onFolderWanted;

        // Query (path, text, line, column, newName, renamed, error): bob's own rename of the name there, waiting briefly.
        mutable newui::Delegate<const BobClassEditBackend, const std::string&, const std::string&, std::size_t, std::size_t, const std::string&,
                                build::BobRename&, std::string&>
            onRenameWanted;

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
        // The rename of a type or a member of it (the same as F2 on its name in the editor).
        bool planRename(const CodeToolsVsix::MemberEditRequest& request, const std::string& path, const bobclasses::Source& source,
                        CodeToolsVsix::ClassEdit& edit, std::string& error) const;
        // The files an edit of `path` can break or needs: it, its importers, and all their imports.
        static BobFolder around(const BobFolder& folder, const std::string& path);
    };
}
