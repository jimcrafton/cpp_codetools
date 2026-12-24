#include "CMakeProjectModel.h"

#include "NewFile.h"

#include <newui/utils.h>

#include <algorithm>
#include <map>
#include <set>

using namespace CodeToolsVsix;

namespace codetools
{
    namespace fs = std::filesystem;

    namespace
    {
        ProjectAddPlan refused(std::string why)
        {
            ProjectAddPlan plan;
            plan.refused = std::move(why);
            return plan;
        }

        fs::path absoluteIn(const cmakemodel::Model& model, const std::string& path)
        {
            const fs::path p = fs::u8path(path);
            return (p.is_absolute() ? p : fs::u8path(model.sourceDir) / p).lexically_normal();
        }

        std::string key(const fs::path& path)
        {
            return newui::toLowerCase(path.lexically_normal().generic_u8string());
        }

        cmakemodel::NewTargetKind kindFrom(const std::string& id)
        {
            using cmakemodel::NewTargetKind;
            return id == CMakeProjectModel::kStatic ? NewTargetKind::StaticLibrary
                 : id == CMakeProjectModel::kShared ? NewTargetKind::SharedLibrary
                 : id == CMakeProjectModel::kGoogleTest ? NewTargetKind::GoogleTest : NewTargetKind::Executable;
        }

        // Why `name` is not a file below a target's folder; "" when it is.
        std::string checkBelow(const std::string& name)
        {
            const fs::path typed = fs::u8path(name);
            if (name.empty() || typed.has_root_path())
            {
                return name.empty() ? "Type a name." : "Type a name, or a path below the target's folder.";
            }
            for (const fs::path& part : typed)
            {
                if (std::string problem = part == ".." ? "Type a path below the target's folder." : checkFileName(part.u8string()); !problem.empty())
                {
                    return problem;
                }
            }
            return {};
        }

        // A new source or header at `path`, as New File makes it; .cpp when the name has neither's extension.
        cmakemodel::NewFile newSource(const fs::path& path)
        {
            NewFileRequest request;
            const std::string extension = newui::toLowerCase(path.extension().u8string());
            const bool header = extension == ".h" || extension == ".hpp" || extension == ".hh" || extension == ".hxx";
            request.kind = header ? NewFileKind::Header : NewFileKind::Source;
            request.name = path.filename().u8string();
            request.folder = path.parent_path().lexically_normal();
            const NewFileText file = newFiles(request).front();
            return {file.path, file.text};
        }
    }

    std::vector<std::string> matching(const std::vector<std::string>& all, const std::string& typed)
    {
        const std::string wanted = newui::toLowerCase(typed);
        std::vector<std::string> out;
        std::vector<std::string> inside;
        for (const std::string& text : all)
        {
            const std::size_t at = newui::toLowerCase(text).find(wanted);
            if (at != std::string::npos)
            {
                (at == 0 ? out : inside).push_back(text);
            }
        }
        out.insert(out.end(), inside.begin(), inside.end());
        return out;
    }

    void CMakeProjectModel::cmakeRead(const std::shared_ptr<const cmakemodel::Model>& cmake)
    {
        cmake_ = cmake;
        if (cmake != nullptr)
        {
            setDescription(std::make_shared<const ProjectDescription>(describeCMakeProject(*cmake, true)));
        }
    }

    void CMakeProjectModel::clear()
    {
        cmake_.reset();
        ProjectModel::clear();
    }

    std::vector<ProjectKind> CMakeProjectModel::kinds(const std::string& heading) const
    {
        if (cmake_ == nullptr)
        {
            return {};
        }
        const auto free = [this](const std::string& kind, const std::string& base) {
            std::string name = base;
            std::error_code ec;
            for (int n = 2; !cmakemodel::checkTargetName(*cmake_, name).empty() || fs::exists(cmakemodel::folderForNewTarget(*cmake_, kindFrom(kind), name), ec); ++n)
            {
                name = base + std::to_string(n);
            }
            return name;
        };
        if (heading == "applications")
        {
            return {{kExecutable, "Application", free(kExecutable, "app")}};
        }
        if (heading == "libraries")
        {
            return {{kStatic, "Static library", free(kStatic, "library")}, {kShared, "Shared library (DLL)", free(kShared, "library")}};
        }
        if (heading == "tests")
        {
            return {{kGoogleTest, "GoogleTest program", free(kGoogleTest, "tests")}};
        }
        return {};
    }

    fs::path CMakeProjectModel::sourceFolder(const std::string& target) const
    {
        const cmakemodel::Target* found = cmake_ != nullptr ? cmake_->find(target) : nullptr;
        if (found == nullptr)
        {
            return {};
        }
        fs::path best = absoluteIn(*cmake_, found->defined.file).parent_path();
        std::map<std::string, std::size_t> counts;
        std::size_t most = 0;
        for (const cmakemodel::SourceFile& source : found->sources)
        {
            const fs::path folder = absoluteIn(*cmake_, source.path).parent_path();
            if (source.via.empty() && !source.generated && ++counts[key(folder)] > most)
            {
                most = counts[key(folder)];
                best = folder;
            }
        }
        return best;
    }

    std::vector<std::string> CMakeProjectModel::suggestions(const ProjectAdd& where, const std::string& typed) const
    {
        if (cmake_ == nullptr)
        {
            return {};
        }
        if (where.list == "links")
        {
            return matching(cmakemodel::linkableLibraries(*cmake_, where.target), typed);
        }
        std::set<std::string> listed;
        for (const cmakemodel::Target& target : cmake_->targets)
        {
            for (const cmakemodel::SourceFile& source : target.sources)
            {
                listed.insert(key(absoluteIn(*cmake_, source.path)));
            }
        }
        std::vector<std::string> files;
        std::error_code ec;
        for (fs::directory_iterator it(sourceFolder(where.target), ec), end; !ec && it != end; it.increment(ec))
        {
            const std::string extension = newui::toLowerCase(it->path().extension().u8string());
            const bool source = extension == ".cpp" || extension == ".cc" || extension == ".cxx" || extension == ".c";
            if (source && listed.count(key(it->path())) == 0)
            {
                files.push_back(it->path().filename().u8string());
            }
        }
        std::sort(files.begin(), files.end());
        return matching(files, typed);
    }

    ProjectAddPlan CMakeProjectModel::plan(const ProjectAdd& where, const std::string& name, const cmakemodel::ReadText& read) const
    {
        if (cmake_ == nullptr)
        {
            return refused("The project is not configured.");
        }
        if (where.list.empty())
        {
            return planTarget(where, name, read);
        }
        if (where.list == "sources")
        {
            return planSource(where.target, name, read);
        }
        ProjectAddPlan plan;
        static_cast<cmakemodel::ProjectPlan&>(plan) = cmakemodel::planNewLink(*cmake_, where.target, name, read);
        plan.row = name;
        return plan;
    }

    ProjectAddPlan CMakeProjectModel::planTarget(const ProjectAdd& where, const std::string& name, const cmakemodel::ReadText& read) const
    {
        if (std::string problem = checkFileName(name); !problem.empty())   // it names a folder and files too
        {
            return refused(std::move(problem));
        }
        cmakemodel::NewTarget target;
        target.kind = kindFrom(where.kind);
        target.name = name;
        target.folder = where.folder.empty() ? cmakemodel::folderForNewTarget(*cmake_, target.kind, name) : (where.folder / fs::u8path(name)).lexically_normal();
        target.links = where.links;
        for (const std::string& source : where.sources)
        {
            const fs::path typed = fs::u8path(source);
            if (typed.is_absolute())
            {
                std::error_code ec;
                const bool there = key(typed).rfind(key(fs::u8path(cmake_->sourceDir)) + "/", 0) == 0 && fs::exists(typed, ec);
                target.sources.push_back(there ? cmakemodel::NewFile{typed, {}} : newSource(typed));
                continue;
            }
            if (std::string problem = checkBelow(source); !problem.empty())
            {
                return refused(source + ": " + problem);
            }
            target.sources.push_back(newSource(target.folder / typed));
        }
        ProjectAddPlan plan;
        static_cast<cmakemodel::ProjectPlan&>(plan) = cmakemodel::planNewTarget(*cmake_, target, read);
        plan.row = name;
        if (target.kind == cmakemodel::NewTargetKind::GoogleTest && !cmakemodel::hasGoogleTest(*cmake_))
        {
            plan.question = "This project has no GoogleTest. The new test downloads GoogleTest 1.17.0 from github.com when the project is "
                            "configured, which happens now. Add it?";
        }
        return plan;
    }

    ProjectAddPlan CMakeProjectModel::planSource(const std::string& target, const std::string& name, const cmakemodel::ReadText& read) const
    {
        if (std::string problem = checkBelow(name); !problem.empty())
        {
            return refused(std::move(problem));
        }
        const fs::path folder = sourceFolder(target);
        if (folder.empty())
        {
            return refused("The project has no target " + target + " any more.");
        }
        const cmakemodel::NewFile file = newSource(folder / fs::u8path(name));

        const cmakemodel::FileEditPlan edit = cmakemodel::planAddSource(*cmake_, target, file.path, read);
        if (edit.plan.status != cmakemodel::EditStatus::Changed)
        {
            return refused(newui::wideToUtf8(edit.plan.reason));
        }
        ProjectAddPlan plan;
        plan.edits.push_back({edit.file, edit.plan.edits});
        std::error_code ec;
        if (!fs::exists(fs::symlink_status(file.path, ec)))
        {
            plan.files.push_back(file);
        }
        plan.open = file.path;
        plan.row = file.path.filename().u8string();
        return plan;
    }
}
