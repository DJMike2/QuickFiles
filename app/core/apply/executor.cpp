#include "apply/executor.h"

#include "filesystem/hash.h"
#include "organizer/duplicates.h"

#include <cerrno>

namespace {

constexpr const char *LOG = "app.core.executor";

// The path an action is shown by.
const Text &shown(const PlanAction &action) {
    return action.src_rel.empty() ? action.dst_rel : action.src_rel;
}

}  // namespace

void safe_move(const Text &source, const Text &destination) {
    if (exists(destination) || is_link(destination))
        throw Failure::io("Destination is occupied: " + destination);
    try {
        move_file(source, destination);
        return;
    } catch (const Failure &failure) {
        const int error = failure.error;
        if (failure.kind != Failure::Os || (error != EXDEV && error != EPERM && error != ENOSYS && error != EOPNOTSUPP))
            throw;
    }
    // The volume cannot move it: copy, compare, and only then remove the original.
    copy_file(source, destination);
    try {
        if (file_hash(source) != file_hash(destination))
            throw Failure::io("Copy verification failed; original was preserved");
        remove_file(source);
    } catch (...) {
        try {
            remove_file(destination);
        } catch (const Failure &) {
            // The error that stopped the move is the one to report.
        }
        throw;
    }
}

Executor::Executor(const Text &selected, Journal &journal, Progress progress, Cancelled cancelled, bool shortcuts_movable,
                   bool executables_movable)
    : validator(selected, shortcuts_movable, executables_movable), root(validator.root), journal(journal),
      progress(std::move(progress)), cancelled(std::move(cancelled)) {}

long long Executor::record(long long batch_id, const Text &kind, const Text &source, const Text &destination, const Text &sha256) {
    JournalOp op;
    op.batch_id = batch_id;
    op.op_order = order++;
    op.op_type = kind;
    op.src_abs = source;
    op.dst_abs = destination;
    op.src_existed = exists(source);
    op.dst_existed_pre = exists(destination);
    op.sha256 = sha256;
    return journal.record_op(op);
}

// The operation succeeded; the folders undo may rely on are saved with it when they changed.
void Executor::mark_success(long long op_id) {
    journal.mark_op_success(op_id, folders->journal_state());
    folders->journal_saved();
}

void Executor::ensure_parents(long long batch_id, const Text &destination) {
    std::vector<Text> missing;
    for (Text parent = parent_of(destination); parent != root && !exists(parent); parent = parent_of(parent))
        missing.push_back(parent);
    for (auto directory = missing.rbegin(); directory != missing.rend(); ++directory) {
        checked_item(root, *directory);
        folders->check(*directory);
        const long long op_id = record(batch_id, "mkdir", *directory, *directory);
        try {
            make_folder(*directory);
            folders->created(*directory);
            mark_success(op_id);
        } catch (const std::exception &error) {
            journal.mark_op_failed(op_id, describe(error));
            throw;
        }
    }
}

// Send a duplicate to the Trash once it is shown, now, to equal the item that stays.
// The journal keeps the content hash and the kept item, from which undo restores it.
long long Executor::trash(long long batch_id, const PlanAction &action) {
    const Text source = checked_path(root, relative(action.src_rel)), kept = checked_path(root, relative(action.dst_rel));
    const Text checksum = content_hash(source, cancelled, true);
    if (content_hash(kept, cancelled, true) != checksum)
        throw Failure::value("The two items are no longer identical; nothing was removed");
    if (identity(info_of(source)) != action.source_identity)
        throw Failure::value("Source changed while preparing to remove; scan again");
    if (stopped())
        throw Interrupted("Apply stopped before removing the duplicate");
    const long long op_id = record(batch_id, "trash", source, kept, checksum);
    try {
        folders->check(source);
        move_to_trash(source);
        folders->removed(source);
    } catch (const std::exception &error) {
        journal.mark_op_failed(op_id, describe(error));
        throw;
    }
    return op_id;
}

ExecutionResult Executor::apply(const OrganizationPlan &plan) {
    ExecutionResult result;
    if (plan.actions.empty())
        return result;
    if (stopped()) {
        result.skipped = plan.actions.size();
        return result;
    }
    // Check the complete approved map before creating a batch or any directory.
    folders.emplace(root, plan.authorization);
    const ValidationReport report = validator.validate_plan(plan, &*folders);
    if (!report.rejected_actions.empty()) {
        result.failed = report.rejected_actions.size();
        result.skipped = plan.actions.size() - result.failed;
        Text reasons;
        for (const auto &[action, reason] : report.rejected_actions) {
            result.errors.push_back(shown(action) + ": " + reason);
            reasons += (reasons.empty() ? "" : "; ") + result.errors.back();
        }
        log(Level::Warning, LOG, "Apply preflight failed for " + root + ": " + reasons);
        return result;
    }
    const std::vector<PlanAction> &actions = report.valid_actions;
    const long long batch_id = journal.begin_batch(root, actions.size(), folders->journal_state());
    folders->journal_saved();
    result.batch_id = batch_id;
    folders->begin_moves();
    for (size_t index = 0; index < actions.size(); ++index) {
        if (stopped()) {
            result.skipped += actions.size() - index;
            break;
        }
        PlanAction action = actions[index];
        if (progress)
            progress(index + 1, actions.size(), shown(action));
        std::optional<long long> op_id;
        bool moved = false;
        try {
            // Revalidate edits and changes since preview.
            OrganizationPlan single;
            single.root = root;
            single.actions = {action};
            const ValidationReport recheck = validator.validate_plan(single, &*folders, false);
            if (!recheck.rejected_actions.empty())
                throw Failure::value(recheck.rejected_actions[0].second);
            action = recheck.valid_actions[0];
            if (action.type == "trash") {
                op_id = trash(batch_id, action);
                mark_success(*op_id);
                ++result.succeeded;
                continue;
            }
            const bool folder = action.type == "mkdir";
            const Text destination = checked_path(root, relative(action.dst_rel));
            const Text source = folder ? destination : checked_path(root, relative(action.src_rel));
            Text checksum;
            if (!folder) {
                checksum = file_hash(source, cancelled);
                if (identity(info_of(source)) != action.source_identity)
                    throw Failure::value("Source changed while preparing to move; scan again");
            }
            if (stopped())
                throw Interrupted("Apply stopped before moving the file");
            ensure_parents(batch_id, destination);
            op_id = record(batch_id, action.type, source, destination, checksum);
            if (folder) {
                folders->check(destination);
                make_folder(destination);
                folders->created(destination);
            } else {
                // Check again after parent creation/journaling, immediately before mutation.
                if (identity(info_of(source)) != action.source_identity)
                    throw Failure::value("Source changed before moving; scan again");
                std::unordered_set<Text> checked;
                folders->check(source, true, &checked);
                folders->check(destination, true, &checked);
                safe_move(source, destination);
            }
            moved = true;
            // Once a move starts, finish verifying that file even if cancellation arrives.
            // This keeps the journal truthful and leaves cancellation at a file boundary.
            if (folder) {
                if (!is_folder(destination))
                    throw Failure::io("Created folder could not be verified");
            } else if (exists(source) || !is_file(destination) || is_link(destination) || file_hash(destination) != checksum) {
                throw Failure::io("Destination verification failed; consult the journal before retrying");
            }
            if (!folder)
                folders->moved(source, destination);
            mark_success(*op_id);
            ++result.succeeded;
        } catch (const Interrupted &) {
            result.skipped += actions.size() - index;
            break;
        } catch (const std::exception &error) {
            const Text message = describe(error);
            log(Level::Error, LOG, "Apply failed for " + action.src_rel + " -> " + action.dst_rel + ": " + message);
            if (op_id && moved) {
                journal.mark_op_verification_failed(*op_id, message, folders->journal_state());
                folders->journal_saved();
            } else if (op_id) {
                journal.mark_op_failed(*op_id, message);
            }
            ++result.failed;
            result.errors.push_back(shown(action) + ": " + message);
            if (moved) {
                result.skipped += actions.size() - index - 1;
                break;
            }
        }
    }
    return result;
}
