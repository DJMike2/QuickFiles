#include "apply/undo.h"

#include "apply/executor.h"
#include "filesystem/hash.h"
#include "organizer/duplicates.h"

namespace {
constexpr const char *LOG = "app.core.undo";
}

UndoEngine::UndoEngine(const Text &selected, Journal &journal, Progress progress)
    : root(resolve_safe(selected)), journal(journal), progress(std::move(progress)) {}

UndoResult UndoEngine::undo_batch(long long batch_id) {
    const std::optional<JournalBatch> batch = journal.get_batch_by_id(batch_id);
    if (!batch || batch->undone)
        throw Failure::value("No pending batch to undo");
    if (comparable(resolve_safe(batch->root)) != comparable(root))
        throw Failure::value("Journal root does not match the selected batch");
    folders.reset();
    if (!batch->authorization.members.empty())
        folders.emplace(root, folder_records(batch->authorization));
    std::vector<const JournalOp *> operations;  // newest first
    for (auto operation = batch->ops.rbegin(); operation != batch->ops.rend(); ++operation)
        if (operation->succeeded && !operation->undone)
            operations.push_back(&*operation);
    UndoResult result;
    for (size_t index = 0; index < operations.size(); ++index) {
        const JournalOp &operation = *operations[index];
        if (progress)
            progress(index + 1, operations.size(), operation.dst_abs);
        try {
            reverse(operation);
            journal.mark_op_undone(operation.id);
            ++result.reversed_ok;
        } catch (const Failure &failure) {
            if (failure.kind == Failure::Key)
                throw;
            log(Level::Warning, LOG, "Undo failed for " + operation.dst_abs + " -> " + operation.src_abs + ": " + failure.text());
            ++result.skipped;
            result.errors.push_back(failure.text());
        }
    }
    if (!result.skipped)
        journal.mark_batch_undone(batch_id);
    return result;
}

void UndoEngine::reverse(const JournalOp &operation) {
    const Text destination = checked_item(root, operation.dst_abs);
    if (folders)
        folders->check(destination, false);
    if (operation.op_type == "mkdir") {
        if (!operation.dst_existed_pre && exists(destination)) {
            if (folders)
                folders->check(joined(destination, "__check__"), false);
            remove_folder(destination);  // Never remove a directory that now contains files.
        }
        return;
    }
    if (operation.op_type == "trash") {
        restore(operation, destination);
        return;
    }
    if (operation.op_type != "move" && operation.op_type != "rename")
        throw Failure::value("Cannot undo unsupported operation: " + operation.op_type);
    const Text source = checked_item(root, operation.src_abs);
    if (folders) {
        if (!is_folder(parent_of(source)))
            throw Failure::value("Original folder no longer exists; file was preserved");
        folders->check(source, false);
    }
    if (!is_file(destination))
        throw Failure::io("File is no longer at " + destination);
    const Json snapshot = identity(info_of(destination));
    if (!operation.sha256.empty() && file_hash(destination) != operation.sha256)
        throw Failure::value("File changed since apply; undo preserved it at " + destination);
    if (identity(info_of(destination)) != snapshot)
        throw Failure::value("File changed while checking undo: " + destination);
    if (exists(source) || is_link(source))
        throw Failure::io("Original location is occupied: " + source);
    make_folders(parent_of(source));
    checked_item(root, operation.src_abs);
    checked_item(root, operation.dst_abs);
    if (identity(info_of(destination)) != snapshot)
        throw Failure::value("File changed before undo: " + destination);
    safe_move(destination, source);
    if (!operation.sha256.empty() && file_hash(source) != operation.sha256)
        throw Failure::io("Undo verification failed at " + source);
}

// A trashed duplicate had the same bytes as the item that stayed; it is copied back from it.
void UndoEngine::restore(const JournalOp &operation, const Text &kept) {
    const Text original = checked_item(root, operation.src_abs);
    if (folders)
        folders->check(original, false);
    if (exists(original) || is_link(original))
        throw Failure::io("Original location is occupied: " + original);
    if (!exists(kept) || content_hash(kept) != operation.sha256)
        throw Failure::value(name_of(kept) + " changed since apply; restore " + name_of(original) + " from the Trash instead");
    restore_copy(kept, original);
    if (content_hash(original) != operation.sha256)
        throw Failure::io("Undo verification failed at " + original);
}
