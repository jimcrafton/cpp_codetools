#include "ClassEdits.h"

#include "NativeEditor.h"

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
    }

    bool unchangedSince(const NativeEditor& editor, const FileChange& change)
    {
        std::wstring now;
        return editor.documentText(now) && now == change.after;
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
        const auto fail = [&](const std::string& why) {
            for (const std::wstring& path : opened) {
                onTabDone(*this, path);   // nothing was changed in it
            }
            error = why;
            return false;
        };
        if (edit.files.empty()) {
            return fail("the edit changes no file");
        }
        for (const ClassEditFile& file : edit.files) {
            for (const Planned& p : plan) {
                if (newui::toLowerCase(newui::wideToUtf8(p.change.path)) == newui::toLowerCase(newui::wideToUtf8(file.path))) {
                    return fail(nameOf(file.path) + " is in the edit twice");
                }
            }
            bool openedNow = false;
            NativeEditor* editor = editorFor(file.path, openedNow);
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

        // Every file checked: now change them, each as one undo step in its editor.
        for (std::size_t i = 0; i < plan.size(); ++i) {
            if (!plan[i].editor->replaceDocumentEdits(plan[i].edits) || !unchangedSince(*plan[i].editor, plan[i].change)) {
                for (std::size_t k = 0; k <= i; ++k) {
                    restoreBefore(*plan[k].editor, plan[k].change);
                }
                return fail(nameOf(plan[i].change.path) + " refused the edit (read-only?)");
            }
        }

        Entry entry;
        entry.label = edit.label;
        entry.opened = opened;
        for (const Planned& p : plan) {
            entry.changes.push_back(p.change);
        }
        history_.push_back(entry);
        if (history_.size() > kMaxUndo) {
            history_.erase(history_.begin());
        }
        startChecks(edit, entry.changes);
        history_.back().run = wanted_.load();
        onApplied(*this, entry.changes);
        onChanged(*this);
        return true;
    }

    bool ClassEdits::undo(std::string& error)
    {
        if (history_.empty()) {
            error = "there is no class edit to undo";
            return false;
        }
        const Entry entry = history_.back();
        std::vector<NativeEditor*> editors;
        std::string changed;
        for (const FileChange& change : entry.changes) {
            bool opened = false;
            NativeEditor* editor = editorFor(change.path, opened);
            if (editor == nullptr || !unchangedSince(*editor, change)) {
                changed += (changed.empty() ? "" : ", ") + nameOf(change.path);
            }
            editors.push_back(editor);
        }
        if (!changed.empty()) {
            error = "\"" + entry.label + "\" was not undone: " + changed + " changed since";
            return false;
        }
        std::vector<FileChange> reversed;
        for (std::size_t i = 0; i < entry.changes.size(); ++i) {
            if (!restoreBefore(*editors[i], entry.changes[i])) {
                throw std::runtime_error("ClassEdits::undo: an editor that took the edit refused its undo");
            }
            reversed.push_back(FileChange{ entry.changes[i].path, entry.changes[i].after, entry.changes[i].before });
        }
        history_.pop_back();
        for (const std::wstring& path : entry.opened) {
            for (const FileChange& change : entry.changes) {
                if (change.path == path && diskHas(path, change.before)) {
                    onTabDone(*this, path);   // as it was when the edit opened it, and nobody saved it since
                }
            }
        }
        if (entry.run != 0 && entry.run == wanted_.load()) {
            wanted_ = 0;   // its checks' results no longer apply
            diagnostics_.clear();
            ++run_;
        }
        onApplied(*this, reversed);
        onChanged(*this);
        return true;
    }

    void ClassEdits::addCheck(const std::string& name, EditCheck check)
    {
        checks_[name] = std::move(check);
    }

    void ClassEdits::startChecks(const ClassEdit& edit, const std::vector<FileChange>& changes)
    {
        std::vector<EditCheck> run;
        for (const std::string& name : edit.checks) {
            auto it = checks_.find(name);
            if (it != checks_.end()) {
                run.push_back(it->second);
            }
        }
        // A new edit's diagnostics replace the last one's.
        if (!diagnostics_.empty()) {
            diagnostics_.clear();
            ++run_;
        }
        if (run.empty()) {
            wanted_ = 0;
            return;
        }
        EditCheckInput input;
        input.label = edit.label;
        input.subjects = edit.subjects;
        for (const FileChange& change : changes) {
            input.files.emplace_back(change.path, newui::wideToUtf8(change.after));
        }
        static std::atomic<std::uint64_t> nextRun{ 0 };
        const std::uint64_t id = ++nextRun;
        wanted_ = id;
        if (loop_ == nullptr) {
            std::vector<EditDiagnostic> found;
            for (const EditCheck& check : run) {
                std::vector<EditDiagnostic> more = check(input);
                found.insert(found.end(), more.begin(), more.end());
            }
            deliver(id, std::move(found));
            return;
        }
        joinChecks();
        newui::RunLoop* loop = loop_;
        worker_ = std::thread([this, loop, id, run, input]() {
            std::vector<EditDiagnostic> found;
            for (const EditCheck& check : run) {
                if (wanted_.load() != id) {
                    return;
                }
                std::vector<EditDiagnostic> more = check(input);
                found.insert(found.end(), more.begin(), more.end());
            }
            if (wanted_.load() == id) {
                loop->post(this, [this, id, found]() mutable { deliver(id, std::move(found)); });
            }
        });
    }

    void ClassEdits::deliver(std::uint64_t run, std::vector<EditDiagnostic> found)
    {
        if (run != wanted_.load()) {
            return;
        }
        diagnostics_ = std::move(found);
        ++run_;
        onChanged(*this);
    }

    void ClassEdits::joinChecks()
    {
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    void ClassEdits::beforeDestruction()
    {
        wanted_ = 0;
        joinChecks();
        if (loop_ != nullptr) {
            loop_->cancelPosts(this);
        }
        newui::Model::beforeDestruction();
    }
}
