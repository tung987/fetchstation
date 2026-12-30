#pragma once

#include "sqlite_database.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <sqlite3.h>
#include <stdexcept>
#include <string>

namespace tf::infrastructure::persistence
{

// Remembers which user downloaded which file or folder, so that it still counts
// after its transfer is removed from the list. What no longer exists does not.
class SqliteStorageLedger
{
public:
    // Looking at every file takes time on a network share, so `stored` may
    // answer with a result of up to this age.
    explicit SqliteStorageLedger(SqliteDatabase& database, std::chrono::seconds age = std::chrono::seconds(0))
        : database_(database), age_(age) {}

    void record(const std::string& user_id, const std::string& path, std::int64_t bytes)
    {
        if (user_id.empty() || path.empty()) return;
        std::error_code error;
        if (std::filesystem::is_regular_file(path, error)) bytes = static_cast<std::int64_t>(std::filesystem::file_size(path, error));
        if (error || bytes <= 0) return;
        auto* statement = prepare("INSERT OR REPLACE INTO storage_files(path, user_id, bytes) VALUES(?, ?, ?)");
        sqlite3_bind_text(statement, 1, path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 2, user_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(statement, 3, bytes);
        const int result = sqlite3_step(statement);
        sqlite3_finalize(statement);
        {
            std::lock_guard lock(mutex_);
            known_.clear();  // The path may have belonged to another user
        }
        if (result != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(database_.handle()));
    }

    // A file or folder was moved or renamed, and still belongs to the same user.
    void moved(const std::string& source, const std::string& target)
    {
        auto* statement = prepare("UPDATE OR REPLACE storage_files SET path = ?2 || substr(path, length(?1) + 1) "
                                  "WHERE path = ?1 OR substr(path, 1, length(?1) + 1) = ?1 || '/'");
        sqlite3_bind_text(statement, 1, source.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 2, target.c_str(), -1, SQLITE_TRANSIENT);
        const int result = sqlite3_step(statement);
        sqlite3_finalize(statement);
        {
            std::lock_guard lock(mutex_);
            known_.clear();
        }
        if (result != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(database_.handle()));
    }

    // Entries of missing files are kept: a network share may only be away.
    std::int64_t stored(const std::string& user_id) const
    {
        std::lock_guard lock(mutex_);
        const auto now = std::chrono::steady_clock::now();
        if (const auto known = known_.find(user_id); known != known_.end() && now - known->second.at < age_)
            return known->second.bytes;
        auto* statement = prepare("SELECT path, bytes FROM storage_files WHERE user_id = ?");
        sqlite3_bind_text(statement, 1, user_id.c_str(), -1, SQLITE_TRANSIENT);
        std::int64_t total = 0;
        while (sqlite3_step(statement) == SQLITE_ROW)
        {
            std::error_code error;
            if (std::filesystem::exists(reinterpret_cast<const char*>(sqlite3_column_text(statement, 0)), error))
                total += sqlite3_column_int64(statement, 1);
        }
        sqlite3_finalize(statement);
        known_[user_id] = {total, now};
        return total;
    }

private:
    sqlite3_stmt* prepare(const char* sql) const
    {
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(database_.handle()));
        return statement;
    }

    struct Known { std::int64_t bytes; std::chrono::steady_clock::time_point at; };

    SqliteDatabase& database_;
    const std::chrono::seconds age_;
    mutable std::mutex mutex_;
    mutable std::map<std::string, Known> known_;
};

} // namespace tf::infrastructure::persistence
