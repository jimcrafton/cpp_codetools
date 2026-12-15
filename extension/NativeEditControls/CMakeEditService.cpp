#include "CMakeEditService.h"

#include <newui/utils.h>

#include <map>
#include <optional>

namespace CodeToolsVsix
{
    namespace
    {
        const char* statusText(EditStatus status)
        {
            switch (status)
            {
            case EditStatus::NotFound:
                return "the file was not found";
            case EditStatus::VersionMismatch:
                return "the file changed while the edit was planned; try again";
            case EditStatus::InvalidEdit:
                return "the planned edit did not fit the file";
            case EditStatus::IoError:
                return "the file could not be written (or is not UTF-8)";
            case EditStatus::Rejected:
                return "the editor refused the change (read-only?)";
            default:
                return "the file could not be edited";
            }
        }

        std::size_t lineAt(const std::wstring& text, std::size_t offset)
        {
            std::size_t line = 1;
            for (std::size_t i = 0; i < offset && i < text.size(); ++i)
            {
                line += text[i] == L'\n' ? 1 : 0;
            }
            return line;
        }
    }

    const char* toString(cmakemodel::EditStatus status)
    {
        switch (status)
        {
        case cmakemodel::EditStatus::Changed:
            return "changed";
        case cmakemodel::EditStatus::Unchanged:
            return "unchanged";
        default:
            return "refused";
        }
    }

    CMakeEditOutcome CMakeEditService::plan(const cmakemodel::Model& model, const CMakeEditRequest& request)
    {
        return run(model, request, false);
    }

    CMakeEditOutcome CMakeEditService::apply(const cmakemodel::Model& model, const CMakeEditRequest& request)
    {
        return run(model, request, true);
    }

    CMakeEditOutcome CMakeEditService::run(const cmakemodel::Model& model, const CMakeEditRequest& request, bool write)
    {
        // What was read, with its version for the write's check. The editor and disk routes answer before getText returns.
        std::map<std::wstring, DocumentSnapshot> snapshots;
        const cmakemodel::ReadText read = [this, &snapshots](const std::filesystem::path& path) -> std::optional<std::wstring> {
            std::optional<std::wstring> text;
            documents_.getText(path, [&](EditStatus status, DocumentSnapshot snapshot) {
                if (status == EditStatus::Ok)
                {
                    text = snapshot.text;
                    snapshots[path.wstring()] = std::move(snapshot);
                }
            });
            return text;
        };

        cmakemodel::FileEditPlan planned;
        const std::filesystem::path item = std::filesystem::u8path(request.item);
        switch (request.kind)
        {
        case CMakeEditRequest::Kind::AddSource:
            planned = cmakemodel::planAddSource(model, request.target, item, read);
            break;
        case CMakeEditRequest::Kind::RemoveSource:
            planned = cmakemodel::planRemoveSource(model, request.target, item, read);
            break;
        case CMakeEditRequest::Kind::AddLink:
            planned = cmakemodel::planAddLink(model, request.target, request.item, request.scope, read);
            break;
        case CMakeEditRequest::Kind::RemoveLink:
            planned = cmakemodel::planRemoveLink(model, request.target, request.item, read);
            break;
        }

        CMakeEditOutcome out;
        out.status = planned.plan.status;
        out.reason = newui::wideToUtf8(planned.plan.reason);
        out.file = planned.file;
        out.line = planned.plan.line;
        out.edits = planned.plan.edits;
        if (out.status != cmakemodel::EditStatus::Changed)
        {
            return out;
        }
        const DocumentSnapshot& snapshot = snapshots[planned.file.wstring()];
        out.before = snapshot.text;
        // An insertion that starts with a line break lands on the next line.
        const cmakemodel::TextEdit& first = out.edits.front();
        const bool newLine = !first.text.empty() && (first.text[0] == L'\n' || first.text[0] == L'\r');
        out.line = static_cast<std::uint32_t>(lineAt(out.before, first.offset) + (newLine ? 1 : 0));
        if (!write)
        {
            return out;
        }

        std::vector<TextEdit> edits;
        for (const cmakemodel::TextEdit& e : out.edits)
        {
            edits.push_back({e.offset, e.length, e.text});
        }
        EditStatus result = EditStatus::IoError;
        bool answered = false;
        documents_.applyEdits(planned.file, snapshot.version, std::move(edits), [&](EditStatus status) {
            result = status;
            answered = true;
        });
        out.applied = answered && result == EditStatus::Ok;
        if (!out.applied)
        {
            out.reason = answered ? statusText(result) : "the edit is still pending";
        }
        return out;
    }
}
