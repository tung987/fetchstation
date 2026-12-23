#pragma once

#include "../../application/transfer_settings_repository.hpp"
#include "sqlite_database.hpp"

namespace tf::infrastructure::persistence
{

class SqliteTransferSettingsRepository final : public tf::application::TransferSettingsRepository
{
public:
    explicit SqliteTransferSettingsRepository(SqliteDatabase& database) : database_(database) {}

    std::optional<tf::application::TransferSettings> find(const std::string& transfer_id) override
    {
        std::optional<tf::application::TransferSettings> result;
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(database_.handle(),
                "SELECT max_download_rate, max_upload_rate, max_connections, seed_ratio_limit, completion_activity "
                "FROM transfer_settings WHERE transfer_id = ?", -1, &statement, nullptr) != SQLITE_OK) return result;
        sqlite3_bind_text(statement, 1, transfer_id.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(statement) == SQLITE_ROW)
        {
            auto& settings = result.emplace();
            settings.max_download_rate = sqlite3_column_int64(statement, 0);
            settings.max_upload_rate = sqlite3_column_int64(statement, 1);
            settings.max_connections = sqlite3_column_int(statement, 2);
            settings.seed_ratio_limit = sqlite3_column_double(statement, 3);
            settings.completion_activity = reinterpret_cast<const char*>(sqlite3_column_text(statement, 4));
        }
        sqlite3_finalize(statement);
        return result;
    }

    void save(const std::string& transfer_id, const tf::application::TransferSettings& settings) override
    {
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(database_.handle(),
                "INSERT OR REPLACE INTO transfer_settings VALUES (?, ?, ?, ?, ?, ?)", -1, &statement, nullptr) != SQLITE_OK) return;
        sqlite3_bind_text(statement, 1, transfer_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(statement, 2, settings.max_download_rate);
        sqlite3_bind_int64(statement, 3, settings.max_upload_rate);
        sqlite3_bind_int(statement, 4, settings.max_connections);
        sqlite3_bind_double(statement, 5, settings.seed_ratio_limit);
        sqlite3_bind_text(statement, 6, settings.completion_activity.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(statement);
        sqlite3_finalize(statement);
    }

    void remove(const std::string& transfer_id) override
    {
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(database_.handle(), "DELETE FROM transfer_settings WHERE transfer_id = ?",
                               -1, &statement, nullptr) != SQLITE_OK) return;
        sqlite3_bind_text(statement, 1, transfer_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(statement);
        sqlite3_finalize(statement);
    }

private:
    SqliteDatabase& database_;
};

} // namespace tf::infrastructure::persistence
