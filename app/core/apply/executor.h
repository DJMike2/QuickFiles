// Apply the approved map with source snapshots, checksums and a persistent undo journal.
#pragma once

#include "apply/journal.h"
#include "checks/checks.h"

struct ExecutionResult {
    size_t succeeded = 0, failed = 0, skipped = 0;
    std::vector<Text> errors;
    std::optional<long long> batch_id;  // none when nothing was started
};

// Move without replacing an existing file, including across volumes.
void safe_move(const Text &source, const Text &destination);

class Executor {
public:
    Executor(const Text &root, Journal &journal, Progress progress = nullptr, Cancelled cancelled = nullptr,
             bool shortcuts_movable = false, bool executables_movable = false);
    ExecutionResult apply(const OrganizationPlan &plan);

private:
    bool stopped() const { return cancelled && cancelled(); }
    long long record(long long batch_id, const Text &kind, const Text &source, const Text &destination, const Text &sha256 = "");
    void mark_success(long long op_id);
    void ensure_parents(long long batch_id, const Text &destination);
    long long trash(long long batch_id, const PlanAction &action);

    Validator validator;
    Text root;  // the selected folder, resolved
    Journal &journal;
    Progress progress;
    Cancelled cancelled;
    long long order = 0;
    std::optional<FolderAuthorization> folders;
};
