#include "BobLanguageController.h"

#include "BuildController.h"
#include "DocumentsController.h"
#include "OutputController.h"

#include <CppEditor.h>
#include <ProblemList.h>
#include <Settings.h>

#include <build/bobbackend.h>

#include <newui/runloop.h>
#include <newui/utils.h>

#include <functional>

namespace codetools
{
    void BobLanguageController::bind(IdeContext& context, BuildController& build)
    {
        LanguageController::bind(context);
        build_ = &build;
    }

    bool BobLanguageController::handles(const CodeToolsVsix::CppEditor& editor) const
    {
        return editor.fileKind() == CodeToolsVsix::CppEditor::FileKind::Bob;
    }

    void BobLanguageController::stopLanguage()
    {
        stopServer();
    }

    bool BobLanguageController::serving() const
    {
        return server_ != nullptr && server_->running();
    }

    std::size_t BobLanguageController::pollKey() const
    {
        return static_cast<std::size_t>(build_->session().version());   // the profile, bob.json5
    }

    bool BobLanguageController::wantsSync() const
    {
        return server_ == nullptr && failedKey_.empty();
    }

    bool BobLanguageController::optionsFor(const std::string& path, build::BobServeOptions& out) const
    {
        const auto bob = std::dynamic_pointer_cast<build::BobBackend>(build_->session().backend());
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
                out = serverOptions_;
                out.profile = target.kind == build::bob::TargetKind::Uefi ? "uefi" : "freestanding";
                out.entry = target.entry;
                return true;
            }
        }
        return false;
    }

    void BobLanguageController::documentsChanged(const std::vector<OpenDocument>& documents)
    {
        if (documents.empty())
        {
            stopServer();   // started again with the next bob tab
            return;
        }
        if (!ensureServer())
        {
            return;
        }
        std::map<std::string, CodeToolsVsix::CppEditor*> open;
        for (const OpenDocument& document : documents)
        {
            open[document.path] = document.editor;
        }
        for (auto it = documents_.begin(); it != documents_.end();)
        {
            if (open.count(it->first) == 0)
            {
                server_->close(it->first);
                it = documents_.erase(it);
            }
            else
            {
                ++it;
            }
        }
        for (const auto& [path, editor] : open)
        {
            const std::string text = newui::wideToUtf8(editor->textControl()->model().text());
            const std::size_t hash = std::hash<std::string>()(text);
            auto found = documents_.find(path);
            if (found == documents_.end())
            {
                Document& document = documents_[path];
                document.version = 1;
                document.hash = hash;
                build::BobServeOptions options;
                server_->open(path, text, document.version, optionsFor(path, options) ? &options : nullptr);
            }
            else if (found->second.hash != hash)
            {
                found->second.hash = hash;
                server_->change(path, text, ++found->second.version);
            }
        }
    }

    bool BobLanguageController::ensureServer()
    {
        const auto bob = std::dynamic_pointer_cast<build::BobBackend>(build_->session().backend());
        const build::bob::Project project = bob != nullptr ? bob->project() : build::bob::Project{};
        std::filesystem::path bobc = bob != nullptr ? bob->bobc() : std::filesystem::path();
        std::string looked;
        if (bobc.empty())
        {
            const std::wstring root = CodeToolsVsix::Settings::instance().getString(CodeToolsVsix::Settings::kBobRoot);
            bobc = build::bob::findBobc(project, std::filesystem::path(root), looked);
        }
        build::BobServeOptions options;
        for (const std::filesystem::path& folder : project.moduleFolders)
        {
            options.modulePaths.push_back(folder.u8string());
        }
        const std::string profile = build_->session().selected();
        if (bob != nullptr && !profile.empty())
        {
            options.modulePaths.push_back(project.moduleDir(profile).u8string());
        }
        std::string key = bobc.u8string();
        for (const std::string& folder : options.modulePaths)
        {
            key += "|" + folder;
        }
        if (server_ != nullptr && server_->running() && key == serverKey_)
        {
            return true;
        }
        if (key == failedKey_)
        {
            return false;
        }
        stopServer();
        if (bobc.empty())
        {
            failedKey_ = key;
            say("bob: no bobc found for diagnostics while typing" + (looked.empty() ? std::string() : " (looked in " + looked + ")"));
            return false;
        }
        server_ = std::make_unique<build::BobServer>();
        serverKey_ = key;
        serverOptions_ = options;
        std::string error;
        const bool started = server_->start(
            bobc, options,
            [this](const build::BobDiagnostics& diagnostics) {
                loop_->post(this, [this, diagnostics]() { showDiagnostics(diagnostics); });
            },
            [this, key](int code) {
                loop_->post(this, [this, key, code]() {
                    if (serverKey_ != key || server_ == nullptr || server_->running())
                    {
                        return;   // an older server, or ours being stopped
                    }
                    failedKey_ = key;
                    documents_.clear();
                    clearMarks();
                    say("bobc --serve stopped (exit code " + std::to_string(code) + "): no bob diagnostics until the folder or bobc changes");
                });
            },
            error);
        if (!started)
        {
            server_.reset();
            failedKey_ = key;
            say("bob: can't start " + bobc.u8string() + " --serve: " + error);
            return false;
        }
        failedKey_.clear();
        OutputController::append("bob: " + bobc.u8string() + " --serve started, for diagnostics while typing and Go to Definition");
        return true;
    }

    void BobLanguageController::stopServer()
    {
        if (server_ != nullptr)
        {
            serverKey_.clear();   // its exit notice is then an older server's
            server_->stop();
            server_.reset();
        }
        if (!documents_.empty())
        {
            clearMarks();
            documents_.clear();
        }
    }

    void BobLanguageController::clearMarks()
    {
        for (auto& [path, document] : documents_)
        {
            if (!document.shown)
            {
                continue;
            }
            if (CodeToolsVsix::CppEditor* editor = editorFor(path))
            {
                editor->showBuildProblems(kMarkSource, ++markRun_, {});
            }
            document.shown = false;
        }
    }

    void BobLanguageController::showDiagnostics(const build::BobDiagnostics& diagnostics)
    {
        auto found = documents_.find(diagnostics.path);
        if (found == documents_.end() || found->second.version != diagnostics.version)
        {
            return;   // closed, or text that has changed since
        }
        CodeToolsVsix::CppEditor* editor = editorFor(diagnostics.path);
        if (editor == nullptr)
        {
            return;
        }
        std::vector<CodeToolsVsix::BuildProblem> problems;
        for (const build::BobProblem& problem : diagnostics.problems)
        {
            if (problem.range.line == 0)
            {
                continue;
            }
            CodeToolsVsix::BuildProblem shown;
            shown.line = problem.range.line;
            shown.column = problem.range.column;
            shown.isError = problem.severity == "error";
            shown.message = problem.message + (problem.code.empty() ? "" : " [" + problem.code + "]");
            problems.push_back(std::move(shown));
        }
        editor->showBuildProblems(kMarkSource, ++markRun_, problems);
        found->second.shown = true;
    }

    void BobLanguageController::pointerRested(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset)
    {
        sync();   // the server has the text as it is now
        if (!serving())
        {
            return;
        }
        const std::uint64_t version = editor.editVersion();
        std::size_t line = 0;
        std::size_t column = 0;
        lineColumnOf(editor.textControl()->model().text(), offset, line, column);
        const std::string key = serverKey_;
        server_->hover(path, line, column, [this, key, path, offset, version](bool ok, const std::optional<build::BobHover>& answer) {
            if (!ok || !answer)
            {
                return;
            }
            const std::string text = answer->text;
            loop_->post(this, [this, key, path, offset, version, text]() {
                if (key != serverKey_)
                {
                    return;
                }
                if (CodeToolsVsix::CppEditor* shown = editorFor(path))
                {
                    shown->showHover(offset, version, text);
                }
            });
        });
    }

    bool BobLanguageController::goToDefinition(CodeToolsVsix::CppEditor& editor, const std::string& path)
    {
        sync();   // the server has the text as it is now
        if (!serving())
        {
            say("Go to Definition needs bobc --serve, which isn't running");
            return false;
        }
        std::size_t line = 0;
        std::size_t column = 0;
        lineColumnOf(editor.textControl()->model().text(), editor.textControl()->controller().cursors().front().caret, line, column);
        const std::string key = serverKey_;
        server_->definition(path, line, column, [this, key](bool ok, const std::vector<build::BobLocation>& locations) {
            loop_->post(this, [this, key, ok, locations]() {
                if (key != serverKey_)
                {
                    return;
                }
                if (!ok)
                {
                    say("bobc --serve didn't answer Go to Definition");
                    return;
                }
                CodeToolsVsix::CppEditor::DefinitionTarget target;
                if (!locations.empty())
                {
                    target.path = newui::utf8ToWide(locations.front().path);
                    target.line = locations.front().range.line;
                    target.column = locations.front().range.column;
                }
                definitionFound(target);
            });
        });
        return true;
    }
}
