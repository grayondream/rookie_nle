#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "command/edit_command.h"
#include "error/result.h"
#include "persist/timeline_store.h"

namespace rookie::nle {

class EditSession {
public:
    using PublishCallback = std::function<void(std::shared_ptr<const Timeline>)>;

    explicit EditSession(Timeline timeline = {}, std::shared_ptr<TimelineStore> store = {});

    base::Status apply(const PrimitiveEditCommand& command, std::string label = {});
    void begin_transaction(const std::string& label = {});
    base::Status commit_transaction();
    void rollback_transaction();

    base::Status undo();
    base::Status redo();

    [[nodiscard]] TimelineVersion version() const noexcept {
        return version_;
    }

    [[nodiscard]] bool in_transaction() const noexcept {
        return transaction_depth_ > 0;
    }

    [[nodiscard]] bool dirty() const noexcept {
        return dirty_;
    }

    [[nodiscard]] bool can_undo() const noexcept {
        return !undo_stack_.empty();
    }

    [[nodiscard]] bool can_redo() const noexcept {
        return !redo_stack_.empty();
    }

    [[nodiscard]] std::size_t undo_stack_depth() const noexcept {
        return undo_stack_.size();
    }

    [[nodiscard]] std::size_t redo_stack_depth() const noexcept {
        return redo_stack_.size();
    }

    [[nodiscard]] std::string undo_label() const {
        return undo_stack_.empty() ? std::string{} : undo_stack_.back().label;
    }

    [[nodiscard]] std::string redo_label() const {
        return redo_stack_.empty() ? std::string{} : redo_stack_.back().label;
    }

    [[nodiscard]] const Timeline& timeline() const noexcept {
        return timeline_;
    }

    [[nodiscard]] std::shared_ptr<const Timeline> snapshot() const noexcept {
        return snapshot_;
    }

    void set_persistence(std::shared_ptr<TimelineStore> store);
    void set_publish_callback(PublishCallback callback);

private:
    struct HistoryEntry {
        std::string label{};
        std::vector<PrimitiveEditCommand> forward{};
        std::vector<PrimitiveEditCommand> inverse{};
    };

    base::Result<std::vector<PrimitiveEditCommand>> normalize(const Timeline& timeline,
                                                     const PrimitiveEditCommand& command) const;
    base::Result<PrimitiveEditCommand> execute_primitive(Timeline& timeline,
                                                const PrimitiveEditCommand& command) const;
    base::Result<std::vector<PrimitiveEditCommand>> execute_sequence(
        Timeline& timeline, const std::vector<PrimitiveEditCommand>& commands) const;
    base::Status commit_and_publish();
    base::Status persist(const Timeline& timeline);
    void publish();

    Timeline timeline_{};
    TimelineVersion version_{0};
    std::shared_ptr<const Timeline> snapshot_{};
    std::shared_ptr<TimelineStore> store_{};
    PublishCallback publish_callback_{};

    std::vector<HistoryEntry> undo_stack_{};
    std::vector<HistoryEntry> redo_stack_{};

    int transaction_depth_{0};
    bool dirty_{false};
    std::string transaction_label_{};
    Timeline transaction_start_{};
    HistoryEntry transaction_entry_{};
};

}  // namespace rookie::nle
