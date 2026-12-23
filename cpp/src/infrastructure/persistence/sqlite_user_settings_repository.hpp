#pragma once

#include "../../application/user_settings_repository.hpp"
#include "sqlite_database.hpp"

namespace tf::infrastructure::persistence
{

class SqliteUserSettingsRepository final : public tf::application::UserSettingsRepository
{
public:
    explicit SqliteUserSettingsRepository(SqliteDatabase& database)
        : database_(database)
    {
    }

    void save(const tf::domain::UserSettings& settings) override
    {
        constexpr const char* sql =
            "INSERT OR REPLACE INTO user_settings "
            "(user_id, auto_download_enabled, max_bandwidth_kb_per_sec, "
            "download_directory, upload_directory, encryption_enabled, "
            "rows_per_page, date_format, hidden_columns, theme, language) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);";

        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr);

        sqlite3_bind_text(statement, 1, settings.user_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(statement, 2, settings.auto_download_enabled ? 1 : 0);
        sqlite3_bind_int(statement, 3, settings.max_bandwidth_kb_per_sec);
        sqlite3_bind_text(statement, 4, settings.download_directory.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 5, settings.upload_directory.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(statement, 6, settings.encryption_enabled ? 1 : 0);
        sqlite3_bind_int(statement, 7, settings.rows_per_page);
        sqlite3_bind_text(statement, 8, settings.date_format.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 9, settings.hidden_columns.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 10, settings.theme.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 11, settings.language.c_str(), -1, SQLITE_TRANSIENT);

        sqlite3_step(statement);
        sqlite3_finalize(statement);
    }

    std::optional<tf::domain::UserSettings> find_by_user_id(const std::string& user_id) override
    {
        constexpr const char* sql =
            "SELECT auto_download_enabled, max_bandwidth_kb_per_sec, "
            "download_directory, upload_directory, encryption_enabled, "
            "rows_per_page, date_format, hidden_columns, theme, language "
            "FROM user_settings WHERE user_id = ?;";

        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr);
        sqlite3_bind_text(statement, 1, user_id.c_str(), -1, SQLITE_TRANSIENT);

        if (sqlite3_step(statement) != SQLITE_ROW)
        {
            sqlite3_finalize(statement);
            return std::nullopt;
        }

        tf::domain::UserSettings settings;
        settings.user_id = user_id;
        settings.auto_download_enabled = sqlite3_column_int(statement, 0) != 0;
        settings.max_bandwidth_kb_per_sec = sqlite3_column_int(statement, 1);
        settings.download_directory = reinterpret_cast<const char*>(sqlite3_column_text(statement, 2));
        settings.upload_directory = reinterpret_cast<const char*>(sqlite3_column_text(statement, 3));
        settings.encryption_enabled = sqlite3_column_int(statement, 4) != 0;
        settings.rows_per_page = sqlite3_column_int(statement, 5);
        settings.date_format = reinterpret_cast<const char*>(sqlite3_column_text(statement, 6));
        settings.hidden_columns = reinterpret_cast<const char*>(sqlite3_column_text(statement, 7));
        settings.theme = reinterpret_cast<const char*>(sqlite3_column_text(statement, 8));
        settings.language = reinterpret_cast<const char*>(sqlite3_column_text(statement, 9));

        sqlite3_finalize(statement);
        return settings;
    }

private:
    SqliteDatabase& database_;
};

} // namespace tf::infrastructure::persistence