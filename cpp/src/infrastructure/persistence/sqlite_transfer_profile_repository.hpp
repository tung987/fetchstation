#pragma once

#include "../../application/transfer_profile_repository.hpp"
#include "sqlite_database.hpp"
#include <sqlite3.h>

namespace tf::infrastructure::persistence
{

class SqliteTransferProfileRepository final : public tf::application::TransferProfileRepository
{
public:
    explicit SqliteTransferProfileRepository(SqliteDatabase& database) : database_(database) {}

    bool create(const tf::domain::TransferProfile& p) override
    {
        return execute("INSERT INTO transfer_profiles (id,user_id,name,destination,max_upload_rate,max_download_rate,max_connections,seed_ratio_limit,created_at) VALUES (?,?,?,?,?,?,?,?,?)", p);
    }

    std::optional<tf::domain::TransferProfile> find_by_id(const std::string& id) override
    {
        sqlite3_stmt* stmt = nullptr;
        sqlite3_prepare_v2(database_.handle(), select_sql("WHERE id=?").c_str(), -1, &stmt, nullptr);
        sqlite3_bind_text(stmt, 1, id.c_str(), -1, SQLITE_TRANSIENT);
        std::optional<tf::domain::TransferProfile> result;
        if (sqlite3_step(stmt) == SQLITE_ROW) result = read(stmt);
        sqlite3_finalize(stmt);
        return result;
    }

    std::vector<tf::domain::TransferProfile> list_by_user(const std::string& user_id) override
    {
        sqlite3_stmt* stmt = nullptr;
        sqlite3_prepare_v2(database_.handle(), select_sql("WHERE user_id=? ORDER BY name,id").c_str(), -1, &stmt, nullptr);
        sqlite3_bind_text(stmt, 1, user_id.c_str(), -1, SQLITE_TRANSIENT);
        std::vector<tf::domain::TransferProfile> result;
        while (sqlite3_step(stmt) == SQLITE_ROW) result.push_back(read(stmt));
        sqlite3_finalize(stmt);
        return result;
    }

    bool update(const tf::domain::TransferProfile& p) override
    {
        sqlite3_stmt* stmt = nullptr;
        constexpr const char* sql = "UPDATE transfer_profiles SET name=?,destination=?,max_upload_rate=?,max_download_rate=?,max_connections=?,seed_ratio_limit=? WHERE id=? AND user_id=?";
        if (sqlite3_prepare_v2(database_.handle(), sql, -1, &stmt, nullptr) != SQLITE_OK) return false;
        bind_text(stmt, 1, p.name);
        bind_text(stmt, 2, p.destination);
        sqlite3_bind_int(stmt, 3, p.max_upload_rate);
        sqlite3_bind_int(stmt, 4, p.max_download_rate);
        sqlite3_bind_int(stmt, 5, p.max_connections);
        sqlite3_bind_double(stmt, 6, p.seed_ratio_limit);
        bind_text(stmt, 7, p.id);
        bind_text(stmt, 8, p.user_id);
        return finish(stmt);
    }

    bool remove(const std::string& id, const std::string& user_id) override
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(database_.handle(), "DELETE FROM transfer_profiles WHERE id=? AND user_id=?", -1, &stmt, nullptr) != SQLITE_OK) return false;
        bind_text(stmt, 1, id);
        bind_text(stmt, 2, user_id);
        return finish(stmt);
    }

private:
    SqliteDatabase& database_;

    static void bind_text(sqlite3_stmt* stmt, int index, const std::string& text)
    {
        sqlite3_bind_text(stmt, index, text.c_str(), -1, SQLITE_TRANSIENT);
    }

    bool finish(sqlite3_stmt* stmt)
    {
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(database_.handle()) > 0;
        sqlite3_finalize(stmt);
        return ok;
    }

    static std::string select_sql(const std::string& tail)
    {
        return "SELECT id,user_id,name,destination,max_upload_rate,max_download_rate,max_connections,seed_ratio_limit,created_at FROM transfer_profiles " + tail;
    }

    static tf::domain::TransferProfile read(sqlite3_stmt* stmt)
    {
        tf::domain::TransferProfile p;
        p.id = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        p.user_id = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        p.name = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2));
        p.destination = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 3));
        p.max_upload_rate = sqlite3_column_int(stmt, 4);
        p.max_download_rate = sqlite3_column_int(stmt, 5);
        p.max_connections = sqlite3_column_int(stmt, 6);
        p.seed_ratio_limit = sqlite3_column_double(stmt, 7);
        p.created_at = sqlite3_column_int64(stmt, 8);
        return p;
    }

    bool execute(const char* sql, const tf::domain::TransferProfile& p)
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(database_.handle(), sql, -1, &stmt, nullptr) != SQLITE_OK) return false;
        bind_text(stmt, 1, p.id);
        bind_text(stmt, 2, p.user_id);
        bind_text(stmt, 3, p.name);
        bind_text(stmt, 4, p.destination);
        sqlite3_bind_int(stmt, 5, p.max_upload_rate);
        sqlite3_bind_int(stmt, 6, p.max_download_rate);
        sqlite3_bind_int(stmt, 7, p.max_connections);
        sqlite3_bind_double(stmt, 8, p.seed_ratio_limit);
        sqlite3_bind_int64(stmt, 9, p.created_at);
        return finish(stmt);
    }
};

} // namespace tf::infrastructure::persistence
