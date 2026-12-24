#include "ClassEdits.h"

#include "ClassEditBackend.h"
#include "ExplorerClasses.h"
#include "NativeEditor.h"

#include <classmodel/codeindex.h>

#include <newui/runloop.h>
#include <newui/utils.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace CodeToolsVsix
{
    namespace
    {
        std::string nameOf(const std::wstring& path)
        {
            return std::filesystem::path(path).filename().u8string();
        }

        bool continuationByte(unsigned char c) { return (c & 0xC0) == 0x80; }

        // UTF-8 byte offsets into `utf8` as UTF-16 offsets into the same text. False when one is past the end or inside a
        // character.
        bool wideOffsets(const std::string& utf8, std::vector<std::size_t>& offsets)
        {
            for (std::size_t offset : offsets) {
                if (offset > utf8.size() || (offset < utf8.size() && continuationByte(static_cast<unsigned char>(utf8[offset])))) {
                    return false;
                }
            }
            std::vector<std::size_t> wide(offsets.size());
            std::size_t units = 0;
            for (std::size_t i = 0; i <= utf8.size(); ++i) {
                if (i == utf8.size() || !continuationByte(static_cast<unsigned char>(utf8[i]))) {
                    for (std::size_t k = 0; k < offsets.size(); ++k) {
                        if (offsets[k] == i) {
                            wide[k] = units;
                        }
                    }
                    if (i < utf8.size()) {
                        const unsigned char lead = static_cast<unsigned char>(utf8[i]);
                        units += lead >= 0xF0 ? 2 : 1;   // past the BMP: a surrogate pair
                    }
                }
            }
            offsets = std::move(wide);
            return true;
        }

        // A file's text as an editor shows it, for comparing: no BOM, no carriage returns.
        std::wstring comparable(std::wstring text)
        {
            text.erase(std::remove(text.begin(), text.end(), L'\r'), text.end());
            return text;
        }

        bool diskHas(const std::wstring& path, const std::wstring& text)
        {
            std::ifstream in(std::filesystem::path(path), std::ios::binary);
            if (!in) {
                return false;
            }
            std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) {
                bytes.erase(0, 3);
            }
            return comparable(newui::utf8ToWide(bytes)) == comparable(text);
        }

        // The file a Created change made has a text that change gave it.
        bool diskHasOwn(const FileChange& change)
        {
            return diskHas(change.path, change.after) ||
                   std::any_of(change.earlier.begin(), change.earlier.end(), [&change](const std::wstring& text) { return diskHas(change.path, text); });
        }
    }

    bool unchangedSince(const NativeEditor& editor, const FileChange& change)
    {
        std::wstring now;
        return editor.documentText(now) && now == change.after;
    }

    void FileChange::extendTo(const FileChange& next)
    {
        if (kind == Kind::Created && next.kind != Kind::Removed && after != next.after) {
            earlier.push_back(after);
        }
        after = next.after;
    }

    bool createdAsLeft(const NativeEditor* open, const FileChange& change)
    {
        std::error_code ec;
        if (std::filesystem::exists(std::filesystem::path(change.path), ec) && !diskHasOwn(change)) {
            return false;
        }
        std::wstring now;
        if (open != nullptr && open->documentText(now) && comparable(now) == comparable(change.after)) {
            return true;
        }
        // An editor may word a saved file its own way (the Designer): with no unsaved edits, the file counts.
        return (open == nullptr || !open->isDirty()) && diskHas(change.path, change.after);
    }

    void removeCreated(const FileChange& change)
    {
        if (!diskHasOwn(change)) {
            return;
        }
        namespace fs = std::filesystem;
        const fs::path file(change.path);
        std::error_code ec;
        if (!fs::remove(file, ec) || change.madeFolder.empty()) {
            return;
        }
        const fs::path top(change.madeFolder);
        for (fs::path folder = file.parent_path(); folder != folder.parent_path(); folder = folder.parent_path()) {
            if (!fs::remove(folder, ec) || folder == top) {   // only an empty one goes
                return;
            }
        }
    }

    bool restoreBefore(NativeEditor& editor, const FileChange& change)
    {
        std::wstring now;
        if (!editor.documentText(now)) {
            return false;
        }
        // Only the part that differs: the common start and end stay.
        std::size_t prefix = 0;
        while (prefix < now.size() && prefix < change.before.size() && now[prefix] == change.before[prefix]) {
            ++prefix;
        }
        std::size_t suffix = 0;
        while (suffix < now.size() - prefix && suffix < change.before.size() - prefix &&
               now[now.size() - 1 - suffix] == change.before[change.before.size() - 1 - suffix]) {
            ++suffix;
        }
        if (prefix == now.size() && prefix == change.before.size()) {
            return true;
        }
        // replaceDocumentText: every editor has it (the Designer has no replaceDocumentEdits); one undo step.
        return editor.replaceDocumentText(prefix, now.size() - prefix - suffix,
                                          change.before.substr(prefix, change.before.size() - prefix - suffix));
    }

    namespace
    {
        std::string fileKey(const std::wstring& path)
        {
            return newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(path)));
        }
    }

    std::vector<EditDiagnostic> ClassEdits::testMarkerCheck(const EditCheckInput& input)
    {
        std::vector<EditDiagnostic> found;
        for (const auto& file : input.files) {
            std::size_t line = 1;
            std::size_t start = 0;
            const std::string& text = file.second;
            while (start <= text.size()) {
                std::size_t end = text.find('\n', start);
                if (end == std::string::npos) {
                    end = text.size();
                }
                const std::size_t at = text.find(kTestMarker, start);
                if (at != std::string::npos && at < end) {
                    EditDiagnostic d;
                    d.path = file.first;
                    d.line = line;
                    d.column = at - start + 1;
                    d.message = std::string("test check: ") + kTestMarker + " after \"" + input.label + "\"";
                    d.symbolId = input.subjects.empty() ? std::string() : input.subjects.front();
                    found.push_back(std::move(d));
                }
                start = end + 1;
                ++line;
            }
        }
        return found;
    }

    NativeEditor* ClassEdits::editorFor(const std::wstring& path, bool& opened)
    {
        NativeEditor* editor = nullptr;
        opened = false;
        onEditorWanted.syncCallFirst(*this, path, opened, editor);
        return editor;
    }

    std::string ClassEdits::textOf(const std::wstring& path)
    {
        NativeEditor* editor = nullptr;
        onOpenEditorWanted.syncCallFirst(*this, path, editor);
        std::wstring text;
        if (editor != nullptr && editor->documentText(text)) {
            return newui::wideToUtf8(text);
        }
        std::ifstream in(std::filesystem::path(path), std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) {
            bytes.erase(0, 3);
        }
        return bytes;
    }

    void ClassEdits::setRunLoop(newui::RunLoop* loop)
    {
        if (worker_.joinable()) {
            throw std::runtime_error("ClassEdits::setRunLoop: set once, before any edit");
        }
        loop_ = loop;
        if (loop_ != nullptr) {
            worker_ = std::thread([this, loop]() { workerLoop(loop); });
        }
    }

    bool ClassEdits::apply(const ClassEdit& edit, std::string& error)
    {
        struct Planned
        {
            NativeEditor* editor = nullptr;
            FileChange change;
            std::vector<TextEdit> edits;
        };
        std::vector<Planned> plan;
        std::vector<std::wstring> opened;
        std::vector<std::wstring> hidden;
        const auto fail = [&](const std::string& why) {
            for (const std::wstring& path : opened) {
                onTabDone(*this, path);   // nothing was changed in it
            }
            for (const std::wstring& path : hidden) {
                onHiddenDone(*this, path);
            }
            error = why;
            return false;
        };
        if (edit.files.empty()) {
            return fail("the edit changes no file");
        }
        // Many files that aren't open: hidden buffers, so the user's own tabs aren't buried.
        std::size_t closed = 0;
        for (const ClassEditFile& file : edit.files) {
            NativeEditor* open = nullptr;
            onOpenEditorWanted.syncCallFirst(*this, file.path, open);
            closed += open == nullptr ? 1 : 0;
        }
        const bool useHidden = closed > kHiddenAfter && !onHiddenEditorWanted.empty();
        const std::uint64_t id = nextEntry_ + 1;
        for (const ClassEditFile& file : edit.files) {
            for (const Planned& p : plan) {
                if (newui::toLowerCase(newui::wideToUtf8(p.change.path)) == newui::toLowerCase(newui::wideToUtf8(file.path))) {
                    return fail(nameOf(file.path) + " is in the edit twice");
                }
            }
            if (file.kind == ClassEditFile::Kind::Remove) {
                Planned p;
                p.change.path = file.path;
                p.change.before = newui::utf8ToWide(textOf(file.path));
                p.change.kind = FileChange::Kind::Removed;
                std::error_code ec;
                p.change.onDisk = std::filesystem::exists(std::filesystem::path(file.path), ec);
                plan.push_back(std::move(p));
                continue;
            }
            if (file.kind == ClassEditFile::Kind::Create) {
                NativeEditor* open = nullptr;
                onOpenEditorWanted.syncCallFirst(*this, file.path, open);
                std::error_code ec;
                if (open != nullptr || std::filesystem::exists(std::filesystem::path(file.path), ec)) {
                    return fail(nameOf(file.path) + " already exists");
                }
                Planned p;
                p.change.path = file.path;
                p.change.kind = FileChange::Kind::Created;
                std::string text;
                for (const ByteEdit& e : file.edits) {
                    if (e.offset != 0 || e.length != 0) {
                        return fail("a new file's text is one insert at its start");
                    }
                    text += e.text;
                }
                p.change.after = newui::utf8ToWide(text);
                plan.push_back(std::move(p));
                continue;
            }
            bool openedNow = false;
            NativeEditor* editor = nullptr;
            if (useHidden) {
                onOpenEditorWanted.syncCallFirst(*this, file.path, editor);
                if (editor == nullptr) {
                    onHiddenEditorWanted.syncCallFirst(*this, file.path, id, edit.label, editor);
                    if (editor != nullptr) {
                        hidden.push_back(file.path);
                    }
                }
            }
            if (editor == nullptr) {
                editor = editorFor(file.path, openedNow);
            }
            if (openedNow) {
                opened.push_back(file.path);
            }
            Planned p;
            p.editor = editor;
            p.change.path = file.path;
            if (editor == nullptr || !editor->documentText(p.change.before)) {
                return fail(nameOf(file.path) + " can't be opened as text");
            }
            const std::string utf8 = newui::wideToUtf8(p.change.before);
            std::vector<std::size_t> offsets;
            for (const ByteEdit& e : file.edits) {
                offsets.push_back(e.offset);
                offsets.push_back(e.offset + e.length);
            }
            if (!wideOffsets(utf8, offsets)) {
                return fail("an edit doesn't fit " + nameOf(file.path) + " as it is now");
            }
            for (std::size_t i = 0; i < file.edits.size(); ++i) {
                p.edits.push_back(TextEdit{ offsets[2 * i], offsets[2 * i + 1] - offsets[2 * i], newui::utf8ToWide(file.edits[i].text) });
            }
            p.change.after = p.change.before;
            if (!applyTextEdits(p.change.after, p.edits)) {
                return fail("the edits to " + nameOf(file.path) + " overlap or don't fit");
            }
            plan.push_back(std::move(p));
        }

        // Every file checked: the new files first (an unsaved tab each), then the edits, each as one undo step in its
        // editor, then the files it deletes.
        std::vector<std::wstring> created;
        const auto unmake = [&]() {
            for (const std::wstring& path : created) {
                onTabDone(*this, path);
            }
        };
        for (const Planned& p : plan) {
            if (p.change.kind != FileChange::Kind::Created) {
                continue;
            }
            NativeEditor* made = nullptr;
            onNewEditorWanted.syncCallFirst(*this, p.change.path, p.change.after, made);
            if (made == nullptr) {
                unmake();
                return fail(nameOf(p.change.path) + " couldn't be made");
            }
            created.push_back(p.change.path);
        }
        for (std::size_t i = 0; i < plan.size(); ++i) {
            if (plan[i].change.kind != FileChange::Kind::Edit) {
                continue;
            }
            if (!plan[i].editor->replaceDocumentEdits(plan[i].edits) || !unchangedSince(*plan[i].editor, plan[i].change)) {
                for (std::size_t k = 0; k <= i; ++k) {
                    if (plan[k].change.kind == FileChange::Kind::Edit) {
                        restoreBefore(*plan[k].editor, plan[k].change);
                    }
                }
                unmake();
                return fail(nameOf(plan[i].change.path) + " refused the edit (read-only?)");
            }
        }
        for (const Planned& p : plan) {
            if (p.change.kind != FileChange::Kind::Removed) {
                continue;
            }
            onTabDone(*this, p.change.path);
            std::error_code ec;
            std::filesystem::remove(std::filesystem::path(p.change.path), ec);
        }

        Entry entry;
        entry.id = ++nextEntry_;
        entry.label = edit.label;
        entry.opened = opened;
        entry.hidden = hidden;
        for (const Planned& p : plan) {
            entry.changes.push_back(p.change);
        }
        history_.push_back(entry);
        if (history_.size() > kMaxUndo) {
            history_.erase(history_.begin());
        }

        // Its checks go first. A check still running for an older edit read files this one may have changed: it stops,
        // and runs again after.
        Watched watch;
        watch.id = entry.id;
        watch.label = edit.label;
        watch.subjects = edit.subjects;
        for (const std::string& name : edit.checks) {
            if (checks_.count(name) != 0) {
                watch.checks.push_back(checks_.at(name));
            }
        }
        for (const EditCheck& check : edit.ownChecks) {
            watch.checks.push_back(check);
        }
        for (const FileChange& change : entry.changes) {
            watch.files.push_back(change.path);
        }
        for (const std::wstring& path : edit.reads) {
            bool known = false;
            for (const std::wstring& p : watch.files) {
                known = known || newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(p))) ==
                                     newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(path)));
            }
            if (!known) {
                watch.files.push_back(path);
            }
        }
        if (!watch.checks.empty()) {
            requeueRunning();
            watched_.push_back(std::move(watch));
            queueChecks(watched_.back(), true);
        }
        if (!grouping_) {
            onApplied(*this, entry.changes);
        }
        onChanged(*this);
        return true;
    }

    void ClassEdits::beginGroup()
    {
        if (grouping_) {
            throw std::runtime_error("ClassEdits::beginGroup: a group is open already");
        }
        grouping_ = true;
        groupFirst_ = nextEntry_ + 1;
    }

    void ClassEdits::cancelGroup()
    {
        if (!grouping_) {
            throw std::runtime_error("ClassEdits::cancelGroup: no group is open");
        }
        while (!history_.empty() && history_.back().id >= groupFirst_) {
            std::string error;
            if (!undo(error)) {
                throw std::runtime_error("ClassEdits::cancelGroup: " + error);
            }
        }
        grouping_ = false;
    }

    std::uint64_t ClassEdits::endGroup(const std::string& label)
    {
        if (!grouping_) {
            throw std::runtime_error("ClassEdits::endGroup: no group is open");
        }
        grouping_ = false;
        std::size_t first = history_.size();
        while (first > 0 && history_[first - 1].id >= groupFirst_) {
            --first;
        }
        if (first == history_.size()) {
            return 0;
        }
        mergeFrom(first, label);
        const Entry merged = history_.back();
        if (!merged.changes.empty()) {
            onApplied(*this, merged.changes);
        }
        onChanged(*this);
        return merged.id;
    }

    void ClassEdits::mergeFrom(std::size_t first, const std::string& label)
    {
        const auto addOnce = [](std::vector<std::wstring>& to, const std::wstring& path) {
            for (const std::wstring& p : to) {
                if (fileKey(p) == fileKey(path)) {
                    return;
                }
            }
            to.push_back(path);
        };
        // One change a file: its first `before`, its last `after`.
        Entry merged;
        merged.id = ++nextEntry_;
        merged.label = label;
        merged.run = history_.back().run;
        std::vector<bool> gone;
        for (std::size_t i = first; i < history_.size(); ++i) {
            for (const FileChange& change : history_[i].changes) {
                std::size_t at = merged.changes.size();
                for (std::size_t k = 0; k < merged.changes.size(); ++k) {
                    if (fileKey(merged.changes[k].path) == fileKey(change.path)) {
                        at = k;
                    }
                }
                if (at == merged.changes.size()) {
                    merged.changes.push_back(change);
                    gone.push_back(false);
                    continue;
                }
                FileChange& m = merged.changes[at];
                m.extendTo(change);
                if (change.kind == FileChange::Kind::Removed) {
                    gone[at] = m.kind == FileChange::Kind::Created;   // made and taken away again: nothing to undo
                    m.kind = FileChange::Kind::Removed;
                    m.onDisk = change.onDisk;
                } else if (change.kind == FileChange::Kind::Created && m.kind == FileChange::Kind::Removed) {
                    m.kind = FileChange::Kind::Edit;
                    gone[at] = false;
                }
            }
            for (const std::wstring& p : history_[i].opened) {
                addOnce(merged.opened, p);
            }
            for (const std::wstring& p : history_[i].hidden) {
                addOnce(merged.hidden, p);
            }
        }
        std::vector<FileChange> kept;
        for (std::size_t k = 0; k < merged.changes.size(); ++k) {
            const FileChange& m = merged.changes[k];
            if (!gone[k] && !(m.kind == FileChange::Kind::Edit && m.before == m.after)) {
                kept.push_back(m);
            }
        }
        merged.changes = std::move(kept);
        // The edits' checks run together, on the result.
        Watched watch;
        watch.id = merged.id;
        watch.label = label;
        for (std::size_t i = first; i < history_.size(); ++i) {
            const std::uint64_t id = history_[i].id;
            cancelJobs(id);
            for (auto it = watched_.begin(); it != watched_.end();) {
                if (it->id != id) {
                    ++it;
                    continue;
                }
                watch.subjects.insert(watch.subjects.end(), it->subjects.begin(), it->subjects.end());
                watch.checks.insert(watch.checks.end(), it->checks.begin(), it->checks.end());
                for (const std::wstring& p : it->files) {
                    addOnce(watch.files, p);
                }
                it = watched_.erase(it);
            }
        }
        history_.erase(history_.begin() + static_cast<std::ptrdiff_t>(first), history_.end());
        history_.push_back(merged);
        if (history_.size() > kMaxUndo) {
            history_.erase(history_.begin());
        }
        if (!watch.checks.empty()) {
            requeueRunning();
            watched_.push_back(std::move(watch));
            queueChecks(watched_.back(), true);
        }
        publish();
    }

    std::uint64_t ClassEdits::record(const FileChange& change, std::uint64_t run, const std::string& label)
    {
        if (grouping_) {
            throw std::runtime_error("ClassEdits::record: a group is open");
        }
        Entry entry;
        entry.id = ++nextEntry_;
        entry.label = label;
        entry.changes.push_back(change);
        history_.push_back(entry);
        return joinRun(run, label);
    }

    std::uint64_t ClassEdits::joinRun(std::uint64_t run, const std::string& label)
    {
        if (grouping_ || history_.empty()) {
            throw std::runtime_error("ClassEdits::joinRun: no edit to join, or a group is open");
        }
        Entry& last = history_.back();
        last.run = run;
        last.label = label;
        bool joins = history_.size() > 1 && history_[history_.size() - 2].run == run;
        if (joins) {
            for (const FileChange& before : history_[history_.size() - 2].changes) {
                for (const FileChange& after : last.changes) {
                    joins = joins && (fileKey(before.path) != fileKey(after.path) || before.after == after.before);
                }
            }
        }
        if (joins) {
            mergeFrom(history_.size() - 2, label);
        }
        if (history_.size() > kMaxUndo) {
            history_.erase(history_.begin());
        }
        const std::uint64_t id = history_.back().changes.empty() ? 0 : history_.back().id;
        if (id == 0) {
            const std::uint64_t gone = history_.back().id;
            history_.pop_back();
            cancelJobs(gone);
            watched_.erase(std::remove_if(watched_.begin(), watched_.end(), [gone](const Watched& w) { return w.id == gone; }), watched_.end());
            publish();
        }
        onChanged(*this);
        return id;
    }

    std::vector<std::pair<std::wstring, std::wstring>> ClassEdits::changesOf(std::uint64_t id) const
    {
        std::vector<std::pair<std::wstring, std::wstring>> out;
        for (const Entry& e : history_) {
            if (e.id == id) {
                for (const FileChange& c : e.changes) {
                    out.emplace_back(c.path, c.after);
                }
            }
        }
        return out;
    }

    bool ClassEdits::checking(std::uint64_t id) const
    {
        for (const Watched& w : watched_) {
            if (w.id == id) {
                return !w.delivered;
            }
        }
        return false;
    }

    std::vector<EditDiagnostic> ClassEdits::diagnosticsOf(std::uint64_t id) const
    {
        for (const Watched& w : watched_) {
            if (w.id == id) {
                return w.found;
            }
        }
        return {};
    }

    bool ClassEdits::undo(std::string& error)
    {
        if (history_.empty()) {
            error = "there is no class edit to undo";
            return false;
        }
        const Entry entry = history_.back();
        std::vector<NativeEditor*> editors;
        std::vector<bool> restore;
        std::string changed;
        for (const FileChange& change : entry.changes) {
            if (change.kind == FileChange::Kind::Created) {
                // Its buffer (or, saved and closed, the file) still as the edit made it.
                NativeEditor* open = nullptr;
                onOpenEditorWanted.syncCallFirst(*this, change.path, open);
                if (!createdAsLeft(open, change)) {
                    changed += (changed.empty() ? "" : ", ") + nameOf(change.path);
                }
                editors.push_back(nullptr);
                restore.push_back(false);
                continue;
            }
            if (change.kind == FileChange::Kind::Removed) {
                std::error_code ec;
                NativeEditor* open = nullptr;
                onOpenEditorWanted.syncCallFirst(*this, change.path, open);
                if (open != nullptr || std::filesystem::exists(std::filesystem::path(change.path), ec)) {
                    changed += (changed.empty() ? "" : ", ") + nameOf(change.path) + " (made again)";
                }
                editors.push_back(nullptr);
                restore.push_back(false);
                continue;
            }
            bool opened = false;
            NativeEditor* editor = editorFor(change.path, opened);
            std::wstring now;
            const bool readable = editor != nullptr && editor->documentText(now);
            const bool asLeft = readable && now == change.after;
            const bool undoneThere = readable && now == change.before;   // its own editor's undo took it back
            if (!asLeft && !undoneThere) {
                changed += (changed.empty() ? "" : ", ") + nameOf(change.path);
            }
            editors.push_back(editor);
            restore.push_back(asLeft && change.before != change.after);
        }
        if (!changed.empty()) {
            error = "\"" + entry.label + "\" was not undone: " + changed + " changed since";
            return false;
        }
        std::vector<FileChange> reversed;
        for (std::size_t i = 0; i < entry.changes.size(); ++i) {
            if (!restore[i]) {
                continue;
            }
            if (!restoreBefore(*editors[i], entry.changes[i])) {
                throw std::runtime_error("ClassEdits::undo: an editor that took the edit refused its undo");
            }
            reversed.push_back(FileChange{ entry.changes[i].path, entry.changes[i].after, entry.changes[i].before });
        }
        for (const FileChange& change : entry.changes) {
            if (change.kind == FileChange::Kind::Created) {
                onTabDone(*this, change.path);
                removeCreated(change);   // saved since: the file goes too
                reversed.push_back(FileChange{ change.path, change.after, std::wstring(), FileChange::Kind::Removed });
            } else if (change.kind == FileChange::Kind::Removed && !change.onDisk) {
                NativeEditor* made = nullptr;
                onNewEditorWanted.syncCallFirst(*this, change.path, change.before, made);   // the unsaved buffer again
                reversed.push_back(FileChange{ change.path, std::wstring(), change.before, FileChange::Kind::Created });
            } else if (change.kind == FileChange::Kind::Removed) {
                std::error_code ec;
                std::filesystem::create_directories(std::filesystem::path(change.path).parent_path(), ec);
                std::ofstream out(std::filesystem::path(change.path), std::ios::binary);
                out << newui::wideToUtf8(change.before);
                reversed.push_back(FileChange{ change.path, std::wstring(), change.before, FileChange::Kind::Created });
            }
        }
        history_.pop_back();
        for (const std::wstring& path : entry.opened) {
            for (const FileChange& change : entry.changes) {
                if (change.path == path && diskHas(path, change.before)) {
                    onTabDone(*this, path);   // as it was when the edit opened it, and nobody saved it since
                }
            }
        }
        for (const std::wstring& path : entry.hidden) {
            for (const FileChange& change : entry.changes) {
                if (change.path == path && diskHas(path, change.before)) {
                    onHiddenDone(*this, path);
                }
            }
        }
        // Its diagnostics go with it.
        cancelJobs(entry.id);
        for (auto it = watched_.begin(); it != watched_.end(); ++it) {
            if (it->id == entry.id) {
                watched_.erase(it);
                break;
            }
        }
        publish();
        if (!reversed.empty() && !grouping_) {
            onApplied(*this, reversed);
        }
        onChanged(*this);
        return true;
    }

    bool ClassEdits::lastEditOf(const std::wstring& path, std::uint64_t& id, std::string& label, bool& untouched)
    {
        const std::string key = newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(path)));
        for (auto entry = history_.rbegin(); entry != history_.rend(); ++entry) {
            for (const FileChange& change : entry->changes) {
                if (newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(change.path))) != key) {
                    continue;
                }
                NativeEditor* editor = nullptr;
                onOpenEditorWanted.syncCallFirst(*this, change.path, editor);
                id = entry->id;
                label = entry->label;
                untouched = editor != nullptr && unchangedSince(*editor, change);
                return true;
            }
        }
        return false;
    }

    bool ClassEdits::hasEdit(std::uint64_t id) const
    {
        for (const Entry& entry : history_) {
            if (entry.id == id) {
                return true;
            }
        }
        return false;
    }

    std::vector<std::wstring> ClassEdits::filesOf(std::uint64_t id) const
    {
        std::vector<std::wstring> out;
        for (const Entry& entry : history_) {
            if (entry.id == id) {
                for (const FileChange& change : entry.changes) {
                    out.push_back(change.path);
                }
            }
        }
        return out;
    }

    void ClassEdits::dropFile(const std::wstring& path)
    {
        const std::string key = newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(path)));
        const auto same = [&key](const std::wstring& p) { return newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(p))) == key; };
        for (Entry& entry : history_) {
            entry.changes.erase(std::remove_if(entry.changes.begin(), entry.changes.end(),
                                               [&same](const FileChange& c) { return same(c.path); }),
                                entry.changes.end());
            entry.opened.erase(std::remove_if(entry.opened.begin(), entry.opened.end(), same), entry.opened.end());
            entry.hidden.erase(std::remove_if(entry.hidden.begin(), entry.hidden.end(), same), entry.hidden.end());
        }
        onChanged(*this);
    }

    bool ClassEdits::reloadHidden(const std::wstring& path, std::string& reloadedFrom)
    {
        reloadedFrom.clear();
        std::uint64_t id = 0;
        std::string label;
        bool untouched = false;
        if (!lastEditOf(path, id, label, untouched)) {
            return true;   // no edit holds anything in it: the file wins
        }
        if (!untouched) {
            auto answer = reloadAnswers_.find(id);
            if (answer == reloadAnswers_.end()) {
                bool reload = false;
                if (!onReloadAsked.syncCallFirst(*this, path, label, reload).handled()) {
                    return false;
                }
                answer = reloadAnswers_.emplace(id, reload).first;
            }
            if (!answer->second) {
                return false;
            }
        }
        dropFile(path);
        reloadedFrom = label;
        return true;
    }

    ClassEdits::ClassEdits() = default;
    ClassEdits::~ClassEdits() = default;

    void ClassEdits::addBackend(std::unique_ptr<ClassEditBackend> backend)
    {
        const std::string language = backend->language();
        backends_[language] = std::move(backend);
    }

    const ClassEditBackend* ClassEdits::backendFor(const std::string& language) const
    {
        const auto it = backends_.find(language);
        return it != backends_.end() ? it->second.get() : nullptr;
    }

    bool ClassEdits::request(const MemberEditRequest& request, std::string& error)
    {
        EditContext context;
        onContextWanted.syncCallFirst(*this, context.index, context.classes);
        onProjectWanted.syncCallFirst(*this, context.cmake, context.projectRoot);
        const classmodel::Type* type = context.classes != nullptr ? context.classes->find(request.classId) : nullptr;
        const bool newClass = request.op == MemberEditRequest::Op::NewClass;
        if (type == nullptr && !newClass) {
            error = "the class isn't in the class model yet";
            return false;
        }
        const std::string language = newClass ? request.language : type->language;
        const ClassEditBackend* backend = backendFor(language);
        if (backend == nullptr) {
            error = "classes in " + language + " can't be edited here yet";
            return false;
        }
        context.textOf = [this](const std::wstring& path) { return textOf(path); };
        context.reindex = [this](const std::string& file, const std::string& text) {
            std::shared_ptr<const classmodel::CodeIndex> fresh;
            onIndexRefreshWanted.syncCallFirst(*this, file, text, fresh);
            return fresh;
        };
        context.unindexedFiles = [this]() {
            std::vector<std::string> files;
            onUnindexedFilesWanted.syncCallFirst(*this, files);
            return files;
        };
        ClassEdit edit;
        if (!backend->plan(request, context, edit, error)) {
            return false;
        }
        return apply(edit, error);
    }

    std::string ClassEdits::memberText(const std::string& classId, const std::string& memberId, MemberText what)
    {
        std::shared_ptr<const classmodel::CodeIndex> index;
        EditContext context;
        onContextWanted.syncCallFirst(*this, index, context.classes);
        const classmodel::Type* type = context.classes != nullptr ? context.classes->find(classId) : nullptr;
        const ClassEditBackend* backend = type != nullptr ? backendFor(type->language) : nullptr;
        if (backend == nullptr) {
            return std::string();
        }
        context.textOf = [this](const std::wstring& path) { return textOf(path); };
        return backend->memberText(classId, memberId, what, context);
    }

    void ClassEdits::addCheck(const std::string& name, EditCheck check)
    {
        checks_[name] = std::move(check);
    }

    ClassEdits::Watched* ClassEdits::watched(std::uint64_t entry)
    {
        for (Watched& w : watched_) {
            if (w.id == entry) {
                return &w;
            }
        }
        return nullptr;
    }

    void ClassEdits::queueChecks(Watched& edit, bool first)
    {
        Job job;
        job.entry = edit.id;
        job.id = ++nextJob_;
        job.checks = edit.checks;
        // What it reads: the edited files and the files its diagnostics are in, as they are now.
        std::vector<std::wstring> paths = edit.files;
        for (const EditDiagnostic& d : edit.found) {
            bool known = false;
            for (const std::wstring& p : paths) {
                known = known || newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(p))) == newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(d.path)));
            }
            if (!known) {
                paths.push_back(d.path);
            }
        }
        job.input.label = edit.label;
        job.input.subjects = edit.subjects;
        for (const std::wstring& path : paths) {
            job.input.files.emplace_back(path, textOf(path));
        }
        onContextWanted.syncCallFirst(*this, job.input.index, job.input.classes);
        job.cancel = std::make_shared<std::atomic<bool>>(false);
        job.input.cancel = job.cancel;
        edit.job = job.id;
        edit.delivered = false;
        edit.read = job.input.files;
        edit.index = job.input.index;
        edit.classes = job.input.classes;

        if (loop_ == nullptr) {
            deliver(job.entry, job.id, runChecks(job));
            return;
        }
        cancelJobs(edit.id);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (first) {
                queue_.push_front(std::move(job));
            } else {
                queue_.push_back(std::move(job));
            }
        }
        wake_.notify_one();
    }

    void ClassEdits::cancelJobs(std::uint64_t entry)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = queue_.begin(); it != queue_.end();) {
            it = it->entry == entry ? queue_.erase(it) : std::next(it);
        }
        if (runningEntry_ == entry && runningCancel_) {
            runningCancel_->store(true);
        }
    }

    void ClassEdits::requeueRunning()
    {
        std::uint64_t entry = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (runningCancel_ == nullptr || runningCancel_->load()) {
                return;
            }
            entry = runningEntry_;
        }
        if (Watched* w = watched(entry)) {
            queueChecks(*w, false);   // cancels the running one
        }
    }

    void ClassEdits::recheck()
    {
        if (watched_.empty()) {
            return;
        }
        if (loop_ == nullptr) {
            runRecheck();
            return;
        }
        // One pass after the changes settle.
        if (recheckTimer_ != 0) {
            loop_->cancelDelayed(recheckTimer_);
        }
        recheckTimer_ = loop_->postDelayed(this, kRecheckDelay, [this]() {
            recheckTimer_ = 0;
            runRecheck();
            return false;
        });
    }

    void ClassEdits::runRecheck()
    {
        std::shared_ptr<const classmodel::CodeIndex> index;
        std::shared_ptr<const ClassSnapshot> classes;
        onContextWanted.syncCallFirst(*this, index, classes);
        // By index: queueChecks may answer at once (no run loop) and drop an entry.
        std::vector<std::uint64_t> ids;
        for (const Watched& w : watched_) {
            ids.push_back(w.id);
        }
        for (std::uint64_t id : ids) {
            Watched* w = watched(id);
            if (w == nullptr) {
                continue;
            }
            bool same = (index == nullptr) == (w->index == nullptr) && (index == nullptr || index->sameAs(*w->index)) &&
                        classes == w->classes;
            for (std::size_t i = 0; same && i < w->read.size(); ++i) {
                same = textOf(w->read[i].first) == w->read[i].second;
            }
            if (!same) {
                queueChecks(*w, false);
            }
        }
    }

    std::vector<EditDiagnostic> ClassEdits::runChecks(const Job& job)
    {
        std::vector<EditDiagnostic> found;
        for (const EditCheck& check : job.checks) {
            if (job.input.cancelled()) {
                break;
            }
            std::vector<EditDiagnostic> more = check(job.input);
            found.insert(found.end(), more.begin(), more.end());
        }
        return found;
    }

    void ClassEdits::workerLoop(newui::RunLoop* loop)
    {
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [this]() { return stopping_ || !queue_.empty(); });
                if (stopping_) {
                    return;
                }
                job = std::move(queue_.front());
                queue_.pop_front();
                runningEntry_ = job.entry;
                runningCancel_ = job.cancel;
            }
            std::vector<EditDiagnostic> found = runChecks(job);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                runningEntry_ = 0;
                runningCancel_.reset();
            }
            if (!job.cancel->load()) {
                loop->post(this, [this, entry = job.entry, id = job.id, found = std::move(found)]() mutable {
                    deliver(entry, id, std::move(found));
                });
            }
        }
    }

    void ClassEdits::deliver(std::uint64_t entry, std::uint64_t job, std::vector<EditDiagnostic> found)
    {
        Watched* w = watched(entry);
        if (w == nullptr || w->job != job) {
            return;   // undone, or a newer run is wanted
        }
        w->delivered = true;
        if (found.empty()) {
            // Nothing (left) to report: it stops being watched.
            for (auto it = watched_.begin(); it != watched_.end(); ++it) {
                if (it->id == entry) {
                    watched_.erase(it);
                    break;
                }
            }
        } else {
            w->found = std::move(found);
        }
        publish();
    }

    void ClassEdits::publish()
    {
        std::vector<EditDiagnostic> all;
        for (const Watched& w : watched_) {
            all.insert(all.end(), w.found.begin(), w.found.end());
        }
        if (all == diagnostics_) {
            return;
        }
        diagnostics_ = std::move(all);
        ++run_;
        onChanged(*this);
    }

    void ClassEdits::beforeDestruction()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            queue_.clear();
            if (runningCancel_) {
                runningCancel_->store(true);
            }
        }
        wake_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
        if (loop_ != nullptr) {
            if (recheckTimer_ != 0) {
                loop_->cancelDelayed(recheckTimer_);
            }
            loop_->cancelPosts(this);
        }
        newui::Model::beforeDestruction();
    }
}
