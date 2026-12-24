#include "ProjectCreator.h"

#include <CMakeEditService.h>
#include <DocumentEditService.h>

#include <newui/utils.h>
#include <paths/paths.h>

#include <algorithm>
#include <cstdint>
#include <optional>

using scripting::CreateResult;
using scripting::HostError;

namespace codetools
{
    namespace fs = std::filesystem;

    fs::path ProjectCreator::resolve(const std::string& path) const
    {
        const fs::path given = fs::u8path(path);
        if (given.is_absolute())
        {
            return given.lexically_normal().make_preferred();
        }
        if (folder().empty() || given.has_root_path())
        {
            throw HostError(folder().empty() ? "No folder is open: give the full path, not " + path
                                             : "Give the full path, or one below the open folder, not " + path);
        }
        return (folder() / given).lexically_normal().make_preferred();
    }

    scripting::FileEdit ProjectCreator::created(const fs::path& file, const std::string& text) const
    {
        scripting::FileEdit edit;
        edit.path = file.u8string();
        edit.after = newui::utf8ToWide(text);
        edit.created = true;
        std::error_code ec;
        for (fs::path at = file.parent_path(); !at.empty() && !fs::exists(at, ec) && at != at.parent_path(); at = at.parent_path())
        {
            edit.madeFolder = at.u8string();
        }
        return edit;
    }

    scripting::FileEdit ProjectCreator::changed(const fs::path& file, const std::wstring& before, const std::vector<cmakemodel::TextEdit>& edits) const
    {
        scripting::FileEdit edit;
        edit.path = file.u8string();
        edit.before = before;
        edit.after = before;
        if (!cmakemodel::applyEdits(edit.after, edits))
        {
            throw std::runtime_error("ProjectCreator::changed: the plan does not fit the text it was made for");
        }
        edit.wasDirty = unsaved(file);
        return edit;
    }

    CreateResult ProjectCreator::newFile(const scripting::NewFileSpec& spec, bool dryRun)
    {
        const fs::path path = resolve(spec.path);
        NewFileRequest request;
        request.name = path.filename().u8string();
        request.folder = path.parent_path();
        if (request.name.empty())
        {
            throw HostError("The path has no file name: " + spec.path);
        }
        const std::optional<NewFileKind> kind = newFileKindOf(spec.kind, request.name);
        if (!kind)
        {
            std::string known;
            for (const NewFileKindInfo& info : newFileKinds())
            {
                known += (known.empty() ? "" : ", ") + std::string(info.id);
            }
            throw HostError("No kind of file is called " + spec.kind + " (there are: " + known + ")");
        }
        request.kind = *kind;
        if (const std::string problem = checkNewFile(request, folder()); !problem.empty())
        {
            throw HostError(problem);
        }

        const fs::path source = sourceOf(request);
        const std::shared_ptr<const cmakemodel::Model> model = cmake();
        if (spec.target != scripting::NewFileSpec::kAutoTarget)
        {
            request.target = spec.target;
        }
        else if (model != nullptr && !source.empty())
        {
            const TargetChoice choice = targetsFor(*model, request.folder);
            request.target = choice.suggested ? choice.targets.at(*choice.suggested) : std::string();
        }

        CreateResult result;
        std::string names;
        const std::vector<NewFileText> files = newFiles(request);
        for (const NewFileText& file : files)
        {
            result.files.push_back(created(file.path, file.text));
            names += (names.empty() ? "" : " and ") + file.path.filename().u8string();
        }
        result.open = files.back().path.u8string();
        result.target = request.target;

        CodeToolsVsix::CMakeEditService service(CodeToolsVsix::documentEditService());
        CodeToolsVsix::CMakeEditRequest edit;
        if (!request.target.empty())
        {
            if (source.empty())
            {
                throw HostError("Only a C++ source goes in a target, not " + request.name);
            }
            if (model == nullptr)
            {
                throw HostError("Can't add to " + request.target + ": the folder is not a CMake project, or is not configured");
            }
            edit.target = request.target;
            edit.item = source.u8string();
            const CodeToolsVsix::CMakeEditOutcome plan = service.plan(*model, edit);
            if (plan.status == cmakemodel::EditStatus::Refused)
            {
                throw HostError("Can't add to " + request.target + ": " + plan.reason);
            }
            if (plan.status == cmakemodel::EditStatus::Changed)
            {
                result.files.push_back(changed(plan.file, plan.before, plan.edits));
            }
            else
            {
                result.note = request.target + " lists it already";
            }
        }
        if (dryRun)
        {
            return result;
        }

        std::string error;
        if (!writeNewFiles(files, error))
        {
            throw HostError(error);
        }
        result.applied = true;
        result.summary = "Created " + names;
        if (result.files.size() > files.size())
        {
            const CodeToolsVsix::CMakeEditOutcome outcome = service.apply(*model, edit);
            if (outcome.applied)
            {
                result.files.back() = changed(outcome.file, outcome.before, outcome.edits);
                projectFilesEdited();
                result.configuring = configure(error);
                result.note = result.configuring ? std::string() : "not configured: " + error;
                result.summary += ", added to " + request.target + (result.configuring ? "" : " (" + result.note + ")");
            }
            else
            {
                result.files.pop_back();
                result.target.clear();
                result.note = "not added to " + request.target + ": " + outcome.reason;
                result.summary += "; " + result.note;
            }
        }
        else if (!result.note.empty())
        {
            result.summary += "; " + result.note;
        }
        for (const NewFileText& file : files)
        {
            show(file.path);
        }
        return result;
    }

    CreateResult ProjectCreator::addTarget(const scripting::NewTargetSpec& spec, bool dryRun, bool yes)
    {
        CodeToolsVsix::ProjectAdd where;
        where.kind = spec.kind;
        where.folder = spec.folder.empty() ? fs::path() : resolve(spec.folder);
        where.sources = spec.sources;
        where.links = spec.links;
        std::string known;
        CodeToolsVsix::ProjectModel* model = projectModel();
        // Right after a first configure the Products view is still reading what the build has read already.
        if (model != nullptr && model->configures() && model->kinds("applications").empty() && cmake() != nullptr)
        {
            model->cmakeRead(cmake());
        }
        for (const char* heading : {"applications", "libraries", "tests"})
        {
            for (const CodeToolsVsix::ProjectKind& kind : model != nullptr ? model->kinds(heading) : std::vector<CodeToolsVsix::ProjectKind>())
            {
                known += (known.empty() ? "" : ", ") + kind.id;
                if (kind.id == spec.kind)
                {
                    where.heading = heading;
                }
            }
        }
        if (known.empty())
        {
            throw HostError("The open folder has no project to add to, or it is not configured yet");
        }
        if (where.heading.empty())
        {
            throw HostError("No kind of target is called \"" + spec.kind + "\" (this project has: " + known + ")");
        }
        return addToProject(where, spec.name, dryRun, yes);
    }

    CreateResult ProjectCreator::addToProject(const CodeToolsVsix::ProjectAdd& where, const std::string& name, bool dryRun, bool yes)
    {
        using namespace CodeToolsVsix;
        ProjectModel* model = projectModel();
        if (model == nullptr)
        {
            throw HostError("No folder is open");
        }
        // The live text, with its version for the write's check. The editor and disk routes answer before getText returns.
        std::map<std::wstring, DocumentSnapshot> texts;
        const cmakemodel::ReadText read = [&texts](const fs::path& path) -> std::optional<std::wstring> {
            std::optional<std::wstring> text;
            documentEditService().getText(path, [&](EditStatus status, DocumentSnapshot snapshot) {
                if (status == EditStatus::Ok)
                {
                    text = snapshot.text;
                    texts[path.wstring()] = std::move(snapshot);
                }
            });
            return text;
        };
        const ProjectAddPlan plan = model->plan(where, name, read);
        if (!plan.refused.empty())
        {
            throw HostError(plan.refused);
        }

        CreateResult result;
        result.open = plan.open.u8string();
        result.target = where.target.empty() ? plan.row : where.target;
        result.question = plan.question;
        std::vector<NewFileText> files;
        for (const cmakemodel::NewFile& file : plan.files)
        {
            files.push_back({file.path, file.text});
            result.files.push_back(created(file.path, file.text));
        }
        std::vector<CodeToolsVsix::FileEdits> edits;
        for (const cmakemodel::FileEdits& file : plan.edits)
        {
            const DocumentSnapshot& now = texts[file.path.wstring()];
            result.files.push_back(changed(file.path, now.text, file.edits));
            CodeToolsVsix::FileEdits out;
            out.path = file.path;
            out.expectedVersion = now.version;
            for (const cmakemodel::TextEdit& e : file.edits)
            {
                out.edits.push_back({e.offset, e.length, e.text});
            }
            edits.push_back(std::move(out));
        }
        if (dryRun || (!plan.question.empty() && !yes))
        {
            return result;
        }

        std::string error;
        std::vector<fs::path> made;
        if (!writeNewFiles(files, error, &made))
        {
            throw HostError(error);
        }
        EditStatus status = EditStatus::IoError;
        documentEditService().applyGroup(std::move(edits), [&status](EditStatus done, std::size_t) { status = done; });
        if (status != EditStatus::Ok)
        {
            removeNewFiles(made);
            throw HostError(status == EditStatus::VersionMismatch ? "A file changed meanwhile; try again."
                            : status == EditStatus::Rejected ? "The editor refused the change (read-only?)."
                            : "The project's files could not be changed (read-only, or not UTF-8?).");
        }
        result.applied = true;
        result.summary = "Added " + plan.row + (where.target.empty() ? std::string() : " to " + where.target);
        if (model->configures())
        {
            projectFilesEdited();
            model->setPending({where, plan.row, "configuring..."});
            result.configuring = configure(error);
            if (!result.configuring)
            {
                model->clearPending();
                result.note = "it shows after the next Configure (" + error + ")";
                result.summary += "; " + result.note;
            }
        }
        else
        {
            for (const cmakemodel::FileEdits& file : plan.edits)
            {
                save(file.path);   // the project is read from disk
            }
            model->filesChanged();
        }
        if (!plan.open.empty())
        {
            show(plan.open);
        }
        return result;
    }

    std::vector<ProjectTemplate> ProjectCreator::projectTemplates() const
    {
        const TemplateFolders from = templateFolders();
        std::vector<std::string> problems;
        std::vector<ProjectTemplate> all = readTemplates(from.shipped, problems);
        for (ProjectTemplate& t : all)
        {
            t.id = t.folder.filename().u8string();
        }
        if (!from.own.empty())
        {
            for (ProjectTemplate& own : readTemplates(from.own, problems))
            {
                own.id = "user/" + own.folder.filename().u8string();
                all.push_back(std::move(own));
            }
        }
        for (const std::string& problem : problems)
        {
            log(problem);
        }
        return all;
    }

    std::vector<scripting::ProjectTemplateInfo> ProjectCreator::templates()
    {
        const std::map<std::string, fs::path> named = namedFolders();
        std::vector<scripting::ProjectTemplateInfo> out;
        for (const ProjectTemplate& t : projectTemplates())
        {
            scripting::ProjectTemplateInfo info{t.id, t.name, t.description, {}, {}};
            if (!t.option.id.empty())
            {
                info.options.push_back({t.option.id, t.option.label});
            }
            if (!t.local.label.empty())
            {
                const auto known = named.find(t.local.name);
                info.fields.push_back({t.local.name, t.local.label, known != named.end() ? known->second.u8string() : std::string()});
            }
            out.push_back(std::move(info));
        }
        return out;
    }

    CreateResult ProjectCreator::newProject(const scripting::NewProjectSpec& spec, bool dryRun)
    {
        const std::vector<ProjectTemplate> all = projectTemplates();
        const ProjectTemplate* from = nullptr;
        std::size_t named = 0;
        std::string known;
        for (const ProjectTemplate& t : all)
        {
            known += (known.empty() ? "" : ", ") + t.id;
            if (t.id == spec.projectTemplate)
            {
                from = &t;
                named = 1;
                break;
            }
            if (t.name == spec.projectTemplate)
            {
                from = &t;
                ++named;
            }
        }
        if (named != 1)
        {
            throw HostError((named == 0 ? "There is no project template " : "Several project templates are called ") + spec.projectTemplate +
                            " (their ids: " + known + ")");
        }

        NewProjectRequest request;
        request.name = spec.name;
        request.location = fs::u8path(spec.folder);
        for (const auto& [id, on] : spec.options)
        {
            if (id.empty() || id != from->option.id)
            {
                throw HostError("The template " + from->name + " has no option " + id);
            }
            request.option = on;
        }
        if (!from->local.label.empty())
        {
            const std::map<std::string, fs::path> folders = namedFolders();
            const auto it = folders.find(from->local.name);
            request.local = it != folders.end() ? it->second : fs::path();
        }
        for (const auto& [id, value] : spec.fields)
        {
            if (from->local.label.empty() || id != from->local.name)
            {
                throw HostError("The template " + from->name + " has no field " + id);
            }
            request.local = fs::u8path(value);
        }
        if (const std::string problem = checkNewProject(*from, request); !problem.empty())
        {
            throw HostError(problem);
        }
        NewProject project;
        std::string error;
        if (!newProjectFiles(*from, request, project, error))
        {
            throw HostError("The template " + from->name + " can't be used: " + error);
        }

        CreateResult result;
        result.folder = request.folder().u8string();
        result.open = project.open.u8string();
        result.target = project.target;
        for (const NewFileText& file : project.files)
        {
            result.files.push_back(created(file.path, file.text));
        }
        if (dryRun)
        {
            return result;
        }
        // Leaving the open folder may ask about unsaved class edits: before anything is written.
        if (spec.open && !mayLeaveFolder())
        {
            result.note = "the open folder was kept, so nothing was made";
            return result;
        }
        if (!writeNewFiles(project.files, error))
        {
            throw HostError(error);
        }
        result.applied = true;
        result.summary = "Created " + result.folder;
        if (!spec.open)
        {
            return result;
        }
        openProject(request.folder(), project);
        if (spec.configure && openedWithCMake())
        {
            result.configuring = configure(error);
            if (!result.configuring)
            {
                result.note = "not configured: " + error;
                result.summary += " (" + result.note + ")";
            }
        }
        show(project.open);
        return result;
    }
}
