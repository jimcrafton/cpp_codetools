#include "BuildHostController.h"

#include "../BuildController.h"
#include "../DocumentsController.h"
#include "DocumentLookup.h"

#include <build/cmakebackend.h>
#include <build/session.h>
#include <cmakemodel/editor.h>
#include <cmakemodel/model.h>
#include <mcp/json.h>
#include <remote/cmakebackend.h>

#include <CMakeEditService.h>
#include <DocumentEditService.h>
#include <DocumentTabs.h>

#include <newui/utils.h>

#include <chrono>
#include <filesystem>

using scripting::HostError;

namespace codetools
{
    namespace
    {
        std::string absolute(const cmakemodel::Model& model, const std::string& file)
        {
            const std::filesystem::path p = std::filesystem::u8path(file);
            return (p.is_absolute() ? p : std::filesystem::u8path(model.sourceDir) / p).lexically_normal().u8string();
        }

        void addLocation(mcp::ResultBuilder& b, const cmakemodel::Model& model, const cmakemodel::Location& at)
        {
            if (at.valid())
            {
                b.str("file", absolute(model, at.file)).num("line", at.line);
            }
        }
    }

    scripting::BuildState BuildHostController::buildState()
    {
        const build::BuildSession& session = build_.session();
        const build::Status s = session.status();
        scripting::BuildState state;
        state.running = s.running;
        state.action = build::actionName(s.action);
        state.selected = session.selected();
        state.preset = s.running || s.hasRun ? s.choice : state.selected;
        state.host = session.backend() != nullptr ? session.backend()->host() : std::string();
        const auto there = std::dynamic_pointer_cast<remote::RemoteCMakeBackend>(session.backend());
        state.buildDir = there != nullptr ? there->buildFolder(state.selected) : session.binaryDir().u8string();
        state.target = s.target;
        state.hasRun = s.hasRun;
        state.succeeded = s.succeeded;
        state.cancelled = s.cancelled;
        state.exitCode = s.exitCode;
        state.seconds = s.seconds;
        state.errors = s.errors;
        state.warnings = s.warnings;
        state.summary = s.summary;
        return state;
    }

    scripting::BuildSetup BuildHostController::buildSetup()
    {
        const build::BuildSession& session = build_.session();
        const std::shared_ptr<build::Backend> backend = session.backend();
        scripting::BuildSetup setup;
        setup.folder = session.folder().u8string();
        setup.kind = backend ? backend->kind() : std::string();
        setup.selected = session.selected();
        setup.selectedTarget = session.selectedTarget();
        if (session.bobSourcesWithoutProject())
        {
            setup.note = "the folder has .bob files but no bob.json5 (the build.createBobProject command drafts one, unsaved)";
        }
        if (const std::shared_ptr<build::CMakeBackend> cmake = session.cmakeBackend())
        {
            const build::Presets presets = cmake->presets();
            for (const build::BuildChoice& c : presets.choices())
            {
                scripting::BuildPreset preset;
                preset.id = c.id;
                preset.name = c.displayName;
                preset.configurePreset = c.configurePreset;
                preset.buildPreset = c.buildPreset;
                if (const build::ConfigurePreset* configure = presets.findConfigure(c.configurePreset))
                {
                    preset.builtIn = configure->builtIn;
                    preset.generator = configure->generator;
                    preset.buildDir = configure->binaryDir.u8string();
                }
                setup.presets.push_back(preset);
            }
            setup.errors = presets.errors;
        }
        else if (backend)
        {
            // Another kind's choices (bob's profiles, B-2): what every backend has.
            for (const build::Choice& c : backend->choices())
            {
                scripting::BuildPreset preset;
                preset.id = c.id;
                preset.name = c.displayName;
                preset.buildDir = backend->buildDir(c.id).u8string();
                setup.presets.push_back(preset);
            }
            if (!backend->problem().empty())
            {
                setup.errors.push_back(backend->problem());
            }
        }
        for (const build::TargetInfo& t : session.targets())
        {
            setup.targets.push_back({t.name, t.type, t.kind, t.artifact});
        }
        return setup;
    }

    scripting::BuildLines BuildHostController::buildOutput(std::size_t maxLines)
    {
        const build::BuildSession& session = build_.session();
        std::size_t next = 0;
        const std::vector<std::string> lines = session.output(session.status().firstLine, next);
        scripting::BuildLines result;
        result.skipped = lines.size() > maxLines ? lines.size() - maxLines : 0;
        for (std::size_t i = result.skipped; i < lines.size(); ++i)
        {
            result.text += lines[i];
            result.text += '\n';
        }
        return result;
    }

    bool BuildHostController::waitForBuild(long long seconds)
    {
        return build_.session().waitIdle(std::chrono::seconds(seconds));
    }

    void BuildHostController::cancelBuild()
    {
        build_.session().cancel();
    }

    void BuildHostController::selectBuild(const std::string& preset, const std::string& target)
    {
        if (!preset.empty() && !build_.select(preset))
        {
            std::string known;
            for (const scripting::BuildPreset& p : buildSetup().presets)
            {
                known += (known.empty() ? "" : ", ") + p.id;
            }
            throw HostError("no preset " + preset + (known.empty() ? "" : " (there are: " + known + ")"));
        }
        if (!target.empty() && !build_.selectTarget(target))
        {
            throw HostError("no target " + target + " in " + build_.selectedPreset());
        }
    }

    void BuildHostController::startBuild(const std::string& action, const std::string& preset, const std::string& target)
    {
        const std::pair<const char*, build::Action> actions[] = {{"configure", build::Action::Configure},
                                                                 {"build", build::Action::Build},
                                                                 {"rebuild", build::Action::Rebuild},
                                                                 {"clean", build::Action::Clean}};
        for (const auto& [name, value] : actions)
        {
            if (action != name)
            {
                continue;
            }
            if (build_.onHost())
            {
                throw HostError("the user builds on the host " + build_.session().backend()->host() + " now, and only they may start that (Build toolbar); build_status and get_problems show its result");
            }
            selectBuild(preset, {});
            std::string error;
            if (!build_.run(value, target, error))
            {
                throw HostError(error);
            }
            return;
        }
        throw HostError("action must be configure, build, rebuild or clean");
    }

    std::shared_ptr<const cmakemodel::Model> BuildHostController::model() const
    {
        const std::shared_ptr<build::CMakeBackend> cmake = build_.session().cmakeBackend();
        if (cmake == nullptr)
        {
            const std::shared_ptr<build::Backend> backend = build_.session().backend();
            if (build_.onHost())
            {
                throw HostError("the user builds on the host " + backend->host() + " now: the CMake model is this computer's, which is picked in the Build Host toolbar");
            }
            throw HostError("the folder is not built with CMake" + (backend ? " (it builds with " + backend->kind() + ")" : std::string()));
        }
        std::shared_ptr<const cmakemodel::Model> project = cmake->model();
        if (project == nullptr)
        {
            throw HostError("no CMake model yet for " + build_.selectedPreset() + ": configure it first");
        }
        return project;
    }

    std::string BuildHostController::cmakeTarget(const std::string& name)
    {
        const std::shared_ptr<const cmakemodel::Model> project = model();
        const cmakemodel::Target* t = project->find(name);
        if (t == nullptr)
        {
            throw HostError("no target " + name + " in " + build_.selectedPreset());
        }
        mcp::ResultBuilder b;
        // Lower case, as build_presets gives them.
        b.str("target", t->name).str("type", newui::toLowerCase(cmakemodel::toString(t->type)));
        b.str("kind", newui::toLowerCase(cmakemodel::toString(t->kind)));
        b.beginObject("declared").str("command", t->defined.command);
        addLocation(b, *project, t->defined);
        b.end();
        b.beginArray("sources");
        for (const cmakemodel::SourceFile& s : project->allSources(*t))
        {
            b.beginObject().str("path", absolute(*project, s.path));
            if (!s.via.empty())
            {
                b.str("via", s.via);
            }
            if (s.generated)
            {
                b.boolean("generated", true);
            }
            if (s.via.empty() && s.defined.valid())
            {
                b.num("listedAt", s.defined.line).str("listedIn", absolute(*project, s.defined.file));
            }
            b.end();
        }
        b.end().beginArray("links");
        for (const cmakemodel::LinkItem& l : t->links)
        {
            const char* kind = l.kind == cmakemodel::LinkKind::Target ? "target" : l.kind == cmakemodel::LinkKind::Imported ? "imported" : "file";
            b.beginObject().str("name", l.name).str("kind", kind);
            addLocation(b, *project, l.defined);
            b.end();
        }
        b.end();
        return mcp::toJsonText(b.finish());
    }

    scripting::CMakeEditResult BuildHostController::editCMake(const scripting::CMakeEdit& edit, bool dryRun)
    {
        using Kind = scripting::CMakeEdit::Kind;
        using RequestKind = CodeToolsVsix::CMakeEditRequest::Kind;
        const std::shared_ptr<const cmakemodel::Model> project = model();
        CodeToolsVsix::CMakeEditRequest request;
        request.kind = edit.kind == Kind::AddSource ? RequestKind::AddSource
                       : edit.kind == Kind::RemoveSource ? RequestKind::RemoveSource
                       : edit.kind == Kind::AddLink ? RequestKind::AddLink : RequestKind::RemoveLink;
        request.target = edit.target;
        request.item = edit.item;
        const std::string scope = newui::toLowerCase(edit.scope);
        if (scope == "public")
        {
            request.scope = cmakemodel::LinkScope::Public;
        }
        else if (scope == "interface")
        {
            request.scope = cmakemodel::LinkScope::Interface;
        }
        else if (!scope.empty() && scope != "private")
        {
            throw HostError("scope must be private, public or interface");
        }
        if (request.target.empty() || request.item.empty())
        {
            throw HostError(edit.kind == Kind::AddSource || edit.kind == Kind::RemoveSource ? "target and path are required"
                                                                                              : "target and item are required");
        }

        CodeToolsVsix::CMakeEditService service(CodeToolsVsix::documentEditService());
        const CodeToolsVsix::CMakeEditOutcome outcome = dryRun ? service.plan(*project, request) : service.apply(*project, request);
        scripting::CMakeEditResult result;
        result.status = CodeToolsVsix::toString(outcome.status);
        result.applied = outcome.applied;
        result.reason = outcome.reason;
        result.file = outcome.file.u8string();
        result.line = outcome.line;
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        result.open = !result.file.empty() && tabIndexOf(tabs, result.file) != static_cast<std::size_t>(-1);
        if (outcome.status == cmakemodel::EditStatus::Changed)
        {
            result.before = outcome.before;
            result.after = outcome.before;
            if (!cmakemodel::applyEdits(result.after, outcome.edits))
            {
                throw std::runtime_error("BuildHostController::editCMake: the plan does not fit the text it was made for");
            }
        }
        if (result.applied && result.open)
        {
            tabs.refreshTitles();
        }
        return result;
    }
}
