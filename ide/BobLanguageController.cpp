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

#include <cwctype>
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
                build_->setLiveProblems(kMarkSource, std::filesystem::u8path(it->first), {});
                it = documents_.erase(it);
            }
            else
            {
                ++it;
            }
        }
        for (const auto& [path, editor] : open)
        {
            const std::string text = newui::utf16ToUtf8(editor->textControl()->model().text());
            const std::size_t hash = std::hash<std::string>()(text);
            auto found = documents_.find(path);
            if (found == documents_.end())
            {
                Document& document = documents_[path];
                document.version = 1;
                document.hash = hash;
                document.text = text;
                document.editVersion = editor->editVersion();
                build::BobServeOptions options;
                server_->open(path, text, document.version, optionsFor(path, options) ? &options : nullptr);
                requestOutline(path);
            }
            else if (found->second.hash != hash)
            {
                found->second.hash = hash;
                found->second.text = text;
                found->second.editVersion = editor->editVersion();
                server_->change(path, text, ++found->second.version);
                requestOutline(path);
            }
            else if (found->second.editVersion != editor->editVersion())
            {
                found->second.editVersion = editor->editVersion();   // edited back to the text the server has
                requestOutline(path);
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
                    clearMarks();   // before forgetting which documents show them
                    documents_.clear();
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

    void BobLanguageController::clearShown(const std::string& path, Document& document)
    {
        if (!document.shown)
        {
            return;
        }
        if (CodeToolsVsix::CppEditor* editor = editorFor(path))
        {
            editor->showBuildProblems(kMarkSource, ++markRun_, {});
        }
        build_->setLiveProblems(kMarkSource, std::filesystem::u8path(path), {});
        document.shown = false;
    }

    void BobLanguageController::clearMarks()
    {
        for (auto& [path, document] : documents_)
        {
            clearShown(path, document);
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
        std::vector<build::Diagnostic> rows;
        const std::filesystem::path file = std::filesystem::u8path(diagnostics.path);
        for (const build::BobProblem& problem : diagnostics.problems)
        {
            if (problem.range.line == 0)
            {
                continue;
            }
            build::Diagnostic row = build::toDiagnostic(file, problem, found->second.text);
            row.tool = kMarkSource;
            rows.push_back(std::move(row));
            CodeToolsVsix::BuildProblem shown;
            shown.line = problem.range.line;
            shown.column = problem.range.column;
            shown.isError = problem.severity == "error";
            shown.message = problem.message + (problem.code.empty() ? "" : " [" + problem.code + "]");
            problems.push_back(std::move(shown));
        }
        editor->showBuildProblems(kMarkSource, ++markRun_, problems);
        build_->setLiveProblems(kMarkSource, file, std::move(rows));
        found->second.shown = true;
    }

    void BobLanguageController::requestOutline(const std::string& path)
    {
        const std::string key = serverKey_;
        server_->outline(path, [this, key, path](bool ok, std::int64_t version, const std::vector<build::BobOutlineItem>& items) {
            if (!ok)
            {
                return;
            }
            std::vector<lex::bob::OutlineItem> outline = toOutline(items);
            loop_->post(this, [this, key, path, version, outline]() {
                const auto found = documents_.find(path);
                if (key != serverKey_ || found == documents_.end() || found->second.version != version)
                {
                    return;   // another server, or text sent since
                }
                if (CodeToolsVsix::CppEditor* editor = editorFor(path))
                {
                    editor->setServerOutline(found->second.editVersion, outline);
                }
            });
        });
    }

    std::vector<lex::bob::OutlineItem> BobLanguageController::toOutline(const std::vector<build::BobOutlineItem>& items)
    {
        using Kind = lex::bob::OutlineKind;
        static const std::map<std::string, Kind> kinds = {
            {"unit", Kind::Unit},         {"import", Kind::Import},   {"namespace", Kind::Namespace}, {"class", Kind::Class},
            {"protocol", Kind::Protocol}, {"record", Kind::Record},   {"enum", Kind::Enum},           {"member", Kind::Member},
            {"type", Kind::TypeAlias},    {"extends", Kind::Extends}, {"field", Kind::Field},         {"message", Kind::Message},
            {"section", Kind::Section},
        };
        std::vector<lex::bob::OutlineItem> out;
        for (const build::BobOutlineItem& item : items)
        {
            const auto kind = kinds.find(item.kind);
            if (kind == kinds.end() || item.range.line == 0)
            {
                continue;   // a kind this IDE doesn't know yet
            }
            lex::bob::OutlineItem entry;
            entry.kind = kind->second;
            entry.name = newui::utf8ToWide(item.name);
            entry.detail = newui::utf8ToWide(item.detail);
            entry.line = static_cast<std::uint32_t>((item.nameRange.line != 0 ? item.nameRange.line : item.range.line) - 1);
            entry.endLine = static_cast<std::uint32_t>(item.range.endLine != 0 ? item.range.endLine - 1 : entry.line);
            entry.children = toOutline(item.children);
            out.push_back(std::move(entry));
        }
        return out;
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
        lineColumnOf(newui::toWideString(editor.textControl()->model().text()), offset, line, column);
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

    bool BobLanguageController::requestCompletions(CodeToolsVsix::CppEditor& editor, const CompletionAsk& ask)
    {
        sync();   // the server has the text as it is now
        if (!serving())
        {
            if (!ask.automatic())
            {
                say("Completion needs bobc --serve, which isn't running");
            }
            return false;
        }
        const auto found = documents_.find(ask.path);
        if (found == documents_.end())
        {
            return false;
        }
        std::size_t line = 0;
        std::size_t column = 0;
        lineColumnOf(newui::toWideString(editor.textControl()->model().text()), ask.caret, line, column);
        const std::string key = serverKey_;
        const std::int64_t sent = found->second.version;
        server_->complete(ask.path, line, column,
                          [this, key, sent, ask](bool ok, std::int64_t version, const build::BobRange&, const std::string& receiver,
                                                 const std::vector<build::BobCompletion>& items) {
                              loop_->post(this, [this, key, sent, ask, ok, version, receiver, items]() {
                                  if (key != serverKey_ || !ok || version != sent || (ask.trigger == CompletionTrigger::Character && receiver.empty()))
                                  {
                                      return;   // another server, an old text, or names in scope after a space
                                  }
                                  std::vector<CodeToolsVsix::CompletionItem> shown;
                                  shown.reserve(items.size());
                                  for (const build::BobCompletion& item : items)
                                  {
                                      shown.push_back(CodeToolsVsix::CompletionItem{ item.name, item.kind, item.detail });
                                  }
                                  completionsFound(ask, std::move(shown));
                              });
                          });
        return true;
    }

    bool BobLanguageController::triggersCompletion(const std::wstring& text, std::size_t caret, wchar_t typed) const
    {
        if (typed != L' ' || caret < 2 || caret > text.size())
        {
            return false;
        }
        const wchar_t before = text[caret - 2];
        return before == L')' || before == L']' || before == L'"' || before == L'\'' || before == L'_' ||
               (std::iswalnum(before) != 0);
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
        lineColumnOf(newui::toWideString(editor.textControl()->model().text()), editor.textControl()->controller().cursors().front().caret, line, column);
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
