#include "SymbolHostController.h"

#include "../DocumentsController.h"
#include "../ExplorerController.h"
#include "../FindInFilesController.h"
#include "../FuzzyMatcher.h"
#include "../LanguageController.h"
#include "../McpPolicy.h"
#include "../ReferencesController.h"

#include <ClassEdits.h>
#include <mcp/json.h>

#include <newui/runloop.h>
#include <newui/utils.h>

#include <algorithm>
#include <filesystem>
#include <iterator>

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
        question.kind = renames ? Kind::Rename : Kind::References;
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
        const unsigned long long id = keep(std::move(question));
        ask(id);
        return id;
    }

    unsigned long long SymbolHostController::keep(Question question)
    {
        while (questions_.size() >= kMaxAnswers)
        {
            if (questions_.begin()->second.cancel != nullptr)
            {
                *questions_.begin()->second.cancel = true;
            }
            questions_.erase(questions_.begin());
        }
        const unsigned long long id = ++lastId_;
        questions_[id] = std::move(question);
        return id;
    }

    void SymbolHostController::beforeDestruction()
    {
        for (auto& [id, question] : questions_)
        {
            if (question.cancel != nullptr)
            {
                *question.cancel = true;
            }
        }
        worker_.stop();
        newui::RunLoop::current().cancelPosts(this);
        newui::Controller::beforeDestruction();
    }

    unsigned long long SymbolHostController::startWorkspaceSymbols(const std::string& query, std::size_t limit)
    {
        if (explorer_.folder().empty())
        {
            throw HostError("no folder is open");
        }
        Question question;
        question.kind = Kind::Symbols;
        question.name = query;
        question.limit = limit > 0 && limit < kMaxListed ? limit : kMaxListed;
        question.left = languages_.size();
        const unsigned long long id = keep(std::move(question));
        for (LanguageController* language : languages_)
        {
            language->workspaceSymbols([this, id](const CodeToolsVsix::SymbolList& list) {
                const auto it = questions_.find(id);
                if (it == questions_.end())
                {
                    return;   // given up on
                }
                CodeToolsVsix::SymbolList& all = it->second.symbols;
                all.symbols.insert(all.symbols.end(), list.symbols.begin(), list.symbols.end());
                for (const std::string& said : { list.error, list.note })
                {
                    if (!said.empty())
                    {
                        all.note += (all.note.empty() ? "" : ". ") + said;
                    }
                }
                it->second.left -= list.done ? 1 : 0;
                it->second.done = it->second.left == 0;
            });
        }
        return id;
    }

    unsigned long long SymbolHostController::startFileSearch(const scripting::TextSearch& search)
    {
        if (explorer_.folder().empty())
        {
            throw HostError("no folder is open");
        }
        const TextMatcher::Options what{ search.text, search.matchCase, search.wholeWord, search.regex };
        std::string error;
        if (!TextMatcher().set(what, error))
        {
            throw HostError(error);
        }
        const FileSearch::Query query = files_.query(what, search.files, false);
        Question question;
        question.kind = Kind::Files;
        question.name = search.text;
        question.limit = search.limit > 0 && search.limit < kMaxListed ? search.limit : kMaxListed;
        question.maxBytes = query.maxBytes;
        question.cancel = std::make_shared<std::atomic<bool>>(false);
        const auto cancel = question.cancel;
        const unsigned long long id = keep(std::move(question));
        worker_.add([this, id, cancel, search = FileSearch(query), loop = &newui::RunLoop::current()]() {
            std::vector<FileSearch::File> files;
            const FileSearch::Progress progress = search.run(*cancel, [&files](std::vector<FileSearch::File> found, const FileSearch::Progress&) {
                files.insert(files.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
            });
            loop->post(this, [this, id, progress, files = std::move(files)]() mutable {
                if (const auto it = questions_.find(id); it != questions_.end())
                {
                    it->second.files = std::move(files);
                    it->second.progress = progress;
                    it->second.done = true;
                }
            });
        });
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
        if (question.kind == Kind::Rename)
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

    std::string SymbolHostController::answer(unsigned long long id)
    {
        const Question question = take(id);
        switch (question.kind)
        {
        case Kind::Symbols: return symbolsText(question);
        case Kind::Files: return filesText(question);
        case Kind::References: return referencesText(question);
        case Kind::Rename: break;
        }
        throw HostError("that is a rename: apply it");
    }

    std::string SymbolHostController::symbolsText(const Question& question)
    {
        const FuzzyMatcher matcher(question.name);
        std::vector<std::pair<int, const CodeToolsVsix::SymbolEntry*>> fitting;
        for (const CodeToolsVsix::SymbolEntry& symbol : question.symbols.symbols)
        {
            FuzzyMatcher::Match match;
            if (matcher.match(symbol.text(), symbol.prefix.size(), match))
            {
                fitting.push_back({ match.score, &symbol });
            }
        }
        std::stable_sort(fitting.begin(), fitting.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        mcp::ResultBuilder b;
        b.num("count", static_cast<double>(fitting.size()));
        b.beginArray("symbols");
        for (std::size_t i = 0; i < fitting.size() && i < question.limit; ++i)
        {
            const CodeToolsVsix::SymbolEntry& symbol = *fitting[i].second;
            b.beginObject().str("name", symbol.text()).str("kind", symbol.kind);
            b.str("file", std::filesystem::u8path(symbol.file).make_preferred().u8string());
            b.num("line", static_cast<double>(symbol.line)).num("column", static_cast<double>(symbol.column)).end();
        }
        b.end();
        if (!question.symbols.note.empty())
        {
            b.str("note", question.symbols.note);
        }
        if (fitting.size() > question.limit)
        {
            b.boolean("truncated", true);
        }
        return mcp::toJsonText(b.finish());
    }

    std::string SymbolHostController::filesText(const Question& question)
    {
        const FileSearch::Progress& progress = question.progress;
        if (!progress.error.empty())
        {
            throw HostError(progress.error);
        }
        mcp::ResultBuilder b;
        b.num("count", static_cast<double>(progress.matches)).num("files", static_cast<double>(progress.files));
        b.num("searched", static_cast<double>(progress.searched));
        b.beginArray("matches");
        std::size_t listed = 0;
        for (const FileSearch::File& file : question.files)
        {
            const std::string path = std::filesystem::u8path(file.path).make_preferred().u8string();
            for (const FileSearch::Match& match : file.matches)
            {
                if (listed == question.limit)
                {
                    break;
                }
                ++listed;
                b.beginObject().str("file", path).num("line", static_cast<double>(match.line));
                b.num("column", static_cast<double>(match.column)).str("text", match.lineText).end();
            }
        }
        b.end();
        if (const std::string skipped = progress.skipped(question.maxBytes); !skipped.empty())
        {
            b.str("skipped", skipped);
        }
        if (progress.cut || progress.matches > listed)
        {
            b.boolean("truncated", true);
        }
        return mcp::toJsonText(b.finish());
    }

    std::string SymbolHostController::referencesText(const Question& question)
    {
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
