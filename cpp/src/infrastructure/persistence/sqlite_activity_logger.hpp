#pragma once

#include "../../application/activity_logger.hpp"
#include "sqlite_database.hpp"

#include <algorithm>
#include <ctime>
#include <stdexcept>

namespace tf::infrastructure::persistence
{

class SqliteActivityLogger final : public tf::application::ActivityLogger
{
public:
    explicit SqliteActivityLogger(SqliteDatabase& database) : database_(database) {}

    void log(const std::string& user_id, const std::string& action,
             const std::string& detail = "", const std::string& ip = "") override
    {
        Statement statement(database_.handle(),
            "INSERT INTO activity_log (user_id, action, detail, ip_address, created_at) "
            "VALUES (?, ?, ?, ?, unixepoch())");
        bind_text(statement, 1, user_id);
        bind_text(statement, 2, action);
        bind_text(statement, 3, detail);
        bind_text(statement, 4, ip);
        if (sqlite3_step(statement) != SQLITE_DONE)
            throw std::runtime_error(sqlite3_errmsg(database_.handle()));
    }

    std::vector<tf::application::ActivityEntry> list(
        const tf::application::ActivityFilter& filter) override
    {
        Statement statement(database_.handle(),
            "SELECT id, user_id, action, detail, ip_address, created_at "
            "FROM activity_log WHERE (?1 = '' OR user_id = ?1) "
            "AND (?2 = '' OR action = ?2) "
            "AND (?3 = 0 OR created_at >= ?3) "
            "AND (?4 = 0 OR created_at <= ?4) "
            "ORDER BY created_at DESC, id DESC LIMIT ?5 OFFSET ?6");
        bind_text(statement, 1, filter.user_id);
        bind_text(statement, 2, filter.action);
        sqlite3_bind_int64(statement, 3, filter.start);
        sqlite3_bind_int64(statement, 4, filter.end);
        const int limit = std::clamp(filter.limit, 1, 200);
        const int page = std::max(1, filter.page);
        sqlite3_bind_int(statement, 5, limit);
        sqlite3_bind_int64(statement, 6, static_cast<sqlite3_int64>(page - 1) * limit);
        std::vector<tf::application::ActivityEntry> entries;
        while (sqlite3_step(statement) == SQLITE_ROW)
        {
            tf::application::ActivityEntry entry;
            entry.id = sqlite3_column_int64(statement, 0);
            entry.user_id = text(statement, 1);
            entry.action = text(statement, 2);
            entry.detail = text(statement, 3);
            entry.ip_address = text(statement, 4);
            entry.created_at = sqlite3_column_int64(statement, 5);
            entries.push_back(std::move(entry));
        }
        return entries;
    }

    int prune(int retention_days) override
    {
        if (retention_days <= 0)
            throw std::invalid_argument("retention_days must be positive");
        Statement statement(database_.handle(),
            "DELETE FROM activity_log WHERE created_at < unixepoch() - ?1 * 86400");
        sqlite3_bind_int(statement, 1, retention_days);
        if (sqlite3_step(statement) != SQLITE_DONE)
            throw std::runtime_error(sqlite3_errmsg(database_.handle()));
        return sqlite3_changes(database_.handle());
    }

private:
    class Statement
    {
    public:
        Statement(sqlite3* database, const char* sql)
        {
            if (sqlite3_prepare_v2(database, sql, -1, &statement_, nullptr) != SQLITE_OK)
                throw std::runtime_error(sqlite3_errmsg(database));
        }
        ~Statement() { sqlite3_finalize(statement_); }
        operator sqlite3_stmt*() const { return statement_; }
    private:
        sqlite3_stmt* statement_{};
    };

    static void bind_text(sqlite3_stmt* statement, int index, const std::string& value)
    {
        sqlite3_bind_text(statement, index, value.c_str(), -1, SQLITE_TRANSIENT);
    }

    static std::string text(sqlite3_stmt* statement, int index)
    {
        const auto* value = sqlite3_column_text(statement, index);
        return value ? reinterpret_cast<const char*>(value) : "";
    }

    SqliteDatabase& database_;
};

} // namespace tf::infrastructure::persistence