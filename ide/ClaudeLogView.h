#pragma once

#include <claudepanel/message_log.h>

#include <newui/models.h>

#include <array>
#include <cstdint>
#include <vector>

namespace newui
{
    class Button;
    class Label;
    class SubView;
    class TableView;
    class TextControl;
    class TextField;
}

namespace codetools
{
    // The message log's rows: number, time, source, kind, summary. Rows are entry numbers, looked up when painted, so
    // an entry the log has since let go shows blank instead of dangling.
    class ClaudeLogTableModel : public newui::TableModel
    {
    public:
        static constexpr std::size_t kColumns = 5;
        static constexpr std::array<float, kColumns> kColumnWidths = {48.0f, 92.0f, 104.0f, 150.0f, 640.0f};

        explicit ClaudeLogTableModel(const claudepanel::MessageLog& log) : log_(log) {}
        void set(std::vector<std::uint64_t> numbers);
        const std::vector<std::uint64_t>& rows() const { return rows_; }
        const claudepanel::MessageLog::Entry* entry(std::size_t row) const;

        std::size_t rowCount() const override { return rows_.size(); }
        std::size_t columnCount() const override { return kColumns; }
        std::string columnTitle(std::size_t column) const override;
        std::any value(const std::any& key = std::any()) override;

    private:
        const claudepanel::MessageLog& log_;
        std::vector<std::uint64_t> rows_;
    };

    // The Claude Log panel's views (Resources/claudelog.newui): source toggles, a text filter, Clear, the table and the
    // selected entry's detail. Shows `log`; ClaudeController feeds it and calls refresh().
    class ClaudeLogView
    {
    public:
        // The source toggles, in MessageLog::Source order.
        static constexpr std::array<const char*, claudepanel::MessageLog::kSourceCount> kToggleNames = {
            "claudeLogShowToSidecar", "claudeLogShowFromSidecar", "claudeLogShowStream", "claudeLogShowSdk",
            "claudeLogShowStderr",    "claudeLogShowMcp",         "claudeLogShowHost"};

        // body: the loaded claudelog.newui fragment. Missing views are tolerated.
        ClaudeLogView(newui::SubView& body, claudepanel::MessageLog& log);

        // Re-reads the log. Follows the newest entry unless an older one is selected.
        void refresh();
        const claudepanel::MessageLog::Filter& filter() const { return filter_; }

    private:
        void showDetail();

        claudepanel::MessageLog& log_;
        claudepanel::MessageLog::Filter filter_;
        std::array<newui::Button*, claudepanel::MessageLog::kSourceCount> toggles_{};
        newui::TextField* filterField_ = nullptr;
        newui::Label* count_ = nullptr;
        newui::TableView* table_ = nullptr;
        newui::TextControl* detail_ = nullptr;
        ClaudeLogTableModel* model_ = nullptr;   // the table owns it
        std::uint64_t shownNumber_ = 0;          // the entry in the detail pane
        bool refreshing_ = false;
    };
}
