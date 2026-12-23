#include <gtest/gtest.h>
#include "infrastructure/persistence/schema_manager.hpp"
#include "infrastructure/web/templates.hpp"
#include "infrastructure/persistence/sqlite_stats_repository.hpp"

using namespace tf::infrastructure::persistence;

TEST(StatsHistory, AggregatesCounterDeltasAndSeparatesUsers)
{
    SqliteDatabase db(":memory:");
    SchemaManager::initialize(db);
    SqliteStatsRepository repo(db);

    tf::domain::TransferStats sample;
    sample.downloaded_bytes = 100;
    sample.uploaded_bytes = 20;
    sample.download_rate = 12;
    sample.num_seeds = 3;
    sample.num_peers = 5;

    repo.record_snapshot("transfer-1", "user-1", 1735689600, sample);
    sample.downloaded_bytes = 150;
    sample.uploaded_bytes = 30;
    repo.record_snapshot("transfer-1", "user-1", 1735776000, sample);

    sample.downloaded_bytes = 900;
    repo.record_snapshot("transfer-2", "user-2", 1735776000, sample);

    const auto days = repo.user_totals_by_day(
        "user-1", "2025-01-01", "2025-01-31");
    ASSERT_EQ(days.size(), 2);
    EXPECT_EQ(days[0]["date"].asString(), "2025-01-01");
    EXPECT_EQ(days[0]["downloaded"].asInt64(), 100);
    EXPECT_EQ(days[0]["uploaded"].asInt64(), 20);
    EXPECT_EQ(days[1]["downloaded"].asInt64(), 50);
    EXPECT_EQ(days[1]["uploaded"].asInt64(), 10);

    const auto months = repo.user_totals_by_month("user-1", 2025);
    ASSERT_EQ(months.size(), 1);
    EXPECT_EQ(months[0]["month"].asString(), "01");
    EXPECT_EQ(months[0]["downloaded"].asInt64(), 150);

    const auto years = repo.user_totals_by_year("user-1");
    ASSERT_EQ(years.size(), 1);
    EXPECT_EQ(years[0]["year"].asString(), "2025");
    EXPECT_EQ(years[0]["uploaded"].asInt64(), 30);

    const auto timeline = repo.transfer_timeline("transfer-1");
    ASSERT_EQ(timeline.size(), 2);
    EXPECT_EQ(timeline[0]["seeds"].asInt(), 3);
    EXPECT_EQ(timeline[1]["peers"].asInt(), 5);

    repo.reset_user("user-1");
    EXPECT_TRUE(repo.user_totals_by_year("user-1").empty());
    EXPECT_EQ(repo.user_totals_by_year("user-2").size(), 1);
}

TEST(StatsHistory, RetentionRemovesOnlyExpiredSnapshots)
{
    SqliteDatabase db(":memory:");
    SchemaManager::initialize(db);
    SqliteStatsRepository repo(db);
    tf::domain::TransferStats sample;
    repo.record_snapshot("transfer", "user", 100, sample);
    repo.record_snapshot("transfer", "user", 200, sample);
    repo.prune_before(200);
    const auto timeline = repo.transfer_timeline("transfer");
    ASSERT_EQ(timeline.size(), 1);
    EXPECT_EQ(timeline[0]["timestamp"].asInt64(), 200);
}

TEST(StatsHistory, StatsPageContainsChartsAndNavigation)
{
    const auto html = tf::infrastructure::web::TemplateEngine::page_template(
        "Stats", "<div id=\"stats-chart\"></div>", "stats");
    EXPECT_NE(html.find("href=\"/stats\""), std::string::npos);
    EXPECT_NE(html.find("id=\"stats-chart\""), std::string::npos);
}
