#include <gtest/gtest.h>

#include "application/user_settings_repository.hpp"
#include "domain/user_settings.hpp"
#include "infrastructure/persistence/schema_manager.hpp"
#include "infrastructure/persistence/sqlite_database.hpp"
#include "infrastructure/persistence/sqlite_user_settings_repository.hpp"

TEST(SqliteUserSettingsRepository, SavesAndLoadsSettings)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);

    tf::infrastructure::persistence::SqliteUserSettingsRepository repository(database);

    tf::domain::UserSettings settings{
        .user_id = "user-1",
        .auto_download_enabled = true,
        .max_bandwidth_kb_per_sec = 512,
        .download_directory = "/downloads",
        .upload_directory = "/uploads",
        .encryption_enabled = true};

    repository.save(settings);

    const auto loaded = repository.find_by_user_id("user-1");

    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->user_id, "user-1");
    EXPECT_TRUE(loaded->auto_download_enabled);
    EXPECT_EQ(loaded->max_bandwidth_kb_per_sec, 512);
    EXPECT_EQ(loaded->download_directory, "/downloads");
    EXPECT_EQ(loaded->upload_directory, "/uploads");
    EXPECT_TRUE(loaded->encryption_enabled);
}

TEST(SqliteUserSettingsRepository, PersistsDisplayThemeAndLanguageWithoutLosingOtherSettings)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);
    tf::infrastructure::persistence::SqliteUserSettingsRepository repository(database);
    tf::domain::UserSettings settings;
    settings.user_id = "display-user";
    settings.auto_download_enabled = true;
    settings.rows_per_page = 100;
    settings.date_format = "iso";
    settings.hidden_columns = "size,peers";
    settings.theme = "light";
    settings.language = "en";
    repository.save(settings);
    const auto loaded = repository.find_by_user_id("display-user");
    ASSERT_TRUE(loaded.has_value());
    EXPECT_TRUE(loaded->auto_download_enabled);
    EXPECT_EQ(loaded->rows_per_page, 100);
    EXPECT_EQ(loaded->date_format, "iso");
    EXPECT_EQ(loaded->hidden_columns, "size,peers");
    EXPECT_EQ(loaded->theme, "light");
    EXPECT_EQ(loaded->language, "en");
}

TEST(SqliteUserSettingsRepository, ReturnsNulloptForMissingUser)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);

    tf::infrastructure::persistence::SqliteUserSettingsRepository repository(database);

    const auto loaded = repository.find_by_user_id("nonexistent");
    EXPECT_FALSE(loaded.has_value());
}

TEST(SchemaManager, CreatesUserSettingsAndSessionsTables)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);

    sqlite3_stmt* statement = nullptr;

    ASSERT_EQ(sqlite3_prepare_v2(
                  database.handle(),
                  "SELECT name FROM sqlite_master WHERE type='table' AND name='user_settings'",
                  -1,
                  &statement,
                  nullptr),
              SQLITE_OK);
    EXPECT_EQ(sqlite3_step(statement), SQLITE_ROW);
    sqlite3_finalize(statement);

    statement = nullptr;

    ASSERT_EQ(sqlite3_prepare_v2(
                  database.handle(),
                  "SELECT name FROM sqlite_master WHERE type='table' AND name='sessions'",
                  -1,
                  &statement,
                  nullptr),
              SQLITE_OK);
    EXPECT_EQ(sqlite3_step(statement), SQLITE_ROW);
    sqlite3_finalize(statement);
}