#include <gtest/gtest.h>
#include "../src/infrastructure/persistence/sqlite_maintenance.hpp"
#include "../src/infrastructure/persistence/schema_manager.hpp"
#include <filesystem>
#include <fstream>
#include <chrono>

using tf::infrastructure::persistence::SqliteDatabase;
using tf::infrastructure::persistence::SqliteMaintenance;
using tf::infrastructure::persistence::SchemaManager;
namespace fs = std::filesystem;

TEST(SqliteMaintenanceTest, LockPersistsAcrossInstances)
{
    SqliteDatabase db(":memory:");
    SchemaManager::initialize(db);
    SqliteMaintenance maintenance(db);
    EXPECT_FALSE(maintenance.locked());
    maintenance.set_locked(true);
    EXPECT_TRUE(SqliteMaintenance(db).locked());
    maintenance.set_locked(false);
    EXPECT_FALSE(maintenance.locked());
}

TEST(SqliteMaintenanceTest, ResetStatsPreservesTransfers)
{
    SqliteDatabase db(":memory:");
    SchemaManager::initialize(db);
    SqliteMaintenance maintenance(db);
    ASSERT_EQ(sqlite3_exec(db.handle(),
        "INSERT INTO transfers(id,owner_user_id,source,destination) VALUES('t','u','s','d');"
        "INSERT INTO transfer_stats_history(transfer_id,user_id,snapshot_at) VALUES('t','u',1);",
        nullptr, nullptr, nullptr), SQLITE_OK);
    maintenance.reset_stats();
    auto count = [&](const char* table)
    {
        auto sql = std::string("SELECT COUNT(*) FROM ") + table;
        sqlite3_stmt* stmt = nullptr;
        EXPECT_EQ(sqlite3_prepare_v2(db.handle(), sql.c_str(), -1, &stmt, nullptr), SQLITE_OK);
        EXPECT_EQ(sqlite3_step(stmt), SQLITE_ROW);
        int result = sqlite3_column_int(stmt, 0);
        sqlite3_finalize(stmt);
        return result;
    };
    EXPECT_EQ(count("transfers"), 1);
    EXPECT_EQ(count("transfer_stats_history"), 0);
}

TEST(SqliteMaintenanceTest, VacuumReclaimsPageSpace)
{
    const auto path = fs::temp_directory_path() / ("tf_maintenance_" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()) + ".db");
    {
        SqliteDatabase db(path.string());
        SqliteMaintenance maintenance(db);
        ASSERT_EQ(sqlite3_exec(db.handle(),
            "CREATE TABLE filler(data BLOB);"
            "WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM seq WHERE n<1000)"
            "INSERT INTO filler SELECT randomblob(3000) FROM seq;"
            "DELETE FROM filler;", nullptr, nullptr, nullptr), SQLITE_OK);
        const auto before = fs::file_size(path);
        maintenance.vacuum();
        EXPECT_LT(fs::file_size(path), before);
    }
    fs::remove(path);
}

TEST(SqliteMaintenanceTest, CleanupKeepsRecentFilesAndSymlinks)
{
    const auto dir = fs::temp_directory_path() / ("tf_uploads_" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    { std::ofstream(dir / "old") << "old"; std::ofstream(dir / "new") << "new"; }
    fs::last_write_time(dir / "old", fs::file_time_type::clock::now() - std::chrono::hours(25));
    fs::create_symlink(dir / "old", dir / "link");
    EXPECT_EQ(SqliteMaintenance::cleanup(dir), 1u);
    EXPECT_FALSE(fs::exists(dir / "old"));
    EXPECT_TRUE(fs::exists(dir / "new"));
    EXPECT_TRUE(fs::is_symlink(fs::symlink_status(dir / "link")));
    fs::remove_all(dir);
}
