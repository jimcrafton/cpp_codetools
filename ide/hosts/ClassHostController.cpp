#include "ClassHostController.h"

#include "../DocumentsController.h"
#include "../ExplorerController.h"

#include <ClassEdits.h>
#include <ClassTools.h>
#include <DocumentTabs.h>
#include <mcp/json.h>

#include <newui/utils.h>

#include <filesystem>
#include <memory>

using namespace CodeToolsVsix;
using scripting::HostError;

namespace codetools
{
    namespace
    {
        std::shared_ptr<const ClassSnapshot> classesOf(ExplorerController& explorer)
        {
            std::shared_ptr<const ClassSnapshot> classes = explorer.classesNow({});
            if (classes == nullptr)
            {
                throw HostError("the class model isn't ready yet (no folder is open, or it is still loading)");
            }
            return classes;
        }

        std::string fileText(const std::wstring& path)
        {
            return std::filesystem::path(path).generic_u8string();
        }
    }

    std::string ClassHostController::findClasses(const std::string& filter, std::size_t limit)
    {
        mcp::ResultBuilder b;
        CodeToolsVsix::findClasses(b, *classesOf(explorer_), filter, limit);
        return mcp::toJsonText(b.finish());
    }

    std::string ClassHostController::classInfo(const std::string& name, bool inherited)
    {
        mcp::ResultBuilder b;
        std::string error;
        if (!describeClass(b, *classesOf(explorer_), name, inherited, error))
        {
            throw HostError(error);
        }
        return mcp::toJsonText(b.finish());
    }

    std::string ClassHostController::classRelations(const std::string& name, std::size_t depth)
    {
        mcp::ResultBuilder b;
        std::string error;
        if (!describeRelations(b, *classesOf(explorer_), name, depth > kMaxRelationDepth ? kMaxRelationDepth : depth, error))
        {
            throw HostError(error);
        }
        return mcp::toJsonText(b.finish());
    }

    scripting::ClassEditResult ClassHostController::editClasses(const std::string& request, const std::string& who)
    {
        mcp::JsonReply asked;
        json5::from_string(request, asked.doc());
        const ClassToolEdit done = runClassEdit(context_->documents->classEdits(), mcp::jget(asked.doc(), "operations"),
                                                [this](const std::vector<std::pair<std::wstring, std::wstring>>& files) {
                                                    return explorer_.classesNow(files);
                                                }, who);
        if (!done.ok)
        {
            throw HostError(done.error);
        }
        context_->documents->tabs().refreshTitles();
        scripting::ClassEditResult result;
        result.id = done.id;
        result.undo = done.undo;
        result.operations = done.done;
        for (const std::wstring& file : done.files)
        {
            result.files.push_back(fileText(file));
        }
        return result;
    }

    scripting::ClassChecks ClassHostController::classChecks(unsigned long long id)
    {
        const ClassEdits& edits = context_->documents->classEdits();
        scripting::ClassChecks checks;
        checks.running = edits.checking(id);
        for (const EditDiagnostic& d : edits.diagnosticsOf(id))
        {
            scripting::Problem problem;
            problem.severity = d.isError ? "error" : "warning";
            problem.file = fileText(d.path);
            problem.line = d.line;
            problem.column = d.column;
            problem.message = d.message;
            checks.problems.push_back(problem);
        }
        return checks;
    }

    void ClassHostController::scriptStarting(const std::string& code)
    {
        ++run_;
        const std::wstring wide = newui::utf8ToWide(code);
        const std::size_t end = wide.find_first_of(L"\r\n");
        const std::wstring line = wide.substr(0, end);
        const bool whole = end == std::wstring::npos && line.size() <= kMaxLabelChars;
        std::size_t size = line.size() < kMaxLabelChars ? line.size() : kMaxLabelChars;
        if (size > 0 && line[size - 1] >= 0xD800 && line[size - 1] <= 0xDBFF)
        {
            --size;   // not half a surrogate pair
        }
        label_ = "Python: " + newui::wideToUtf8(line.substr(0, size)) + (whole ? "" : "...");
    }

    void ClassHostController::scriptEdited(const std::string& path, const std::wstring& before, const std::wstring& after)
    {
        if (before != after)
        {
            context_->documents->classEdits().record(FileChange{newui::utf8ToWide(path), before, after}, run_, label_);
        }
    }

    unsigned long long ClassHostController::scriptEditedClasses()
    {
        return context_->documents->classEdits().joinRun(run_, label_);
    }
}
