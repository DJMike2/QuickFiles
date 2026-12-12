// Reverse successful journal entries, retaining conflicts for a later retry.
#pragma once

#include "apply/journal.h"
#include "checks/checks.h"

struct UndoResult {
    size_t reversed_ok = 0, skipped = 0;
    std::vector<Text> errors;
};

class UndoEngine {
public:
    UndoEngine(const Text &root, Journal &journal, Progress progress = nullptr);
    UndoResult undo_batch(long long batch_id);

private:
    void reverse(const JournalOp &operation);
    void restore(const JournalOp &operation, const Text &kept);

    Text root;  // the selected folder, resolved
    Journal &journal;
    Progress progress;
    std::optional<FolderAuthorization> folders;  // none for a batch saved without folder records
};
