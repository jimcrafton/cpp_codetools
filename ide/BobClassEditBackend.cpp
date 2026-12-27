#include "BobClassEditBackend.h"

#include <classmodel/diagram.h>

#include <build/bobserve.h>

#include <cpptools/projectindex.h>

#include <newui/utils.h>

#include <ExplorerClasses.h>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <set>

namespace codetools
{
    using CodeToolsVsix::ClassEdit;
    using CodeToolsVsix::EditCheck;
    using CodeToolsVsix::EditCheckInput;
    using CodeToolsVsix::EditContext;
    using CodeToolsVsix::EditDiagnostic;
    using CodeToolsVsix::MemberEditRequest;

    namespace
    {
        constexpr std::chrono::seconds kCheckLimit{ 60 };   // for all of one check's answers

        std::wstring widePath(const std::string& path)
        {
            return std::filesystem::u8path(path).make_preferred().wstring();
        }

        // Every file's errors, asked at once; false when bob failed or the check was cancelled.
        bool errorsOf(build::BobFrontEnd& bob, const BobFolder& folder, const EditCheckInput& input,
                      std::map<std::string, std::vector<build::BobProblem>>& out)
        {
            struct Answers
            {
                std::mutex mutex;
                std::condition_variable wake;
                std::size_t left = 0;
                bool ok = true;
                std::map<std::string, std::vector<build::BobProblem>> errors;
            };
            const auto answers = std::make_shared<Answers>();
            answers->left = folder.files.size();
            for (const auto& file : folder.files)
            {
                const std::string path = file.first;
                bob.diagnostics(path, [answers, path](bool ok, const build::BobDiagnostics& found) {
                    std::lock_guard lock(answers->mutex);
                    for (const build::BobProblem& problem : found.problems)
                    {
                        if (problem.severity == "error")
                        {
                            answers->errors[path].push_back(problem);
                        }
                    }
                    answers->ok = answers->ok && ok;
                    --answers->left;
                    answers->wake.notify_all();
                });
            }
            const auto until = std::chrono::steady_clock::now() + kCheckLimit;
            std::unique_lock lock(answers->mutex);
            while (answers->left > 0)
            {
                answers->wake.wait_for(lock, std::chrono::milliseconds(50));
                if (input.cancelled() || std::chrono::steady_clock::now() > until)
                {
                    return false;
                }
            }
            out = answers->errors;
            return answers->ok;
        }

        std::vector<EditDiagnostic> newErrors(const BobFolder& folder, const std::string& subject, const EditCheckInput& input)
        {
            std::vector<EditDiagnostic> out;
            // Its own: the shared one must not see an edit that isn't made.
            const std::unique_ptr<build::BobFrontEnd> own = build::makeBobFrontEnd(folder.separateProcess, folder.bobc);
            build::BobFrontEnd& bob = *own;
            const auto stopped = std::make_shared<BobFaults>();
            build::BobContainment containment = folder.containment;
            containment.onFault = [stopped, tell = folder.containment.onFault](const build::BobFault& fault) {
                stopped->put(fault);
                if (tell)
                {
                    tell(fault);
                }
            };
            std::string error;
            if (!bob.start(folder.options, nullptr, std::move(containment), error))
            {
                return out;
            }
            // bob said nothing about the edit, which must not look like "no errors".
            const auto unchecked = [&]() {
                bob.stop();   // what it noticed has arrived by then
                for (const build::BobFault& fault : stopped->take())
                {
                    EditDiagnostic d;
                    d.path = widePath(fault.path.empty() ? folder.files.begin()->first : fault.path);
                    d.line = 1;
                    d.column = 1;
                    d.message = "bob's front end failed on this file, so the edit isn't checked: " + fault.what;
                    d.symbolId = subject;
                    out.push_back(std::move(d));
                    break;
                }
                return out;
            };
            for (const auto& file : folder.files)
            {
                bob.open(file.first, *file.second.text, 1, file.second.options ? &*file.second.options : nullptr);
            }
            std::map<std::string, std::vector<build::BobProblem>> before;
            std::map<std::string, std::vector<build::BobProblem>> after;
            if (!errorsOf(bob, folder, input, before))
            {
                return unchecked();
            }
            for (const auto& now : input.files)
            {
                const std::string path = cpptools::ProjectIndex::normalizePath(std::filesystem::path(now.first).generic_u8string());
                const auto was = folder.files.find(path);
                if (was != folder.files.end() && *was->second.text != now.second)
                {
                    bob.change(path, now.second, 2);
                }
            }
            if (!errorsOf(bob, folder, input, after))
            {
                return unchecked();
            }
            for (const auto& file : after)
            {
                std::multiset<std::string> known;
                for (const build::BobProblem& problem : before[file.first])
                {
                    known.insert(problem.code + problem.message);
                }
                for (const build::BobProblem& problem : file.second)
                {
                    const auto had = known.find(problem.code + problem.message);
                    if (had != known.end())
                    {
                        known.erase(had);
                        continue;
                    }
                    EditDiagnostic d;
                    d.path = widePath(file.first);
                    d.line = problem.range.line;
                    d.column = problem.range.column;
                    d.message = problem.message + (problem.code.empty() ? "" : " [" + problem.code + "]");
                    d.symbolId = subject;
                    out.push_back(std::move(d));
                }
            }
            return out;
        }
    }

    bool BobClassEditBackend::supports(MemberEditRequest::Op op) const
    {
        using Op = MemberEditRequest::Op;
        return op == Op::Access || op == Op::Delete || op == Op::Rename || op == Op::AddField || op == Op::AddMethod;
    }

    BobFolder BobClassEditBackend::around(const BobFolder& folder, const std::string& path)
    {
        std::map<std::string, bobclasses::Unit> units;
        std::map<std::string, std::vector<std::string>> filesOf;   // a module's name -> the files that say they are it
        for (const auto& file : folder.files)
        {
            const bobclasses::Unit unit = bobclasses::unitOf(*file.second.text);
            filesOf[unit.name].push_back(file.first);
            units[file.first] = unit;
        }
        std::set<std::string> chosen{ path };
        bool grew = true;
        while (grew)   // its importers, through other modules too
        {
            grew = false;
            for (const auto& unit : units)
            {
                for (const std::string& import : unit.second.imports)
                {
                    for (const std::string& file : filesOf[import])
                    {
                        grew = (chosen.count(file) != 0 && chosen.insert(unit.first).second) || grew;
                    }
                }
            }
        }
        std::vector<std::string> pending(chosen.begin(), chosen.end());
        while (!pending.empty())   // and what they all import
        {
            const std::string file = pending.back();
            pending.pop_back();
            for (const std::string& import : units[file].imports)
            {
                for (const std::string& needed : filesOf[import])
                {
                    if (chosen.insert(needed).second)
                    {
                        pending.push_back(needed);
                    }
                }
            }
        }
        BobFolder out;
        out.options = folder.options;
        out.separateProcess = folder.separateProcess;
        out.bobc = folder.bobc;
        out.containment = folder.containment;
        for (const std::string& file : chosen)
        {
            const auto found = folder.files.find(file);
            if (found != folder.files.end())
            {
                out.files.insert(*found);
            }
        }
        return out;
    }

    std::vector<EditCheck> BobClassEditBackend::checksFor(const MemberEditRequest& request, const EditContext& context) const
    {
        const classmodel::Type* type = context.classes != nullptr ? context.classes->find(request.classId) : nullptr;
        BobFolder folder;
        onFolderWanted.syncCallFirst(*this, folder);
        if (type == nullptr || (!folder.separateProcess && !build::BobAnalysis::available()))
        {
            return {};
        }
        const auto related = std::make_shared<const BobFolder>(around(folder, type->decl.file));
        const std::string subject = request.memberId.empty() || request.op == MemberEditRequest::Op::Delete ? request.classId : request.memberId;
        return { [related, subject](const EditCheckInput& input) { return newErrors(*related, subject, input); } };
    }

    bool BobClassEditBackend::planRename(const MemberEditRequest& request, const std::string& path, const bobclasses::Source& source,
                                         ClassEdit& edit, std::string& error) const
    {
        build::BobRange at;
        std::string name;
        for (const build::BobType& type : source.types)
        {
            if (bobclasses::typeId(type) != request.classId)
            {
                continue;
            }
            if (request.memberId.empty())
            {
                at = type.nameRange;
                name = type.name;
            }
            for (const build::BobField& field : type.fields)
            {
                if (bobclasses::fieldId(type, field) == request.memberId)
                {
                    at = field.nameRange;
                    name = field.name;
                }
            }
            for (const build::BobMessage& message : type.messages)
            {
                if (bobclasses::messageId(type, message) == request.memberId)
                {
                    at = message.nameRange;
                    name = message.selector;
                }
            }
        }
        if (at.line == 0)
        {
            error = "it isn't in the file any more";
            return false;
        }
        build::BobRename renamed;
        onRenameWanted.syncCallFirst(*this, path, source.text, at.line, at.column, request.text, renamed, error);
        if (!error.empty())
        {
            return false;
        }
        if (renamed.files.empty())
        {
            error = "nothing to change";
            return false;
        }
        // No check of its own: bob analyzed the result before it answered.
        for (const build::BobFileEdits& changed : renamed.files)
        {
            CodeToolsVsix::ClassEditFile file;
            file.path = widePath(changed.path);
            for (const build::BobFix& fix : changed.edits)
            {
                file.edits.push_back(CodeToolsVsix::ByteEdit{ fix.range.offset, fix.range.endOffset - fix.range.offset, fix.text });
            }
            edit.files.push_back(std::move(file));
        }
        edit.label = "Rename " + name + " to " + request.text;
        return true;
    }

    bool BobClassEditBackend::plan(const MemberEditRequest& request, const EditContext& context, ClassEdit& edit, std::string& error) const
    {
        using Op = MemberEditRequest::Op;
        const classmodel::Type* type = context.classes != nullptr ? context.classes->find(request.classId) : nullptr;
        if (!supports(request.op))
        {
            error = "that edit isn't available for bob classes yet";
            return false;
        }
        if (type == nullptr)
        {
            error = "the class isn't in the class model yet";
            return false;
        }
        const std::string& path = type->decl.file;
        bobclasses::Source source;
        const std::string text = context.textOf(widePath(path));
        onSourceWanted.syncCallFirst(*this, path, text, source, error);
        if (!error.empty())
        {
            return false;
        }
        if (request.op == Op::Rename)
        {
            return planRename(request, path, source, edit, error);
        }
        CodeToolsVsix::ClassEditFile file;
        file.path = widePath(path);
        std::string member;
        for (const classmodel::Field& f : type->fields)
        {
            member = f.id == request.memberId ? f.name : member;
        }
        for (const classmodel::Method& m : type->methods)
        {
            member = m.id == request.memberId ? m.name : member;
        }
        bool planned = false;
        switch (request.op)
        {
            case Op::Access:
                planned = bobclasses::planAccess(source, request.classId, request.memberId, request.access, file.edits, error);
                edit.label = "Make " + member + " " + classmodel::accessName(request.access);
                break;
            case Op::Delete:
                planned = bobclasses::planDelete(source, request.classId, request.memberId, file.edits, error);
                edit.label = "Delete " + member;
                break;
            case Op::AddField:
                planned = bobclasses::planAddField(source, request.classId, request.access, request.text, file.edits, error);
                edit.label = "Add a field to " + type->name;
                break;
            default:
                planned = bobclasses::planAddMessage(source, request.classId, request.access, request.text, file.edits, error);
                edit.label = "Add a message to " + type->name;
                break;
        }
        if (!planned)
        {
            return false;
        }
        edit.files.push_back(std::move(file));
        edit.subjects = { request.memberId.empty() || request.op == Op::Delete ? request.classId : request.memberId };
        BobFolder folder;
        onFolderWanted.syncCallFirst(*this, folder);
        for (const auto& other : around(folder, path).files)
        {
            if (other.first != path)
            {
                edit.reads.push_back(widePath(other.first));
            }
        }
        edit.ownChecks = checksFor(request, context);
        return true;
    }
}
