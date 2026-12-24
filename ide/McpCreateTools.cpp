// new_file, add_target, new_project and project_templates (docs/ide-plan.md, NP-4), through the create host the dialogs use.
// new_file and add_target write under the open folder only. A target's question (a download) and every new project go to the
// user on the request bar (docs/ide-mcp-security.md, "Creating").

#include "McpController.h"

#include "ExplorerController.h"
#include "McpArgs.h"
#include "McpPolicy.h"
#include "McpPreview.h"

#include <newui/controls.h>
#include <newui/frame.h>
#include <newui/rootview.h>
#include <newui/utils.h>

#include <filesystem>

namespace codetools
{
    using scripting::HostError;

    namespace
    {
        std::vector<std::string> stringList(const json5::value& args, const char* key)
        {
            std::vector<std::string> out;
            const json5::value list = mcp::jget(args, key);
            if (list.is_null())
            {
                return out;
            }
            const std::string wrong = std::string(key) + " must be an array of strings";
            if (!list.is_array())
            {
                throw HostError(wrong);
            }
            for (const json5::value item : json5::array_view(list))
            {
                if (!item.is_string())
                {
                    throw HostError(wrong);
                }
                out.push_back(item.get_c_str());
            }
            return out;
        }

        json5::value objectArgument(const json5::value& args, const char* key)
        {
            const json5::value value = mcp::jget(args, key);
            if (!value.is_null() && !value.is_object())
            {
                throw HostError(std::string(key) + " must be an object");
            }
            return value;
        }

        scripting::NewFileSpec fileSpec(const json5::value& args)
        {
            scripting::NewFileSpec spec;
            spec.path = argString(args, "path");
            spec.kind = argString(args, "kind");
            spec.target = argString(args, "addToTarget");
            return spec;
        }

        scripting::NewProjectSpec projectSpec(const json5::value& args)
        {
            scripting::NewProjectSpec spec;
            spec.projectTemplate = argString(args, "template");
            spec.name = argString(args, "name");
            spec.folder = argString(args, "folder");
            spec.open = argBool(args, "open", true);
            spec.configure = argBool(args, "configure", true);
            if (const json5::value options = objectArgument(args, "options"); options.is_object())
            {
                for (const auto [id, on] : json5::object_view(options))
                {
                    if (!on.is_boolean())
                    {
                        throw HostError(std::string("option ") + id + " must be true or false");
                    }
                    spec.options.push_back({id, on.get_bool()});
                }
            }
            if (const json5::value fields = objectArgument(args, "fields"); fields.is_object())
            {
                for (const auto [id, value] : json5::object_view(fields))
                {
                    if (!value.is_string())
                    {
                        throw HostError(std::string("field ") + id + " must be a string");
                    }
                    spec.fields.push_back({id, value.get_c_str()});
                }
            }
            return spec;
        }

        // Every file and its text.
        std::string wholePlan(const scripting::CreateResult& plan)
        {
            std::string all;
            for (const scripting::FileEdit& file : plan.files)
            {
                all += file.path + '\n' + newui::wideToUtf8(file.after) + '\n';
            }
            return all;
        }

        mcp::JsonReply answerFor(const scripting::CreateResult& result, std::size_t maxText)
        {
            mcp::ResultBuilder b;
            b.boolean("applied", result.applied);
            for (const auto& [key, value] : {std::pair<const char*, std::string>{"folder", result.folder}, {"target", result.target},
                                             {"open", result.open}, {"question", result.applied ? std::string() : result.question}, {"note", result.note}})
            {
                if (!value.empty())
                {
                    b.str(key, value);
                }
            }
            b.beginArray("files");
            for (const scripting::FileEdit& file : result.files)
            {
                b.beginObject().str("path", file.path).boolean("created", file.created);
                if (!file.created)
                {
                    addPreview(b, file.before, file.after);
                }
                else if (!result.applied)
                {
                    const bool cut = file.after.size() > maxText;
                    b.str("text", newui::wideToUtf8(file.after.substr(0, maxText)) + (cut ? "..." : ""));
                }
                b.end();
            }
            b.end();
            if (result.configuring)
            {
                b.str("configure", "started: build_status with waitSeconds waits for it");
            }
            return b.finish();
        }
    }

    std::string McpController::underFolder(const std::string& tool, const std::string& path) const
    {
        if (explorer_.folder().empty())
        {
            throw HostError("no folder is open: " + tool + " works under the open folder only");
        }
        const std::filesystem::path given = std::filesystem::u8path(path);
        const std::filesystem::path folder = std::filesystem::u8path(explorer_.folder());
        const std::string full = (given.is_absolute() ? given : folder / given).lexically_normal().make_preferred().u8string();
        if (!McpPolicy::resolvesUnder(full, explorer_.folder()))
        {
            throw HostError(tool + " works under the open folder only, not " + full);
        }
        return full;
    }

    void McpController::checkWrites(const std::string& tool, const scripting::CreateResult& plan) const
    {
        for (const scripting::FileEdit& file : plan.files)
        {
            underFolder(tool, file.path);
        }
    }

    mcp::JsonReply McpController::newFile(const json5::value& args)
    {
        scripting::NewFileSpec spec = fileSpec(args);
        if (spec.path.empty())
        {
            throw HostError("path is required");
        }
        spec.path = underFolder("new_file", spec.path);
        scripting::CreateResult result = context_->hosts.create->newFile(spec, true);
        checkWrites("new_file", result);
        if (!argBool(args, "dryRun", false))
        {
            result = context_->hosts.create->newFile(spec, false);
            for (const scripting::FileEdit& file : result.files)
            {
                noteMcpEdit(file);
            }
            showStatus(result.summary);
        }
        return answerFor(result, kMaxPlannedTextChars);
    }

    scripting::NewTargetSpec McpController::targetSpec(const json5::value& args) const
    {
        scripting::NewTargetSpec spec;
        spec.kind = argString(args, "kind");
        spec.name = argString(args, "name");
        spec.folder = argString(args, "folder");
        spec.sources = stringList(args, "sources");
        spec.links = stringList(args, "links");
        // Before the plan looks at them.
        if (!spec.folder.empty())
        {
            spec.folder = underFolder("add_target", spec.folder);
        }
        for (std::string& source : spec.sources)
        {
            if (std::filesystem::u8path(source).has_root_path())
            {
                source = underFolder("add_target", source);
            }
        }
        return spec;
    }

    McpController::Verdict McpController::checkAddTarget(PermissionRequest& request, const json5::value& args)
    {
        const scripting::CreateResult plan = context_->hosts.create->addTarget(targetSpec(args), true, false);
        checkWrites("add_target", plan);
        request.kind = Ask::Question;
        request.path = plan.target;
        request.question = plan.question;
        request.details = {plan.question};
        return plan.question.empty() || argBool(args, "dryRun", false) ? Verdict::Run : Verdict::AskUser;
    }

    mcp::JsonReply McpController::addTarget(const json5::value& args)
    {
        const scripting::NewTargetSpec spec = targetSpec(args);
        scripting::CreateResult result = context_->hosts.create->addTarget(spec, true, false);
        checkWrites("add_target", result);
        if (!argBool(args, "dryRun", false))
        {
            // Yes only to the question the user was shown.
            const bool yes = allowed_ != nullptr && allowed_->kind == Ask::Question && allowed_->question == result.question;
            result = context_->hosts.create->addTarget(spec, false, yes);
            if (!result.applied)
            {
                throw HostError("the project changed while the user was being asked: " + spec.name + " was not added");
            }
            for (const scripting::FileEdit& file : result.files)
            {
                noteMcpEdit(file);
            }
            showStatus(result.summary);
        }
        return answerFor(result, kMaxPlannedTextChars);
    }

    void McpController::checkNewProject(PermissionRequest& request, const json5::value& args)
    {
        const scripting::NewProjectSpec spec = projectSpec(args);
        const scripting::CreateResult plan = context_->hosts.create->newProject(spec, true);
        request.kind = Ask::Project;
        request.path = plan.folder;
        request.projectPlan = wholePlan(plan);

        std::string name = spec.projectTemplate;
        std::string chosen;
        for (const scripting::ProjectTemplateInfo& t : context_->hosts.create->templates())
        {
            if (t.id != spec.projectTemplate && t.name != spec.projectTemplate)
            {
                continue;
            }
            name = t.name;
            for (const auto& [id, on] : spec.options)
            {
                for (const scripting::ProjectTemplateOption& option : t.options)
                {
                    chosen += on && option.id == id ? option.label + ". " : std::string();
                }
            }
            for (const scripting::ProjectTemplateField& field : t.fields)
            {
                std::string value = field.value;
                for (const auto& [id, given] : spec.fields)
                {
                    value = id == field.id ? given : value;
                }
                chosen += value.empty() ? std::string() : field.id + " folder: " + value + ". ";
            }
        }
        request.question = "make the project " + spec.name + " from the template " + name + ".";
        request.details.push_back("Its folder: " + plan.folder + ".");
        request.details.push_back(!spec.open ? "It is not opened."
                                  : spec.configure ? "It opens in this window instead of the open folder, and is configured, which runs CMake on it."
                                                   : "It opens in this window instead of the open folder.");
        if (!chosen.empty())
        {
            request.details.push_back(chosen);
        }
        const std::filesystem::path folder = std::filesystem::u8path(plan.folder);
        request.details.push_back("It writes " + std::to_string(plan.files.size()) + " files:");
        for (std::size_t i = 0; i < plan.files.size(); ++i)
        {
            const std::string file = std::filesystem::u8path(plan.files[i].path).lexically_relative(folder).generic_u8string() +
                                     (i + 1 < plan.files.size() ? "," : "");
            if (request.details.back().size() + file.size() > kMaxDetailLineChars)
            {
                request.details.push_back(file);
            }
            else
            {
                request.details.back() += " " + file;
            }
        }
    }

    newui::LabelStyle& McpController::detailsStyle()
    {
        auto* style = dynamic_cast<newui::LabelStyle*>(&requestFilesText_->style());
        if (style == nullptr)
        {
            throw std::runtime_error("McpController::detailsStyle: mcpRequestFilesText has no LabelStyle");
        }
        return *style;
    }

    std::string McpController::showDetails(const PermissionRequest& request)
    {
        for (newui::Button* button : requestFileButtons_)
        {
            button->setVisible(false);
        }
        requestFilesMore_->setVisible(false);
        const float width = context_->frame->rootView().bounds().width() - 16.0f;
        // One text, wrapped: a label's wrapping knows no line breaks.
        std::string all;
        std::string shown;
        for (std::size_t i = 0; i < request.details.size(); ++i)
        {
            all += " " + request.details[i];
            if (i < kMaxDetailLines)
            {
                shown += (i == 0 ? "" : " ") + request.details[i];
            }
        }
        if (request.details.size() > kMaxDetailLines)
        {
            shown += " ... and more, listed in Output";
        }
        const std::size_t rows = 1 + static_cast<std::size_t>(requestFilesText_->style().resolvedFont().measureText(shown).width * 1.1f / width);
        const float height = kRequestLineHeight * static_cast<float>(rows);
        detailsStyle().setWordWrap(true);
        requestFilesText_->setText(shown);
        requestFilesText_->setDesiredSize(newui::Size(width, height));
        requestFiles_->setDesiredSize(newui::Size(requestFiles_->desiredSize().width, height + kRequestRowHeight - 20.0f));
        requestFiles_->setVisible(true);
        return all;
    }

    mcp::JsonReply McpController::newProject(const json5::value& args)
    {
        if (allowed_ == nullptr || allowed_->kind != Ask::Project)
        {
            throw std::runtime_error("McpController::newProject: the user was not asked");
        }
        const scripting::NewProjectSpec spec = projectSpec(args);
        if (wholePlan(context_->hosts.create->newProject(spec, true)) != allowed_->projectPlan)
        {
            throw HostError("the template changed while the user was being asked: " + allowed_->path + " was not made");
        }
        const scripting::CreateResult result = context_->hosts.create->newProject(spec, false);
        if (!result.applied)
        {
            throw HostError(result.note);
        }
        showStatus(result.summary);
        return answerFor(result, kMaxPlannedTextChars);
    }

    mcp::JsonReply McpController::projectTemplates()
    {
        mcp::ResultBuilder b;
        b.beginArray("templates");
        for (const scripting::ProjectTemplateInfo& t : context_->hosts.create->templates())
        {
            b.beginObject().str("id", t.id).str("name", t.name).str("description", t.description);
            b.beginArray("options");
            for (const scripting::ProjectTemplateOption& option : t.options)
            {
                b.beginObject().str("id", option.id).str("label", option.label).end();
            }
            b.end().beginArray("fields");
            for (const scripting::ProjectTemplateField& field : t.fields)
            {
                b.beginObject().str("id", field.id).str("label", field.label).str("default", field.value).end();
            }
            b.end().end();
        }
        return b.end().finish();
    }
}
