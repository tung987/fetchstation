#pragma once

#include "sqlite_database.hpp"
#include <sqlite3.h>
#include <filesystem>
#include <chrono>
#include <stdexcept>
#include <set>
#include <string>

namespace tf::infrastructure::persistence
{
class SqliteMaintenance
{
public:
    explicit SqliteMaintenance(SqliteDatabase& database) : db_(database.handle())
    {
        execute("CREATE TABLE IF NOT EXISTS maintenance_lock (id INTEGER PRIMARY KEY CHECK(id=1), locked INTEGER NOT NULL DEFAULT 0)");
        execute("INSERT OR IGNORE INTO maintenance_lock(id,locked) VALUES(1,0)");
    }

    void vacuum() { execute("VACUUM"); }

    void reset_stats()
    {
        execute("DELETE FROM transfer_stats_history");
    }

    void set_locked(bool locked)
    {
        execute(locked ? "UPDATE maintenance_lock SET locked=1 WHERE id=1"
                       : "UPDATE maintenance_lock SET locked=0 WHERE id=1");
    }

    bool locked() const
    {
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT locked FROM maintenance_lock WHERE id=1", -1,
                               &statement, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(db_));
        const int result = sqlite3_step(statement);
        const bool value = result == SQLITE_ROW && sqlite3_column_int(statement, 0) != 0;
        sqlite3_finalize(statement);
        if (result != SQLITE_ROW) throw std::runtime_error("Maintenance lock unavailable");
        return value;
    }

    // Remove uploads older than a day that no transfer refers to.
    std::size_t cleanup_uploads(const std::filesystem::path& directory)
    {
        std::set<std::string> in_use;
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT source FROM transfers", -1, &statement, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(db_));
        while (sqlite3_step(statement) == SQLITE_ROW)
            in_use.insert(reinterpret_cast<const char*>(sqlite3_column_text(statement, 0)));
        sqlite3_finalize(statement);
        return cleanup(directory, in_use);
    }

    static std::size_t cleanup(const std::filesystem::path& directory, const std::set<std::string>& in_use = {})
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::directory_iterator iterator(directory, ec);
        if (ec) throw fs::filesystem_error("Cannot open upload directory", directory, ec);
        std::size_t removed = 0;
        const auto cutoff = fs::file_time_type::clock::now() - std::chrono::hours(24);
        for (const auto& entry : iterator)
        {
            const auto status = entry.symlink_status(ec);
            if (ec) throw fs::filesystem_error("Cannot inspect upload", entry.path(), ec);
            if (!fs::is_regular_file(status)) continue;
            const auto modified = entry.last_write_time(ec);
            if (ec) throw fs::filesystem_error("Cannot read upload mtime", entry.path(), ec);
            if (modified < cutoff && !in_use.contains(entry.path().string()))
            {
                if (!fs::remove(entry.path(), ec) || ec)
                    throw fs::filesystem_error("Cannot remove upload", entry.path(), ec);
                ++removed;
            }
        }
        return removed;
    }

private:
    void execute(const char* sql)
    {
        char* error = nullptr;
        if (sqlite3_exec(db_, sql, nullptr, nullptr, &error) != SQLITE_OK)
        {
            const std::string message = error ? error : "SQLite maintenance failed";
            sqlite3_free(error);
            throw std::runtime_error(message);
        }
    }
    sqlite3* db_;
};
}
