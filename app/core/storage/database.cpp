#include "storage/database.h"

#include <sqlite3.h>

namespace {

[[noreturn]] void fail(sqlite3 *connection) {
    throw DatabaseError(connection ? sqlite3_errmsg(connection) : "Cannot operate on a closed database.");
}

// A prepared statement that finalizes itself.
struct Statement {
    Statement(sqlite3 *connection, const char *text, const char **rest = nullptr) {
        if (!connection || sqlite3_prepare_v2(connection, text, -1, &handle, rest) != SQLITE_OK)
            fail(connection);
    }
    ~Statement() { sqlite3_finalize(handle); }
    sqlite3_stmt *handle = nullptr;
};

std::vector<Row> rows_of(sqlite3 *connection, sqlite3_stmt *statement) {
    std::vector<Row> rows;
    int state;
    while ((state = sqlite3_step(statement)) == SQLITE_ROW) {
        Row &row = rows.emplace_back();
        const int count = sqlite3_column_count(statement);
        row.reserve(count);
        for (int column = 0; column < count; ++column) {
            switch (sqlite3_column_type(statement, column)) {
            case SQLITE_NULL:
                row.emplace_back();
                break;
            case SQLITE_INTEGER:
                row.emplace_back(static_cast<long long>(sqlite3_column_int64(statement, column)));
                break;
            case SQLITE_FLOAT:
                row.emplace_back(sqlite3_column_double(statement, column));
                break;
            default:
                row.emplace_back(Text(static_cast<const char *>(sqlite3_column_blob(statement, column)),
                                      static_cast<size_t>(sqlite3_column_bytes(statement, column))));
            }
        }
    }
    if (state != SQLITE_DONE)
        fail(connection);
    return rows;
}

}  // namespace

Database::Database(const Text &path) {
    if (sqlite3_open(path.c_str(), &connection) != SQLITE_OK) {
        const DatabaseError error(sqlite3_errmsg(connection));
        close();
        throw error;
    }
    sqlite3_busy_timeout(connection, 30000);
}

std::vector<Row> Database::run(const char *statement, const std::vector<Value> &parameters) {
    const Statement prepared(connection, statement);
    for (size_t index = 0; index < parameters.size(); ++index) {
        const int position = static_cast<int>(index) + 1;
        const Value &parameter = parameters[index];
        int bound;
        if (const long long *whole = std::get_if<long long>(&parameter))
            bound = sqlite3_bind_int64(prepared.handle, position, *whole);
        else if (const double *real = std::get_if<double>(&parameter))
            bound = sqlite3_bind_double(prepared.handle, position, *real);
        else if (const Text *text = std::get_if<Text>(&parameter))
            bound = sqlite3_bind_text(prepared.handle, position, text->data(), static_cast<int>(text->size()), SQLITE_TRANSIENT);
        else if (const Bytes *bytes = std::get_if<Bytes>(&parameter))
            bound = sqlite3_bind_blob(prepared.handle, position, bytes->data.data(), static_cast<int>(bytes->data.size()), SQLITE_TRANSIENT);
        else
            bound = sqlite3_bind_null(prepared.handle, position);
        if (bound != SQLITE_OK)
            fail(connection);
    }
    return rows_of(connection, prepared.handle);
}

void Database::script(const char *statements) {
    while (*statements) {
        const char *rest = nullptr;
        const Statement prepared(connection, statements, &rest);
        if (prepared.handle)  // null for the blank text after the last semicolon
            rows_of(connection, prepared.handle);
        statements = rest;
    }
}

long long Database::last_row_id() const {
    return connection ? sqlite3_last_insert_rowid(connection) : 0;
}

void Database::close() {
    sqlite3_close(connection);
    connection = nullptr;
}

Transaction::~Transaction() {
    if (!open)
        return;
    try {
        database.run("ROLLBACK");
    } catch (const DatabaseError &) {
        // Nothing was saved either way.
    }
}

void Transaction::commit() {
    database.run("COMMIT");
    open = false;
}
