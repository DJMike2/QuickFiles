// The operation journal in SQLite. Every change apply makes is written here before it is made, so
// undo and recovery can rely on it.
#pragma once

#include "json.h"
#include "storage/database.h"

#include <mutex>

struct JournalOp {
    long long batch_id = 0, op_order = 0;
    Text op_type, src_abs, dst_abs;
    bool src_existed = true, dst_existed_pre = false, succeeded = false;
    Text error_msg;
    long long id = 0;
    bool undone = false;
    Text sha256;
};

struct JournalBatch {
    long long id = 0;
    Text batch_uuid, root;
    double applied_at = 0;  // seconds since 1970
    long long action_count = 0;
    bool undone = false;
    std::vector<JournalOp> ops;
    Json authorization;  // what undo needs of the folders: {key: {"identity": ...}}
};

// One connection, shared by every thread.
class Journal {
public:
    explicit Journal(Text path);
    // Nothing stays open between operations; the next call opens the file again.
    void close();

    long long begin_batch(const Text &root, size_t action_count, const Json &authorization);
    // Saved before the file system is changed, not at the end of a batch.
    long long record_op(const JournalOp &op);
    // authorization: the folders as they are now when they changed; null keeps what is saved.
    void mark_op_success(long long op_id, const Json &authorization);
    void mark_op_failed(long long op_id, const Text &message);
    // The move happened and must remain visible to undo and recovery.
    void mark_op_verification_failed(long long op_id, const Text &message, const Json &authorization);
    void mark_op_undone(long long op_id);
    void mark_batch_undone(long long batch_id);
    // Only the fields needed for the Undo button and confirmation dialog.
    std::optional<std::pair<long long, Text>> undo_target(double since);
    // The newest batch that is not undone.
    std::optional<JournalBatch> get_latest_batch();
    std::optional<JournalBatch> get_batch_by_id(long long batch_id);

private:
    // Each of these is called with the lock held.
    Database &connection();
    std::optional<JournalBatch> read_batch(long long batch_id);

    long long write(const char *statement, const std::vector<Value> &parameters);
    void finish_op(long long op_id, const Text &error, const Json &authorization);

    Text path;
    std::mutex lock;
    std::optional<Database> database;
};
