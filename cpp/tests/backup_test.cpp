#include <gtest/gtest.h>
#include "../src/infrastructure/persistence/sqlite_backup.hpp"
#include "../src/infrastructure/persistence/sqlite_user_repository.hpp"
#include <chrono>
#include <filesystem>

using tf::infrastructure::persistence::SqliteDatabase;
using tf::infrastructure::persistence::SqliteBackup;
namespace fs = std::filesystem;

TEST(SqliteBackupTest, CreateListDownloadAndRestore)
{
    const auto root = fs::temp_directory_path() /
        ("tf_backup_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    {
        SqliteDatabase db((root / "current.db").string());
        ASSERT_EQ(sqlite3_exec(db.handle(), "CREATE TABLE records(value TEXT); INSERT INTO records VALUES('original');",
                               nullptr, nullptr, nullptr), SQLITE_OK);
        SqliteBackup backup(db, root / "backups");
        const auto name = backup.create();
        EXPECT_TRUE(fs::is_regular_file(root / "backups" / name));
        auto entries = backup.list();
        ASSERT_EQ(entries.size(), 1u);
        EXPECT_EQ(entries.front().filename, name);
        EXPECT_GT(entries.front().size, 0u);
        EXPECT_EQ(backup.download_path(name), root / "backups" / name);

        SqliteDatabase downloaded(backup.download_path(name).string());
        sqlite3_stmt* stmt = nullptr;
        ASSERT_EQ(sqlite3_prepare_v2(downloaded.handle(),
            "SELECT value FROM records", -1, &stmt, nullptr), SQLITE_OK);
        ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
        EXPECT_STREQ(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)), "original");
        sqlite3_finalize(stmt);

        EXPECT_EQ(sqlite3_exec(db.handle(), "UPDATE records SET value='changed';",
                               nullptr, nullptr, nullptr), SQLITE_OK);
        backup.restore(name);
        ASSERT_EQ(sqlite3_prepare_v2(db.handle(), "SELECT value FROM records", -1, &stmt, nullptr), SQLITE_OK);
        ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
        EXPECT_STREQ(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)), "original");
        sqlite3_finalize(stmt);
        EXPECT_EQ(backup.list().size(), 2u);
    }
    fs::remove_all(root);
}

TEST(SqliteBackupTest, RejectsTraversalAndSymlinks)
{
    SqliteDatabase db(":memory:");
    const auto dir = fs::temp_directory_path() /
        ("tf_backup_safety_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    SqliteBackup backup(db, dir);
    for (const auto& name : {"../backup_123.db", "backup_../../secret.db", "other.db", "backup_123.db/../foo"})
        EXPECT_THROW(backup.download_path(name), std::invalid_argument);
    fs::create_symlink("/etc/passwd", dir / "backup_123.db");
    EXPECT_THROW(backup.download_path("backup_123.db"), std::invalid_argument);
    EXPECT_TRUE(backup.list().empty());
    fs::remove_all(dir);
}

TEST(SqliteBackupTest, RestoresABackupOfAnOlderVersion)
{
    const auto root = fs::temp_directory_path() /
        ("tf_backup_old_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "backups");
    {
        SqliteDatabase old((root / "backups" / "backup_1.db").string());
        ASSERT_EQ(sqlite3_exec(old.handle(),
            "CREATE TABLE users(id TEXT PRIMARY KEY, username TEXT NOT NULL, password_hash TEXT NOT NULL, role TEXT NOT NULL);"
            "INSERT INTO users VALUES('1','admin','hash','Admin');", nullptr, nullptr, nullptr), SQLITE_OK);
    }
    {
        SqliteDatabase db((root / "current.db").string());
        tf::infrastructure::persistence::SchemaManager::initialize(db);
        SqliteBackup(db, root / "backups").restore("backup_1.db");
        const auto user = tf::infrastructure::persistence::SqliteUserRepository(db).find_by_username("admin");
        ASSERT_TRUE(user.has_value());
        EXPECT_FALSE(user->must_change_password);
    }
    fs::remove_all(root);
}

TEST(SqliteBackupTest, AutomaticBackupsKeepTheirNumberAndLeaveOthersAlone)
{
    const auto root = fs::temp_directory_path() /
        ("tf_autobackup_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    {
        SqliteDatabase db((root / "current.db").string());
        SqliteBackup backup(db, root / "backups");
        const auto manual = backup.create();
        EXPECT_FALSE(SqliteBackup::is_automatic(manual));
        fs::create_directories(root / "backups");
        for (const auto* old : {"backup_20200101_000000_5_1.db", "backup_20200102_000000_123456_1.db", "backup_20200103_000000_7.db"})
            fs::copy_file(root / "backups" / manual, root / "backups" / old);

        EXPECT_TRUE(backup.create_if_due(std::chrono::hours(24), 2));
        EXPECT_FALSE(backup.create_if_due(std::chrono::hours(24), 2));  // Not due again
        std::vector<std::string> automatic, others;
        for (const auto& entry : backup.list())
            (SqliteBackup::is_automatic(entry.filename) ? automatic : others).push_back(entry.filename);
        ASSERT_EQ(automatic.size(), 2u);
        EXPECT_EQ(automatic[1], "backup_20200102_000000_123456_1.db");
        EXPECT_EQ(others, (std::vector<std::string>{manual, "backup_20200103_000000_7.db"}));
        EXPECT_NO_THROW(backup.restore(automatic[0]));
        EXPECT_TRUE(backup.create_if_due(std::chrono::seconds(0), 1));
        int left = 0;
        for (const auto& entry : backup.list()) left += SqliteBackup::is_automatic(entry.filename);
        EXPECT_EQ(left, 1);
    }
    fs::remove_all(root);
}
