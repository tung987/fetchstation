#pragma once

#include "../../application/stats_repository.hpp"
#include "sqlite_database.hpp"
#include <sqlite3.h>
#include <stdexcept>
#include <string>

namespace tf::infrastructure::persistence
{

class SqliteStatsRepository final : public tf::application::StatsRepository
{
public:
    explicit SqliteStatsRepository(SqliteDatabase& database) : db_(database.handle()) {}

    void record_snapshot(const std::string& transfer_id, const std::string& user_id,
                         int64_t timestamp, const tf::domain::TransferStats& stats) override
    {
        Statement stmt(db_, "INSERT INTO transfer_stats_history "
            "(transfer_id,user_id,snapshot_at,downloaded_bytes,uploaded_bytes,"
            "download_rate,upload_rate,num_seeds,num_peers) VALUES (?,?,?,?,?,?,?,?,?)");
        sqlite3_bind_text(stmt, 1, transfer_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, user_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 3, timestamp);
        sqlite3_bind_int64(stmt, 4, stats.downloaded_bytes);
        sqlite3_bind_int64(stmt, 5, stats.uploaded_bytes);
        sqlite3_bind_double(stmt, 6, stats.download_rate);
        sqlite3_bind_double(stmt, 7, stats.upload_rate);
        sqlite3_bind_int(stmt, 8, stats.num_seeds);
        sqlite3_bind_int(stmt, 9, stats.num_peers);
        execute(stmt);
    }

    void prune_before(int64_t timestamp) override
    {
        Statement stmt(db_, "DELETE FROM transfer_stats_history WHERE snapshot_at < ?");
        sqlite3_bind_int64(stmt, 1, timestamp);
        execute(stmt);
    }

    void reset_user(const std::string& user_id) override
    {
        Statement stmt(db_, "DELETE FROM transfer_stats_history WHERE user_id = ?");
        bind(stmt, 1, user_id);
        execute(stmt);
    }

    Json::Value user_totals_by_day(const std::string& user_id,
                                   const std::string& start_date,
                                   const std::string& end_date) override
    {
        return aggregate("date", "%Y-%m-%d",
                         "AND date(snapshot_at,'unixepoch') >= ? "
                         "AND date(snapshot_at,'unixepoch') <= ?",
                         user_id, start_date, end_date);
    }

    Json::Value user_totals_by_month(const std::string& user_id, int year) override
    {
        return aggregate("month", "%m",
                         "AND strftime('%Y',snapshot_at,'unixepoch') = ?",
                         user_id, std::to_string(year), "");
    }

    Json::Value user_totals_by_year(const std::string& user_id) override
    {
        return aggregate("year", "%Y", "", user_id, "", "");
    }

    Json::Value transfer_timeline(const std::string& transfer_id) override
    {
        Statement stmt(db_, "SELECT snapshot_at,download_rate,upload_rate,num_seeds,num_peers,downloaded_bytes,uploaded_bytes "
                            "FROM transfer_stats_history WHERE transfer_id=? ORDER BY snapshot_at,id");
        bind(stmt, 1, transfer_id);
        Json::Value result(Json::arrayValue);
        while (sqlite3_step(stmt) == SQLITE_ROW)
        {
            Json::Value entry;
            entry["timestamp"] = Json::Int64(sqlite3_column_int64(stmt, 0));
            entry["download_rate"] = sqlite3_column_double(stmt, 1);
            entry["upload_rate"] = sqlite3_column_double(stmt, 2);
            entry["seeds"] = sqlite3_column_int(stmt, 3);
            entry["peers"] = sqlite3_column_int(stmt, 4);
entry["downloaded_bytes"] = Json::Int64(sqlite3_column_int64(stmt, 5));
entry["uploaded_bytes"] = Json::Int64(sqlite3_column_int64(stmt, 6));
            result.append(entry);
        }
        return result;
    }

private:
    struct Statement
    {
        sqlite3_stmt* handle = nullptr;
        Statement(sqlite3* db, const std::string& sql)
        {
            if (sqlite3_prepare_v2(db, sql.c_str(), -1, &handle, nullptr) != SQLITE_OK)
                throw std::runtime_error(sqlite3_errmsg(db));
        }
        ~Statement() { sqlite3_finalize(handle); }
        operator sqlite3_stmt*() const { return handle; }
        Statement(const Statement&) = delete;
        Statement& operator=(const Statement&) = delete;
    };

    static void bind(sqlite3_stmt* stmt, int index, const std::string& text)
    {
        sqlite3_bind_text(stmt, index, text.c_str(), -1, SQLITE_TRANSIENT);
    }

    static void execute(sqlite3_stmt* stmt)
    {
        if (sqlite3_step(stmt) != SQLITE_DONE)
            throw std::runtime_error(sqlite3_errmsg(sqlite3_db_handle(stmt)));
    }

    // Compute positive counter deltas before grouping. Summing cumulative
    // samples would multiply usage by the number of snapshots.
    Json::Value aggregate(const std::string& label, const std::string& format,
                          const std::string& filter, const std::string& user,
                          const std::string& first, const std::string& second)
    {
        const std::string sql =
            "WITH samples AS (SELECT snapshot_at, downloaded_bytes, uploaded_bytes, "
            "LAG(downloaded_bytes,1,0) OVER (PARTITION BY transfer_id ORDER BY snapshot_at,id) AS prev_down, "
            "LAG(uploaded_bytes,1,0) OVER (PARTITION BY transfer_id ORDER BY snapshot_at,id) AS prev_up "
            "FROM transfer_stats_history WHERE user_id=?) "
            "SELECT strftime('" + format + "',snapshot_at,'unixepoch'), "
            "SUM(CASE WHEN downloaded_bytes >= prev_down THEN downloaded_bytes-prev_down ELSE downloaded_bytes END), "
            "SUM(CASE WHEN uploaded_bytes >= prev_up THEN uploaded_bytes-prev_up ELSE uploaded_bytes END) "
            "FROM samples WHERE 1=1 " + filter + " GROUP BY 1 ORDER BY 1";
        Statement stmt(db_, sql);
        bind(stmt, 1, user);
        if (!first.empty()) bind(stmt, 2, first);
        if (!second.empty()) bind(stmt, 3, second);
        Json::Value result(Json::arrayValue);
        while (sqlite3_step(stmt) == SQLITE_ROW)
        {
            Json::Value entry;
            const auto* text = sqlite3_column_text(stmt, 0);
            entry[label] = text ? reinterpret_cast<const char*>(text) : "";
            entry["downloaded"] = Json::Int64(sqlite3_column_int64(stmt, 1));
            entry["uploaded"] = Json::Int64(sqlite3_column_int64(stmt, 2));
            result.append(entry);
        }
        return result;
    }

    sqlite3* db_;
};

} // namespace tf::infrastructure::persistence