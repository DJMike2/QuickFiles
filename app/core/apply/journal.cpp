#include "apply/journal.h"

#include "filesystem/files.h"

#include <QUuid>

#include <chrono>

namespace {

// A column's value; 0 or "" where the row has none.
long long integer(const Value &value) {
    const long long *held = std::get_if<long long>(&value);
    return held ? *held : 0;
}

double real(const Value &value) {
    const double *held = std::get_if<double>(&value);
    return held ? *held : static_cast<double>(integer(value));
}

Text text(const Value &value) {
    const Text *held = std::get_if<Text>(&value);
    return held ? *held : "";
}

bool has_column(const std::vector<Row> &columns, const Text &name) {
    for (const Row &column : columns)
        if (text(column[1]) == name)
            return true;
    return false;
}

}  // namespace

Journal::Journal(Text file) : path(std::move(file)) {
    make_folders(parent_of(path));
    const std::lock_guard<std::mutex> guard(lock);
    Database &database = connection();
    database.script(R"(
        CREATE TABLE IF NOT EXISTS journal_batch (
            id INTEGER PRIMARY KEY, batch_uuid TEXT NOT NULL UNIQUE,
            root TEXT NOT NULL, applied_at REAL NOT NULL,
            action_count INTEGER DEFAULT 0, undone INTEGER DEFAULT 0,
            authorization TEXT NOT NULL DEFAULT '{}'
        );
        CREATE TABLE IF NOT EXISTS journal_op (
            id INTEGER PRIMARY KEY,
            batch_id INTEGER NOT NULL REFERENCES journal_batch(id),
            op_order INTEGER NOT NULL, op_type TEXT NOT NULL,
            src_abs TEXT NOT NULL, dst_abs TEXT NOT NULL,
            src_existed INTEGER DEFAULT 1, dst_existed_pre INTEGER DEFAULT 0,
            succeeded INTEGER DEFAULT 0, error_msg TEXT DEFAULT '',
            undone INTEGER DEFAULT 0, sha256 TEXT DEFAULT ''
        );
    )");
    // Older journals lacked the per-operation undo flag, the checksum and the folders.
    const auto operations = database.run("PRAGMA table_info(journal_op)");
    if (!has_column(operations, "undone"))
        database.run("ALTER TABLE journal_op ADD COLUMN undone INTEGER DEFAULT 0");
    if (!has_column(operations, "sha256"))
        database.run("ALTER TABLE journal_op ADD COLUMN sha256 TEXT DEFAULT ''");
    if (!has_column(database.run("PRAGMA table_info(journal_batch)"), "authorization"))
        database.run("ALTER TABLE journal_batch ADD COLUMN authorization TEXT NOT NULL DEFAULT '{}'");
}

Database &Journal::connection() {
    if (!database) {
        database.emplace(path);
        try {
            // Reuse a small WAL during a run of durable, single-operation commits.
            database->script("PRAGMA journal_mode=WAL; PRAGMA foreign_keys=ON; PRAGMA wal_autocheckpoint=32");
        } catch (...) {
            database.reset();
            throw;
        }
    }
    return *database;
}

void Journal::close() {
    const std::lock_guard<std::mutex> guard(lock);
    database.reset();
}

long long Journal::write(const char *statement, const std::vector<Value> &parameters) {
    const std::lock_guard<std::mutex> guard(lock);
    Database &database = connection();
    database.run(statement, parameters);
    return database.last_row_id();
}

long long Journal::begin_batch(const Text &root, size_t action_count, const Json &authorization) {
    const double now = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
    return write("INSERT INTO journal_batch(batch_uuid,root,applied_at,action_count,authorization) VALUES(?,?,?,?,?)",
                 {QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString(), root, now,
                  static_cast<long long>(action_count), authorization.null() ? "{}" : authorization.dump()});
}

long long Journal::record_op(const JournalOp &op) {
    return write("INSERT INTO journal_op(batch_id,op_order,op_type,src_abs,dst_abs,src_existed,dst_existed_pre,error_msg,sha256)"
                 " VALUES(?,?,?,?,?,?,?,?,?)",
                 {op.batch_id, op.op_order, op.op_type, op.src_abs, op.dst_abs, static_cast<long long>(op.src_existed),
                  static_cast<long long>(op.dst_existed_pre), "pending", op.sha256});
}

// The operation is done, with an error when it could not be verified; the folders are saved with it.
void Journal::finish_op(long long op_id, const Text &error, const Json &authorization) {
    const std::lock_guard<std::mutex> guard(lock);
    Database &database = connection();
    const auto finish = [&] { database.run("UPDATE journal_op SET succeeded=1,error_msg=? WHERE id=?", {error, op_id}); };
    if (authorization.null()) {
        finish();
        return;
    }
    Transaction transaction(database);
    finish();
    database.run("UPDATE journal_batch SET authorization=? WHERE id=(SELECT batch_id FROM journal_op WHERE id=?)",
                 {authorization.dump(), op_id});
    transaction.commit();
}

void Journal::mark_op_success(long long op_id, const Json &authorization) {
    finish_op(op_id, "", authorization);
}

void Journal::mark_op_failed(long long op_id, const Text &message) {
    write("UPDATE journal_op SET succeeded=0,error_msg=? WHERE id=?", {message, op_id});
}

void Journal::mark_op_verification_failed(long long op_id, const Text &message, const Json &authorization) {
    finish_op(op_id, message, authorization);
}

void Journal::mark_op_undone(long long op_id) {
    write("UPDATE journal_op SET undone=1 WHERE id=?", {op_id});
}

void Journal::mark_batch_undone(long long batch_id) {
    write("UPDATE journal_batch SET undone=1 WHERE id=?", {batch_id});
}

std::optional<std::pair<long long, Text>> Journal::undo_target(double since) {
    const std::lock_guard<std::mutex> guard(lock);
    // Only the newest pending batch qualifies. Its operations are normally at the end of the journal,
    // so look backwards for its first remaining success without scanning every older batch.
    const auto rows = connection().run(
        "SELECT id,root FROM journal_batch AS b WHERE id=(SELECT max(id) FROM journal_batch WHERE undone=0) "
        "AND applied_at>=? AND (SELECT 1 FROM journal_op WHERE batch_id=b.id AND succeeded=1 AND undone=0 "
        "ORDER BY id DESC LIMIT 1)",
        {since});
    if (rows.empty())
        return std::nullopt;
    return std::make_pair(integer(rows.front()[0]), text(rows.front()[1]));
}

std::optional<JournalBatch> Journal::get_latest_batch() {
    const std::lock_guard<std::mutex> guard(lock);
    const std::vector<Row> newest = connection().run("SELECT id FROM journal_batch WHERE undone=0 ORDER BY id DESC LIMIT 1");
    if (newest.empty())
        return std::nullopt;
    return read_batch(integer(newest[0][0]));
}

std::optional<JournalBatch> Journal::get_batch_by_id(long long batch_id) {
    const std::lock_guard<std::mutex> guard(lock);
    return read_batch(batch_id);
}

std::optional<JournalBatch> Journal::read_batch(long long batch_id) {
    Database &database = connection();
    const std::vector<Row> found = database.run(
        "SELECT id,batch_uuid,root,applied_at,action_count,undone,authorization FROM journal_batch WHERE id=?", {batch_id});
    if (found.empty())
        return std::nullopt;
    const Row &row = found[0];
    JournalBatch batch;
    batch.id = integer(row[0]);
    batch.batch_uuid = text(row[1]);
    batch.root = text(row[2]);
    batch.applied_at = real(row[3]);
    batch.action_count = integer(row[4]);
    batch.undone = integer(row[5]) != 0;
    batch.authorization = Json::parse(text(row[6]));
    const std::vector<Row> records = database.run(
        "SELECT id,batch_id,op_order,op_type,src_abs,dst_abs,src_existed,dst_existed_pre,succeeded,error_msg,undone,sha256"
        " FROM journal_op WHERE batch_id=? ORDER BY op_order,id", {batch_id});
    for (const Row &record : records) {
        JournalOp &op = batch.ops.emplace_back();
        op.id = integer(record[0]);
        op.batch_id = integer(record[1]);
        op.op_order = integer(record[2]);
        op.op_type = text(record[3]);
        op.src_abs = text(record[4]);
        op.dst_abs = text(record[5]);
        op.src_existed = integer(record[6]) != 0;
        op.dst_existed_pre = integer(record[7]) != 0;
        op.succeeded = integer(record[8]) != 0;
        op.error_msg = text(record[9]);
        op.undone = integer(record[10]) != 0;
        op.sha256 = text(record[11]);
    }
    return batch;
}
