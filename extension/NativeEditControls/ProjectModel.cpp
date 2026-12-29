#include "ProjectModel.h"

#include <newui/utils.h>

#include <algorithm>
#include <filesystem>

namespace CodeToolsVsix
{
    namespace
    {
        namespace fs = std::filesystem;

        std::string absoluteIn(const std::string& dir, const std::string& file)
        {
            return fs::u8path(file).is_absolute() ? file : dir + "/" + file;
        }

        std::string fileNameOf(const std::string& path)
        {
            return fs::u8path(path).filename().u8string();
        }

        bool byText(const ProjectItem& a, const ProjectItem& b)
        {
            return newui::toLowerCase(a.text) < newui::toLowerCase(b.text);
        }

        ProjectTarget describeTarget(const cmakemodel::Model& model, const cmakemodel::Target& target, bool canAdd)
        {
            ProjectTarget out;
            out.name = target.name;
            out.detail = cmakemodel::toString(target.type);
            out.iconHint = target.kind == cmakemodel::ProductKind::Test ? "test"
                         : target.kind == cmakemodel::ProductKind::Tool ? "custom-command" : std::string();
            out.role = target.kind == cmakemodel::ProductKind::Application || target.kind == cmakemodel::ProductKind::Test ? ProductRole::Program
                     : target.kind == cmakemodel::ProductKind::Library ? ProductRole::Library : ProductRole::Other;
            out.path = target.defined.valid() ? absoluteIn(model.sourceDir, target.defined.file) : std::string();
            out.line = static_cast<std::size_t>(target.defined.line);
            const bool editable = canAdd && target.defined.valid() && target.type != cmakemodel::TargetType::Utility &&
                                  target.type != cmakemodel::TargetType::Unknown;

            ProjectList sources{"sources", "Sources", editable, {}};
            for (const cmakemodel::SourceFile& source : model.allSources(target)) {
                sources.items.push_back({ProjectItem::Kind::File, fileNameOf(source.path), source.via.empty() ? std::string() : "via " + source.via,
                                         absoluteIn(model.sourceDir, source.path), 0});
            }
            std::sort(sources.items.begin(), sources.items.end(), byText);

            ProjectList links{"links", "Links", editable, {}};
            for (const cmakemodel::LinkItem& link : target.links) {
                const char* detail = link.kind == cmakemodel::LinkKind::Target ? "target"
                                   : link.kind == cmakemodel::LinkKind::Imported ? "imported" : "file";
                links.items.push_back({ProjectItem::Kind::Link, link.name, detail,
                                       link.defined.valid() ? absoluteIn(model.sourceDir, link.defined.file) : std::string(),
                                       static_cast<std::size_t>(link.defined.line)});
            }
            out.lists = {std::move(sources), std::move(links)};

            if (!target.nameOnDisk.empty()) {
                out.runtime.push_back({ProjectItem::Kind::Note, "Builds " + target.nameOnDisk, {}, {}, 0});
            }
            for (const cmakemodel::LinkItem& link : target.links) {
                const cmakemodel::Target* linked = link.kind == cmakemodel::LinkKind::Target ? model.find(link.name) : nullptr;
                if (linked != nullptr && linked->type == cmakemodel::TargetType::SharedLibrary) {
                    out.runtime.push_back({ProjectItem::Kind::Link, linked->nameOnDisk.empty() ? linked->name : linked->nameOnDisk, "shared library", {}, 0});
                }
            }
            out.runtime.push_back({ProjectItem::Kind::Note, "Copy steps and install rules are not read yet.", {}, {}, 0});
            return out;
        }
    }

    ProjectDescription describeCMakeProject(const cmakemodel::Model& model, bool canAdd)
    {
        using cmakemodel::ProductKind;
        struct Section { ProductKind kind; const char* id; const char* title; };
        static const Section kSections[] = {
            {ProductKind::Application, "applications", "Applications"},
            {ProductKind::Library, "libraries", "Libraries"},
            {ProductKind::Test, "tests", "Tests"},
            {ProductKind::Tool, "tools", "Tools"},
        };
        ProjectDescription out;
        for (const Section& section : kSections) {
            ProjectHeading heading{section.id, section.title, canAdd && section.kind != ProductKind::Tool, {}};
            for (const cmakemodel::Target* target : model.byKind(section.kind)) {
                if (!cmakemodel::isExternal(model, *target)) {
                    heading.targets.push_back(describeTarget(model, *target, canAdd));
                }
            }
            out.headings.push_back(std::move(heading));
        }
        return out;
    }

    void ProjectModel::setDescription(std::shared_ptr<const ProjectDescription> description)
    {
        description_ = std::move(description);
        if (pending_ && (pendingRunDone_ || describes(*pending_))) {
            pending_.reset();
        }
        onChanged(*this);
    }

    void ProjectModel::clear()
    {
        description_.reset();
        pending_.reset();
        newui::Model::clear();
        onChanged(*this);
    }

    void ProjectModel::setPending(ProjectPending pending)
    {
        pending_ = std::move(pending);
        pendingRunDone_ = false;
        if (describes(*pending_)) {
            pending_.reset();   // it was quicker
        }
        onChanged(*this);
    }

    void ProjectModel::clearPending()
    {
        if (pending_) {
            pending_.reset();
            onChanged(*this);
        }
    }

    bool ProjectModel::describes(const ProjectPending& pending) const
    {
        if (description_ == nullptr) {
            return false;
        }
        for (const ProjectHeading& heading : description_->headings) {
            for (const ProjectTarget& target : heading.targets) {
                if (pending.where.list.empty()) {
                    if (target.name == pending.row) {
                        return true;
                    }
                    continue;
                }
                if (target.name != pending.where.target) {
                    continue;
                }
                for (const ProjectList& list : target.lists) {
                    // A system library is listed as the file the linker gets.
                    if (list.id == pending.where.list && std::any_of(list.items.begin(), list.items.end(), [&pending](const ProjectItem& item) {
                            return item.text == pending.row || item.text == pending.row + ".lib";
                        })) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    void ProjectModel::cmakeRead(const std::shared_ptr<const cmakemodel::Model>& cmake)
    {
        if (cmake != nullptr) {
            setDescription(std::make_shared<const ProjectDescription>(describeCMakeProject(*cmake)));
        }
    }

    ProjectAddPlan ProjectModel::plan(const ProjectAdd&, const std::string&, const cmakemodel::ReadText&) const
    {
        ProjectAddPlan plan;
        plan.refused = "This project can't be changed here.";
        return plan;
    }
}
