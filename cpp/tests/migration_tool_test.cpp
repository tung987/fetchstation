#include <gtest/gtest.h>

#include "application/migration_tool.hpp"
#include "infrastructure/persistence/schema_manager.hpp"

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

using tf::application::MigrationTool;
using tf::infrastructure::persistence::SchemaManager;
using tf::infrastructure::persistence::SqliteDatabase;

namespace
{
class DumpFile
{
public:
    explicit DumpFile(const std::string& contents)
    {
        static unsigned counter = 0;
        path_ = std::filesystem::temp_directory_path() /
                ("fetchstation-migration-test-" + std::to_string(++counter) + ".sql");
        std::ofstream output(path_, std::ios::binary);
        output << contents;
    }

    ~DumpFile() { std::filesystem::remove(path_); }

    std::string path() const { return path_.string(); }

private:
    std::filesystem::path path_;
};

int count(sqlite3* db, const char* table)
{
    const std::string sql = "SELECT COUNT(*) FROM " + std::string(table);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(db));
    sqlite3_step(statement);
    const int value = sqlite3_column_int(statement, 0);
    sqlite3_finalize(statement);
    return value;
}

std::string text(sqlite3* db, const char* sql)
{
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &statement, nullptr) != SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(db));
    if (sqlite3_step(statement) != SQLITE_ROW)
    {
        sqlite3_finalize(statement);
        throw std::runtime_error("No matching database row");
    }
    const auto* value = sqlite3_column_text(statement, 0);
    const std::string result = value ? reinterpret_cast<const char*>(value) : "";
    sqlite3_finalize(statement);
    return result;
}

constexpr const char* user_rows =
    "INSERT INTO tf_users VALUES "
    "(1,'alice','$1$md5','0','0','0',1,0,'default','en',1),"
    "(2,'bob','$1$other','0','0','0',0,0,'default','en',1);\n";

constexpr const char* transfer_rows =
    "INSERT INTO tf_transfers VALUES "
    "('t1','torrent','client','0123456789abcdef0123456789abcdef01234567','','/downloads','1',0,0,0,'0','False',0,0,0,0,0),"
    "('t2','http','client','','','/downloads','0',0,0,0,'0','False',0,0,0,0,0),"
    "('t3','torrent','client','hash3','','/downloads','0',0,0,0,'0','False',0,0,0,0,0);\n";

constexpr const char* cookies =
    "INSERT INTO tf_cookies VALUES (1,1,'example.com','sid=a1; theme=dark'),(2,2,'other.test','session=x=1');\n";
} // namespace

TEST(MigrationToolTest, ImportsUsersAndCookiesAndPreservesPasswords)
{
    SqliteDatabase db(":memory:");
    SchemaManager::initialize(db);
    MigrationTool tool(db);
    DumpFile dump(std::string("-- mysqldump\n") + user_rows + cookies);
    const auto result = tool.run_all(dump.path());
    EXPECT_EQ(result.users, 2);
    EXPECT_EQ(result.cookies, 3);
    EXPECT_EQ(count(db.handle(), "users"), 2);
    EXPECT_EQ(count(db.handle(), "user_cookies"), 3);
    EXPECT_EQ(text(db.handle(), "SELECT role FROM users WHERE username='alice'"), "Admin");
    EXPECT_EQ(text(db.handle(), "SELECT password_hash FROM users WHERE username='alice'"), "$1$md5");
    EXPECT_EQ(text(db.handle(), "SELECT value FROM user_cookies WHERE name='sid'"), "a1");
    EXPECT_EQ(text(db.handle(), "SELECT value FROM user_cookies WHERE name='theme'"), "dark");
    EXPECT_EQ(text(db.handle(), "SELECT value FROM user_cookies WHERE name='session'"), "x=1");
}

TEST(MigrationToolTest, DuplicateImportsDoNotOverwriteExistingUsersOrCookies)
{
    SqliteDatabase db(":memory:");
    SchemaManager::initialize(db);
    MigrationTool tool(db);
    DumpFile dump(std::string(user_rows) + cookies);
    tool.run_all(dump.path());
    const auto result = tool.run_all(dump.path());
    EXPECT_EQ(result.users, 0);
    EXPECT_EQ(result.cookies, 0);
    EXPECT_EQ(count(db.handle(), "users"), 2);
    EXPECT_EQ(count(db.handle(), "user_cookies"), 3);
}

TEST(MigrationToolTest, EmptyOrInvalidDumpDoesNotModifyDatabase)
{
    SqliteDatabase db(":memory:");
    SchemaManager::initialize(db);
    MigrationTool tool(db);
    DumpFile empty("");
    DumpFile invalid("INSERT INTO tf_users VALUES (1,'unterminated);");
    EXPECT_THROW(tool.run_all(empty.path()), std::runtime_error);
    EXPECT_THROW(tool.run_all(invalid.path()), std::runtime_error);
    EXPECT_EQ(count(db.handle(), "users"), 0);
}

TEST(MigrationToolTest, FindsTransferOwnersAndReportsTheRest)
{
    SqliteDatabase db(":memory:");
    SchemaManager::initialize(db);
    MigrationTool tool(db);
    DumpFile dump(std::string(user_rows) + transfer_rows +
        "INSERT INTO tf_transfer_totals VALUES ('0123456789abcdef0123456789abcdef01234567',2,10,20);\n"
        "INSERT INTO tf_log VALUES (1,'bob','t2','URL Upload','','','','1');\n");
    const auto result = tool.run_all(dump.path());
    EXPECT_EQ(result.transfers, 3);
    EXPECT_EQ(result.unowned_transfers, 1);     // t3 goes to the administrator
    EXPECT_EQ(result.incomplete_transfers, 2);  // t2 and t3 have no usable link
    const auto owner = [&](const char* name) {
        return text(db.handle(), ("SELECT owner_user_id FROM transfers WHERE id LIKE 'legacy-" + std::string(name) + "-%'").c_str());
    };
    EXPECT_EQ(owner("t1"), "legacy-user-2");
    EXPECT_EQ(owner("t2"), "legacy-user-2");
    EXPECT_EQ(owner("t3"), "legacy-user-1");
    EXPECT_EQ(tool.run_all(dump.path()).snapshots, 0);
}

TEST(MigrationToolTest, MatchesExistingAccountsByName)
{
    SqliteDatabase db(":memory:");
    SchemaManager::initialize(db);
    sqlite3_exec(db.handle(), "INSERT INTO users(id,username,password_hash,role) VALUES('own','alice','mine','Admin')", nullptr, nullptr, nullptr);
    MigrationTool tool(db);
    DumpFile dump(std::string(user_rows) + cookies);
    EXPECT_EQ(tool.run_all(dump.path()).users, 1);
    EXPECT_EQ(text(db.handle(), "SELECT password_hash FROM users WHERE username='alice'"), "mine");
    EXPECT_EQ(text(db.handle(), "SELECT user_id FROM user_cookies WHERE name='sid'"), "own");
}

TEST(MigrationToolTest, ConvertsLevelsUnitsAndSettings)
{
    SqliteDatabase db(":memory:");
    SchemaManager::initialize(db);
    MigrationTool tool(db);
    DumpFile dump(
        "INSERT INTO tf_users VALUES (1,'root','x','0','0','0',2,0,'d','en',1),(2,'gone','0123456789abcdef0123456789abcdef','0','0','0',0,0,'d','en',0);\n"
        "INSERT INTO tf_trprofiles VALUES (1,'slow',1,'0',10,-1,4,'0','False',150,0,0,40,0,'/data');\n"
        "INSERT INTO tf_settings VALUES ('max_upload_rate','10'),('pagetitle','My \\\"box\\\"'),('enable_home_dirs','1'),('perlCmd','/usr/bin/perl');\n");
    const auto result = tool.run_all(dump.path());
    EXPECT_EQ(text(db.handle(), "SELECT role FROM users WHERE username='root'"), "Admin");
    EXPECT_EQ(text(db.handle(), "SELECT password_hash FROM users WHERE username='gone'"), "deactivated:0123456789abcdef0123456789abcdef");
    EXPECT_EQ(text(db.handle(), "SELECT max_upload_rate || '/' || max_download_rate || '/' || seed_ratio_limit || '/' || destination FROM transfer_profiles"),
              "10240/0/1.5//data");
    EXPECT_EQ(result.settings, 3);
    EXPECT_EQ(text(db.handle(), "SELECT value FROM admin_settings WHERE category='transfer' AND key='default_max_upload_rate'"), "10240");
    EXPECT_EQ(text(db.handle(), "SELECT value FROM admin_settings WHERE key='page_title'"), "\"My \\\"box\\\"\"");
}

TEST(MigrationToolTest, ImportsThreeTransfersWhenOneOwnerExists)
{
    SqliteDatabase db(":memory:");
    SchemaManager::initialize(db);
    MigrationTool tool(db);
    DumpFile dump(std::string("INSERT INTO tf_users VALUES "
                              "(1,'alice','$1$md5',0,0,0,1,0,'default','en',1);\n") +
                  transfer_rows);
    const auto result = tool.run_all(dump.path());
    EXPECT_EQ(result.transfers, 3);
    EXPECT_EQ(count(db.handle(), "transfers"), 3);
    EXPECT_EQ(text(db.handle(), "SELECT status FROM transfers WHERE id LIKE 'legacy-t1-%'"), "Running");
    EXPECT_EQ(text(db.handle(), "SELECT owner_user_id FROM transfers WHERE id LIKE 'legacy-t2-%'"),
              "legacy-user-1");
}