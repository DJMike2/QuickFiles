// SQLite, as the journal and the caches use it.
#pragma once

#include "core.h"

#include <variant>

struct sqlite3;

// Bind these bytes as a SQLite BLOB, preserving embedded nulls.
struct Bytes {
    Text data;
};

// Result rows return both TEXT and BLOB as Text. Bytes only distinguishes bound parameters.
using Value = std::variant<std::monostate, long long, double, Text, Bytes>;
using Row = std::vector<Value>;

// What SQLite reports; sqlite3.Error to Python code.
struct DatabaseError : std::exception {
    Text message;
    explicit DatabaseError(Text message) : message(std::move(message)) {}
    const char *what() const noexcept override { return message.c_str(); }
};

// One connection; it closes itself.
class Database {
public:
    // Waits up to 30 seconds for a database another connection is writing.
    explicit Database(const Text &path);
    ~Database() { close(); }
    Database(const Database &) = delete;
    Database &operator=(const Database &) = delete;

    // The rows of one statement; each ? in it takes the next parameter.
    std::vector<Row> run(const char *statement, const std::vector<Value> &parameters = {});
    // Statements without parameters, separated by semicolons.
    void script(const char *statements);
    long long last_row_id() const;
    void close();

private:
    sqlite3 *connection = nullptr;
};

// Several statements that are saved together or not at all.
class Transaction {
public:
    explicit Transaction(Database &database) : database(database) { database.run("BEGIN"); }
    ~Transaction();
    void commit();

private:
    Database &database;
    bool open = true;
};
