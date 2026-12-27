#include "ClassHostController.h"

#include "../DocumentsController.h"
#include "../ExplorerController.h"
#include "../McpArgs.h"

#include <ClassDiagramEditor.h>
#include <ClassDiagramModel.h>
#include "FileChanges.h"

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

    scripting::DiagramEditResult ClassHostController::editDiagram(const std::string& path, const std::string& operations)
    {
        if (path.empty() || !std::filesystem::u8path(path).is_absolute())
        {
            throw HostError("path must be the .ctdiagram's absolute path");
        }
        if (newui::toLowerCase(std::filesystem::u8path(path).extension().u8string()) != ".ctdiagram")
        {
            throw HostError(path + " is not a class diagram (.ctdiagram)");
        }
        auto* editor = dynamic_cast<ClassDiagramEditor*>(context_->documents->openAt(newui::utf8ToWide(path), 1, 1));
        if (editor == nullptr || editor->view() == nullptr)
        {
            throw HostError("can't open " + path + " as a class diagram");
        }
        ClassDiagramModel& model = editor->view()->model();
        const std::shared_ptr<const ClassSnapshot> classes = classesOf(explorer_);
        model.setSnapshot(classes);
        // Checked first, applied after: all or nothing.
        struct Step
        {
            std::string op;
            std::string id;
            classmodel::Access band = classmodel::Access::Public;
            bool folded = true;
            double x = 0.0;
            double y = 0.0;
        };
        mcp::JsonReply asked;
        json5::from_string(operations, asked.doc());
        std::vector<Step> steps;
        std::size_t index = 0;
        for (const json5::value& op : json5::array_view(asked.doc()))
        {
            ++index;
            Step s;
            s.op = argString(op, "op");
            const auto refuse = [&](const std::string& why) {
                throw HostError("operation " + std::to_string(index) + " (" + s.op + "): " + why + "; nothing was changed");
            };
            if (s.op != "relayout")
            {
                std::string error;
                const classmodel::Type* type = classNamed(*classes, argString(op, "class"), error);
                if (type == nullptr)
                {
                    refuse(error);
                }
                s.id = type->id;
                if ((s.op == "remove" || s.op == "fold" || s.op == "move") && model.box(s.id) == nullptr)
                {
                    refuse(type->qualifiedName + " isn't on the diagram");
                }
            }
            if (s.op == "fold")
            {
                const std::string band = argString(op, "band");
                s.band = band == "private"     ? classmodel::Access::Private
                         : band == "protected" ? classmodel::Access::Protected
                         : band == "readable"  ? classmodel::Access::Readable
                                               : classmodel::Access::Public;
                if (band != "public" && band != "readable" && band != "protected" && band != "private")
                {
                    refuse("band is public, readable (bob), protected or private");
                }
                s.folded = argBool(op, "folded", true);
            }
            else if (s.op == "move")
            {
                s.x = static_cast<double>(argInt(op, "x", 0));
                s.y = static_cast<double>(argInt(op, "y", 0));
            }
            else if (s.op != "add" && s.op != "add_related" && s.op != "remove" && s.op != "relayout")
            {
                refuse("unknown operation (add, add_related, remove, fold, move, relayout)");
            }
            steps.push_back(s);
        }
        if (steps.empty())
        {
            throw HostError("\"operations\" must be a non-empty array");
        }
        scripting::DiagramEditResult result;
        result.edit.path = path;
        result.edit.wasDirty = editor->isDirty();
        editor->documentText(result.edit.before);
        for (const Step& s : steps)
        {
            if (s.op == "add")
            {
                model.addClass(s.id);
            }
            else if (s.op == "add_related")
            {
                model.addRelated(s.id);
            }
            else if (s.op == "remove")
            {
                model.remove(s.id);
            }
            else if (s.op == "fold")
            {
                model.setFolded(s.id, s.band, s.folded);
            }
            else if (s.op == "move")
            {
                model.moveBox(s.id, static_cast<float>(s.x), static_cast<float>(s.y));
            }
            else
            {
                model.relayout();
            }
        }
        editor->documentText(result.edit.after);
        context_->documents->tabs().refreshTitles();
        for (const auto& box : model.boxes())
        {
            result.classes.push_back(box.name);
        }
        return result;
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

    void ClassHostController::scriptEdited(const scripting::FileEdit& edit)
    {
        if (edit.created || edit.before != edit.after)
        {
            context_->documents->classEdits().record(changeOf(edit), run_, label_);
        }
    }

    unsigned long long ClassHostController::scriptEditedClasses()
    {
        return context_->documents->classEdits().joinRun(run_, label_);
    }
}
