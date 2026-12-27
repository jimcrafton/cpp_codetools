#include "SymbolHostController.h"

#include "../DocumentsController.h"
#include "../ExplorerController.h"
#include "../LanguageController.h"
#include "../McpPolicy.h"
#include "../ReferencesController.h"

#include <ClassEdits.h>
#include <mcp/json.h>

#include <newui/utils.h>

#include <filesystem>

using scripting::HostError;

namespace codetools
{
    using CodeToolsVsix::kNoSymbol;
    using CodeToolsVsix::SymbolUsePlace;

    unsigned long long SymbolHostController::start(const scripting::SymbolQuery& query, bool renames, const std::string& newName)
    {
        std::filesystem::path path = std::filesystem::u8path(query.path);
        if (!query.path.empty() && path.is_relative() && !explorer_.folder().empty())
        {
            path = std::filesystem::u8path(explorer_.folder()) / path;
        }
        Question question;
        question.renames = renames;
        question.newName = newName;
        question.place.path = path.lexically_normal().make_preferred().u8string();
        question.language = references_.languageFor(question.place.path);
        if (query.path.empty() || question.language == nullptr)
        {
            throw HostError(query.path.empty() ? "path is missing" : "not a C++ or bob file: " + query.path);
        }
        question.place.text = references_.textOf(question.place.path);
        const std::string& text = question.place.text;
        if (text.empty())
        {
            throw HostError("the file can't be read, or is empty: " + question.place.path);
        }
        if (query.line > 0 && query.column > 0)
        {
            const std::size_t offset = CodeToolsVsix::byteOffsetOf(text, query.line, query.column);
            if (offset == std::string::npos)
            {
                throw HostError("the file has no line " + std::to_string(query.line) + ", column " + std::to_string(query.column));
            }
            question.offsets.push_back(offset);
        }
        else if (!query.name.empty())
        {
            question.name = query.name;
            // A bob keyword message is written in pieces: its first.
            const std::size_t colon = query.name.find(':');
            const bool qualified = colon != std::string::npos && colon + 1 < query.name.size() && query.name[colon + 1] == ':';
            const std::string word = qualified ? query.name.substr(query.name.rfind(':') + 1) : query.name.substr(0, colon);
            question.offsets = CodeToolsVsix::findNames(text, word, query.line, kMaxTries);
            if (question.offsets.empty())
            {
                throw HostError("'" + query.name + "' isn't " + (query.line > 0 ? "on line " + std::to_string(query.line) : "in the file"));
            }
        }
        else
        {
            throw HostError("say which symbol: a line and column, or a name in the file");
        }
        while (questions_.size() >= kMaxAnswers)
        {
            questions_.erase(questions_.begin());
        }
        const unsigned long long id = ++lastId_;
        questions_[id] = std::move(question);
        ask(id);
        return id;
    }

    void SymbolHostController::ask(unsigned long long id)
    {
        Question& question = questions_.at(id);
        question.place.offset = question.offsets[question.next++];
        // Not on a symbol (the word in a comment, say): the next place the name is written.
        const auto again = [this, id](bool noSymbol) {
            const auto it = questions_.find(id);
            if (it == questions_.end())
            {
                return true;   // given up on
            }
            if (noSymbol && it->second.next < it->second.offsets.size())
            {
                ask(id);
                return true;
            }
            it->second.done = true;
            return false;
        };
        const CodeToolsVsix::SymbolPlace place = question.place;
        LanguageController* language = question.language;
        if (question.renames)
        {
            language->rename(place, question.newName, [this, id, again](const CodeToolsVsix::SymbolRename& rename) {
                const bool noSymbol = rename.refusal && (rename.refusal->message == kNoSymbol || rename.refusal->code == "rename.nothing" ||
                                                         rename.refusal->code == "rename.inText");
                if (!again(noSymbol))
                {
                    questions_.at(id).rename = rename;
                }
            });
            return;
        }
        language->references(place, [this, id, again](const CodeToolsVsix::SymbolReferences& found) {
            if (!again(found.error == kNoSymbol))
            {
                questions_.at(id).found = found;
            }
        });
    }

    unsigned long long SymbolHostController::startReferences(const scripting::SymbolQuery& query)
    {
        return start(query, false, std::string());
    }

    unsigned long long SymbolHostController::startRename(const scripting::SymbolQuery& query, const std::string& newName)
    {
        if (newName.empty())
        {
            throw HostError("the new name is missing");
        }
        return start(query, true, newName);
    }

    bool SymbolHostController::symbolReady(unsigned long long id)
    {
        const auto it = questions_.find(id);
        return it == questions_.end() || it->second.done;
    }

    SymbolHostController::Question SymbolHostController::take(unsigned long long id)
    {
        const auto it = questions_.find(id);
        if (it == questions_.end() || !it->second.done)
        {
            throw HostError(it == questions_.end() ? "that search is no longer kept: ask again" : "that search is still running");
        }
        Question question = std::move(it->second);
        questions_.erase(it);
        return question;
    }

    std::string SymbolHostController::referencesFound(unsigned long long id)
    {
        const Question question = take(id);
        const CodeToolsVsix::SymbolReferences& found = question.found;
        if (!found.error.empty())
        {
            throw HostError(found.error == kNoSymbol && !question.name.empty() ? "no symbol called '" + question.name + "' there"
                            : found.error == kNoSymbol                         ? "no symbol at that place"
                                                                               : found.error);
        }
        mcp::ResultBuilder b;
        b.str("name", found.name).num("count", static_cast<double>(found.uses.size()));
        b.beginArray("references");
        std::size_t listed = 0;
        for (const SymbolUsePlace& use : found.uses)
        {
            if (++listed > kMaxUses)
            {
                break;
            }
            b.beginObject().str("file", std::filesystem::u8path(use.file).make_preferred().u8string());
            b.num("line", static_cast<double>(use.line)).num("column", static_cast<double>(use.column));
            b.str("kind", CodeToolsVsix::useKindName(use.kind)).str("text", use.lineText);
            if (!use.note.empty())
            {
                b.str("note", use.note);
            }
            b.end();
        }
        b.end().beginArray("notSearched");
        for (const std::string& what : found.notSearched)
        {
            b.str("", what);
        }
        b.end();
        if (found.uses.size() > kMaxUses)
        {
            b.boolean("truncated", true);
        }
        return mcp::toJsonText(b.finish());
    }

    scripting::SymbolRenameResult SymbolHostController::applyRename(unsigned long long id, const std::string& who)
    {
        Question question = take(id);
        CodeToolsVsix::SymbolRename& rename = question.rename;
        if (rename.refusal)
        {
            throw HostError(rename.refusal->message == kNoSymbol
                                ? (question.name.empty() ? "no symbol at that place" : "no symbol called '" + question.name + "' there")
                                : rename.refusal->text());
        }
        for (const CodeToolsVsix::ClassEditFile& file : rename.edit.files)
        {
            const std::string path = newui::wideToUtf8(file.path);
            if (!McpPolicy::resolvesUnder(path, explorer_.folder()))
            {
                throw HostError("not renamed: it would change " + path + ", outside the open folder");
            }
        }
        rename.edit.label = who + ": " + rename.edit.label;
        std::string error;
        if (!references_.apply(rename, error))
        {
            throw HostError(error);
        }
        scripting::SymbolRenameResult result;
        result.edit.id = context_->documents->classEdits().lastEditId();
        result.edit.undo = rename.edit.label;
        result.edit.operations.push_back("Renamed " + rename.oldName + " to " + rename.newName + " (" + std::to_string(rename.changes.size()) +
                                         (rename.changes.size() == 1 ? " place)" : " places)"));
        for (const CodeToolsVsix::ClassEditFile& file : rename.edit.files)
        {
            result.edit.files.push_back(newui::wideToUtf8(file.path));
        }
        result.notes = rename.notes;
        return result;
    }
}
