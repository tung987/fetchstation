#pragma once

#include "sqlite_database.hpp"

#include <sqlite3.h>
#include <stdexcept>
#include <string>
#include <string_view>

namespace tf::infrastructure::persistence
{

class SchemaManager
{
public:
    static void initialize(SqliteDatabase& database)
    {
        // Seed only when the links table is first created. Do not restore
        // the default link after an administrator deliberately deletes it.
        bool links_table_exists = false;
        sqlite3_stmt* links_table_query = nullptr;
        if (sqlite3_prepare_v2(database.handle(),
                "SELECT 1 FROM sqlite_master WHERE type='table' AND name='links'",
                -1, &links_table_query, nullptr) == SQLITE_OK)
            links_table_exists = sqlite3_step(links_table_query) == SQLITE_ROW;
        sqlite3_finalize(links_table_query);

        constexpr const char* sql = R"(
            CREATE TABLE IF NOT EXISTS users (
                id TEXT PRIMARY KEY,
                username TEXT NOT NULL,
                password_hash TEXT NOT NULL DEFAULT '',
                role TEXT NOT NULL DEFAULT 'User',
                email TEXT DEFAULT '',
                must_change_password INTEGER NOT NULL DEFAULT 0,
                storage_limit_gb INTEGER NOT NULL DEFAULT 0
            );

            CREATE TABLE IF NOT EXISTS storage_files (
                path TEXT PRIMARY KEY,
                user_id TEXT NOT NULL,
                bytes INTEGER NOT NULL
            );
            CREATE INDEX IF NOT EXISTS idx_storage_files_user ON storage_files(user_id);

            CREATE TABLE IF NOT EXISTS links (
                id TEXT PRIMARY KEY,
                url TEXT NOT NULL,
                name TEXT NOT NULL,
                sort_order INTEGER NOT NULL DEFAULT 0
            );

            CREATE TABLE IF NOT EXISTS admin_settings (
                category TEXT NOT NULL,
                key TEXT NOT NULL,
                value TEXT NOT NULL,
                PRIMARY KEY(category, key)
            );

            CREATE TABLE IF NOT EXISTS user_settings (
                user_id TEXT PRIMARY KEY,
                auto_download_enabled INTEGER NOT NULL DEFAULT 0,
                max_bandwidth_kb_per_sec INTEGER NOT NULL DEFAULT 0,
                download_directory TEXT NOT NULL DEFAULT '',
                upload_directory TEXT NOT NULL DEFAULT '',
                encryption_enabled INTEGER NOT NULL DEFAULT 0,
                rows_per_page INTEGER NOT NULL DEFAULT 25,
                date_format TEXT NOT NULL DEFAULT 'relative',
                hidden_columns TEXT NOT NULL DEFAULT '',
                theme TEXT NOT NULL DEFAULT 'dark',
                language TEXT NOT NULL DEFAULT 'en'
            );

            CREATE TABLE IF NOT EXISTS transfer_profiles (
                id TEXT PRIMARY KEY,
                user_id TEXT NOT NULL,
                name TEXT NOT NULL,
                destination TEXT DEFAULT '',
                max_upload_rate INTEGER DEFAULT 0,
                max_download_rate INTEGER DEFAULT 0,
                max_connections INTEGER DEFAULT 50,
                seed_ratio_limit REAL DEFAULT 0,
                created_at INTEGER NOT NULL DEFAULT 0
            );
            CREATE INDEX IF NOT EXISTS idx_transfer_profiles_user ON transfer_profiles(user_id);

            CREATE TABLE IF NOT EXISTS user_cookies (
                id TEXT PRIMARY KEY,
                user_id TEXT NOT NULL,
                name TEXT NOT NULL,
                value TEXT NOT NULL DEFAULT '',
                domain TEXT NOT NULL,
                created_at INTEGER NOT NULL DEFAULT 0
            );
            CREATE INDEX IF NOT EXISTS idx_user_cookies_user ON user_cookies(user_id);

            CREATE TABLE IF NOT EXISTS transfers (
                id TEXT PRIMARY KEY,
                owner_user_id TEXT NOT NULL,
                source TEXT NOT NULL,
                destination TEXT NOT NULL,
                status TEXT NOT NULL DEFAULT 'Queued',
                created_at INTEGER NOT NULL DEFAULT 0,
                completed_at INTEGER NOT NULL DEFAULT 0,
                total_bytes INTEGER NOT NULL DEFAULT 0,
                error_message TEXT NOT NULL DEFAULT '',
                sort_order INTEGER NOT NULL DEFAULT 0,
                output_path TEXT NOT NULL DEFAULT ''
            );

            CREATE TABLE IF NOT EXISTS transfer_settings (
                transfer_id TEXT PRIMARY KEY,
                max_download_rate INTEGER NOT NULL DEFAULT 0,
                max_upload_rate INTEGER NOT NULL DEFAULT 0,
                max_connections INTEGER NOT NULL DEFAULT 0,
                seed_ratio_limit REAL NOT NULL DEFAULT 0,
                completion_activity TEXT NOT NULL DEFAULT 'none'
            );

            CREATE TABLE IF NOT EXISTS file_checksums (
                transfer_id TEXT NOT NULL,
                name TEXT NOT NULL,
                size INTEGER NOT NULL,
                md5 TEXT NOT NULL,
                sha1 TEXT NOT NULL,
                sha256 TEXT NOT NULL,
                PRIMARY KEY(transfer_id, name)
            );

            CREATE TABLE IF NOT EXISTS transfer_stats_history (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                transfer_id TEXT NOT NULL,
                user_id TEXT NOT NULL,
                snapshot_at INTEGER NOT NULL,
                downloaded_bytes INTEGER DEFAULT 0,
                uploaded_bytes INTEGER DEFAULT 0,
                download_rate REAL DEFAULT 0,
                upload_rate REAL DEFAULT 0,
                num_seeds INTEGER DEFAULT 0,
                num_peers INTEGER DEFAULT 0
            );
            CREATE INDEX IF NOT EXISTS idx_stats_user_time ON transfer_stats_history(user_id, snapshot_at);
            CREATE INDEX IF NOT EXISTS idx_stats_transfer_time ON transfer_stats_history(transfer_id, snapshot_at);

            CREATE TABLE IF NOT EXISTS activity_log (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                user_id TEXT NOT NULL,
                action TEXT NOT NULL,
                detail TEXT DEFAULT '',
                ip_address TEXT DEFAULT '',
                created_at INTEGER NOT NULL DEFAULT 0
            );
            CREATE INDEX IF NOT EXISTS idx_activity_user_time ON activity_log(user_id, created_at);
            CREATE INDEX IF NOT EXISTS idx_activity_action_time ON activity_log(action, created_at);

            CREATE TABLE IF NOT EXISTS messages (
                id TEXT PRIMARY KEY,
                sender_id TEXT NOT NULL,
                recipient_id TEXT NOT NULL,
                subject TEXT NOT NULL DEFAULT '',
                body TEXT NOT NULL DEFAULT '',
                read INTEGER NOT NULL DEFAULT 0,
                created_at INTEGER NOT NULL DEFAULT 0
            );
            CREATE INDEX IF NOT EXISTS idx_messages_recipient_read ON messages(recipient_id, read);

            CREATE TABLE IF NOT EXISTS rss_feeds (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                url TEXT NOT NULL UNIQUE,
                last_poll_at INTEGER NOT NULL DEFAULT 0,
                item_count INTEGER NOT NULL DEFAULT 0
            );

            CREATE TABLE IF NOT EXISTS rss_feed_items (
                id TEXT PRIMARY KEY,
                feed_url TEXT NOT NULL,
                title TEXT NOT NULL DEFAULT '',
                link TEXT NOT NULL DEFAULT '',
                description TEXT NOT NULL DEFAULT '',
                enclosure_url TEXT NOT NULL DEFAULT '',
                enclosure_size INTEGER NOT NULL DEFAULT 0,
                published_at INTEGER NOT NULL DEFAULT 0,
                UNIQUE(feed_url, link)
            );

            CREATE TABLE IF NOT EXISTS remember_tokens (
                token TEXT PRIMARY KEY,
                user_id TEXT NOT NULL,
                created_at TEXT NOT NULL,
                expires_at TEXT NOT NULL
            );

            CREATE TABLE IF NOT EXISTS sessions (
                id TEXT PRIMARY KEY,
                user_id TEXT NOT NULL,
                created_at INTEGER NOT NULL DEFAULT 0,
                expires_at INTEGER NOT NULL DEFAULT 0
            );
        )";

        char* error_message = nullptr;
        sqlite3_exec(
            database.handle(),
            sql,
            nullptr,
            nullptr,
            &error_message);

        if (error_message != nullptr)
        {
            const std::string reason = error_message;
            sqlite3_free(error_message);
            throw std::runtime_error("Cannot create database schema: " + reason);
        }

        if (!links_table_exists)
            sqlite3_exec(database.handle(),
                "INSERT OR IGNORE INTO links(id,url,name,sort_order) "
                "VALUES('torrentflux-ng',"
                "'https://github.com/epsylon3/torrentflux',"
                "'TorrentFlux-NG (original)',0)",
                nullptr, nullptr, nullptr);

        for (const auto& [column, sql] : {
                 std::pair{"last_poll_at", "ALTER TABLE rss_feeds ADD COLUMN last_poll_at INTEGER NOT NULL DEFAULT 0"},
                 std::pair{"item_count", "ALTER TABLE rss_feeds ADD COLUMN item_count INTEGER NOT NULL DEFAULT 0"}})
        {
            bool exists = false;
            sqlite3_stmt* stmt = nullptr;
            if (sqlite3_prepare_v2(database.handle(), "PRAGMA table_info(rss_feeds)", -1, &stmt, nullptr) == SQLITE_OK)
                while (sqlite3_step(stmt) == SQLITE_ROW)
                {
                    const auto* name = sqlite3_column_text(stmt, 1);
                    if (name && column == std::string(reinterpret_cast<const char*>(name))) exists = true;
                }
            sqlite3_finalize(stmt);
            if (!exists) sqlite3_exec(database.handle(), sql, nullptr, nullptr, nullptr);
        }

        // Upgrade existing user_settings tables without resetting preferences.
        for (const auto& [column, migration] : {
                 std::pair{"rows_per_page", "ALTER TABLE user_settings ADD COLUMN rows_per_page INTEGER NOT NULL DEFAULT 25"},
                 std::pair{"date_format", "ALTER TABLE user_settings ADD COLUMN date_format TEXT NOT NULL DEFAULT 'relative'"},
                 std::pair{"hidden_columns", "ALTER TABLE user_settings ADD COLUMN hidden_columns TEXT NOT NULL DEFAULT ''"},
                 std::pair{"theme", "ALTER TABLE user_settings ADD COLUMN theme TEXT NOT NULL DEFAULT 'dark'"},
                 std::pair{"language", "ALTER TABLE user_settings ADD COLUMN language TEXT NOT NULL DEFAULT 'en'"}})
        {
            bool exists = false;
            sqlite3_stmt* stmt = nullptr;
            if (sqlite3_prepare_v2(database.handle(), "PRAGMA table_info(user_settings)", -1, &stmt, nullptr) == SQLITE_OK)
                while (sqlite3_step(stmt) == SQLITE_ROW)
                {
                    const auto* name = sqlite3_column_text(stmt, 1);
                    if (name && column == std::string(reinterpret_cast<const char*>(name))) exists = true;
                }
            sqlite3_finalize(stmt);
            if (!exists) sqlite3_exec(database.handle(), migration, nullptr, nullptr, nullptr);
        }

        // Existing databases predate the email column.
        bool has_email = false;
        sqlite3_stmt* columns = nullptr;
        if (sqlite3_prepare_v2(database.handle(), "PRAGMA table_info(users)", -1,
                               &columns, nullptr) == SQLITE_OK)
        {
            while (sqlite3_step(columns) == SQLITE_ROW)
            {
                const auto* name = sqlite3_column_text(columns, 1);
                if (name && std::string(reinterpret_cast<const char*>(name)) == "email")
                    has_email = true;
            }
        }
        sqlite3_finalize(columns);
        if (!has_email)
            sqlite3_exec(database.handle(),
                         "ALTER TABLE users ADD COLUMN email TEXT DEFAULT ''",
                         nullptr, nullptr, nullptr);

        bool has_must_change_password = false, has_storage_limit = false;
        columns = nullptr;
        if (sqlite3_prepare_v2(database.handle(), "PRAGMA table_info(users)", -1, &columns, nullptr) == SQLITE_OK)
            while (sqlite3_step(columns) == SQLITE_ROW)
            {
                const std::string name = reinterpret_cast<const char*>(sqlite3_column_text(columns, 1));
                if (name == "must_change_password") has_must_change_password = true;
                if (name == "storage_limit_gb") has_storage_limit = true;
            }
        sqlite3_finalize(columns);
        if (!has_must_change_password)
            sqlite3_exec(database.handle(),
                         "ALTER TABLE users ADD COLUMN must_change_password INTEGER NOT NULL DEFAULT 0",
                         nullptr, nullptr, nullptr);

        if (!has_storage_limit)
            sqlite3_exec(database.handle(), "ALTER TABLE users ADD COLUMN storage_limit_gb INTEGER NOT NULL DEFAULT 0",
                         nullptr, nullptr, nullptr);

        // Existing databases predate the created_at column on transfers.
        bool has_created_at = false;
        columns = nullptr;
        if (sqlite3_prepare_v2(database.handle(), "PRAGMA table_info(transfers)", -1,
                               &columns, nullptr) == SQLITE_OK)
        {
            while (sqlite3_step(columns) == SQLITE_ROW)
            {
                const auto* name = sqlite3_column_text(columns, 1);
                if (name && std::string(reinterpret_cast<const char*>(name)) == "created_at")
                    has_created_at = true;
            }
        }
        sqlite3_finalize(columns);
        if (!has_created_at)
            sqlite3_exec(database.handle(),
                         "ALTER TABLE transfers ADD COLUMN created_at INTEGER NOT NULL DEFAULT 0",
                         nullptr, nullptr, nullptr);

        for (const auto& [column, migration] : {
                 std::pair{"completed_at", "ALTER TABLE transfers ADD COLUMN completed_at INTEGER NOT NULL DEFAULT 0"},
                 std::pair{"total_bytes", "ALTER TABLE transfers ADD COLUMN total_bytes INTEGER NOT NULL DEFAULT 0"},
                 std::pair{"error_message", "ALTER TABLE transfers ADD COLUMN error_message TEXT NOT NULL DEFAULT ''"},
                 std::pair{"output_path", "ALTER TABLE transfers ADD COLUMN output_path TEXT NOT NULL DEFAULT ''"},
                 std::pair{"sort_order", "ALTER TABLE transfers ADD COLUMN sort_order INTEGER NOT NULL DEFAULT 0"}})
        {
            bool exists = false;
            columns = nullptr;
            if (sqlite3_prepare_v2(database.handle(), "PRAGMA table_info(transfers)", -1, &columns, nullptr) == SQLITE_OK)
                while (sqlite3_step(columns) == SQLITE_ROW)
                {
                    const auto* name = sqlite3_column_text(columns, 1);
                    if (name && column == std::string(reinterpret_cast<const char*>(name))) exists = true;
                }
            sqlite3_finalize(columns);
            if (!exists)
            {
                sqlite3_exec(database.handle(), migration, nullptr, nullptr, nullptr);
                if (std::string_view(column) == "sort_order")
                    sqlite3_exec(database.handle(),
                        "UPDATE transfers SET sort_order = (SELECT COUNT(*) FROM transfers AS earlier "
                        "WHERE earlier.owner_user_id = transfers.owner_user_id AND "
                        "(earlier.created_at > transfers.created_at OR "
                        "(earlier.created_at = transfers.created_at AND earlier.id < transfers.id)))",
                        nullptr, nullptr, nullptr);
            }
        }

    }
};

} // namespace tf::infrastructure::persistence