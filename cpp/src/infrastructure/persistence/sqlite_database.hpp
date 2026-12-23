#pragma once

#include <sqlite3.h>

#include <stdexcept>
#include <string>

namespace tf::infrastructure::persistence
{

class SqliteDatabase
{
public:
    explicit SqliteDatabase(const std::string& path)
    {
        if (sqlite3_open_v2(path.c_str(), &db_,
                            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK)
        {
            const std::string reason = db_ ? sqlite3_errmsg(db_) : "out of memory";
            sqlite3_close(db_);
            db_ = nullptr;
            throw std::runtime_error("Failed to open SQLite database " + path + ": " + reason);
        }
        // Wait for another process, such as a backup, rather than failing.
        sqlite3_busy_timeout(db_, 5000);
    }

    SqliteDatabase(const SqliteDatabase&) = delete;
    SqliteDatabase& operator=(const SqliteDatabase&) = delete;

    ~SqliteDatabase()
    {
        if (db_ != nullptr)
        {
            sqlite3_close(db_);
        }
    }

    sqlite3* handle() const
    {
        return db_;
    }

private:
    sqlite3* db_{nullptr};
};

// Holds the connection's own (recursive) mutex. One connection is shared by all
// threads, so anything made of several statements must hold this, or another
// thread's statements would run inside it.
class DatabaseLock
{
public:
    explicit DatabaseLock(SqliteDatabase& database) : DatabaseLock(database.handle()) {}
    explicit DatabaseLock(sqlite3* handle) : mutex_(sqlite3_db_mutex(handle)) { sqlite3_mutex_enter(mutex_); }
    ~DatabaseLock() { sqlite3_mutex_leave(mutex_); }
    DatabaseLock(const DatabaseLock&) = delete;
    DatabaseLock& operator=(const DatabaseLock&) = delete;

private:
    sqlite3_mutex* mutex_;
};

} // namespace tf::infrastructure::persistence