#include <gtest/gtest.h>
#include "application/admin_settings.hpp"
#include "infrastructure/engines/torrent_search_engines.hpp"
#include "infrastructure/persistence/schema_manager.hpp"
#include "infrastructure/persistence/sqlite_activity_logger.hpp"
#include "infrastructure/persistence/sqlite_admin_settings_repository.hpp"
#include "infrastructure/web/templates.hpp"

using namespace tf;

TEST(AdminSettingsRepository, SavesUpdatesLoadsAndClearsSettings)
{
    infrastructure::persistence::SqliteDatabase database(":memory:");
    infrastructure::persistence::SchemaManager::initialize(database);
    infrastructure::persistence::SqliteAdminSettingsRepository repository(database);

    EXPECT_TRUE(repository.get("server").empty());
    repository.set("server", "download_root", R"("/data")");
    repository.set("server", "poll_interval_ms", "500");
    EXPECT_EQ(repository.get("server").at("download_root"), R"("/data")");
    EXPECT_EQ(repository.get_all().at("server").size(), 2);
    repository.set("server", "download_root", R"("/other")");
    EXPECT_EQ(repository.get("server").at("download_root"), R"("/other")");
    repository.clear("server");
    EXPECT_TRUE(repository.get("server").empty());
}

TEST(AdminSettings, SettingsCategoriesHaveDefaults)
{
    infrastructure::persistence::SqliteDatabase database(":memory:");
    infrastructure::persistence::SchemaManager::initialize(database);
    infrastructure::persistence::SqliteAdminSettingsRepository repository(database);
    infrastructure::AppConfig config;
    config.download_root = "/configured";
    config.poll_interval_ms = 750;
    application::AdminSettings settings(repository, config);

    for (const auto* category : application::AdminSettings::categories)
        EXPECT_FALSE(settings.get(category).empty()) << category;

    EXPECT_EQ(settings.get("server")["download_root"].asString(), "/configured");
    EXPECT_EQ(settings.get("server")["poll_interval_ms"].asInt(), 750);
    EXPECT_EQ(settings.get("server")["min_free_space_gb"].asInt(), 5);
    EXPECT_EQ(settings.get("transfer")["default_destination"].asString(), "/configured");
}

TEST(AdminSettings, UpdatesOverrideDefaultsWithTypeValidationAndReset)
{
    infrastructure::persistence::SqliteDatabase database(":memory:");
    infrastructure::persistence::SchemaManager::initialize(database);
    infrastructure::persistence::SqliteAdminSettingsRepository repository(database);
    application::AdminSettings settings(repository, infrastructure::AppConfig{});

    Json::Value changes;
    changes["max_concurrent_transfers"] = 12;
    changes["download_root"] = "/new";
    ASSERT_TRUE(settings.update("server", changes));
    EXPECT_EQ(settings.get("server")["max_concurrent_transfers"].asInt(), 12);
    EXPECT_EQ(settings.get("server")["download_root"].asString(), "/new");

    Json::Value invalid;
    invalid["max_concurrent_transfers"] = "not an integer";
    EXPECT_FALSE(settings.update("server", invalid));
    EXPECT_EQ(settings.get("server")["max_concurrent_transfers"].asInt(), 12);
    EXPECT_FALSE(settings.update("unknown", changes));
    EXPECT_THROW(settings.get("unknown"), std::invalid_argument);

    application::AdminSettings restarted(repository, infrastructure::AppConfig{});
    EXPECT_EQ(restarted.get("server")["download_root"].asString(), "/new");
    restarted.reset("server");
    EXPECT_EQ(settings.get("server")["max_concurrent_transfers"].asInt(), 5);
}

TEST(AdminSettings, RefusesValuesThatCannotWork)
{
    infrastructure::persistence::SqliteDatabase database(":memory:");
    infrastructure::persistence::SchemaManager::initialize(database);
    infrastructure::persistence::SqliteAdminSettingsRepository repository(database);
    application::AdminSettings settings(repository, infrastructure::AppConfig{});
    const auto accepts = [&](const char* category, const char* key, const Json::Value& value) {
        Json::Value changes;
        changes[key] = value;
        return settings.update(category, changes);
    };
    EXPECT_TRUE(accepts("schedule", "schedule_from", "07:30"));
    EXPECT_FALSE(accepts("schedule", "schedule_from", "7:30"));
    EXPECT_TRUE(accepts("network", "torrent_interface", "tun0"));
    EXPECT_FALSE(accepts("network", "torrent_interface", "tun0,eth0"));
    EXPECT_TRUE(accepts("network", "torrent_proxy", "proxy.example.com:1080"));
    for (const auto* proxy : {"proxy", ":1080", "a:0", "a:99999", "a:", "a b:1", "socks5://a:1080"})
        EXPECT_FALSE(accepts("network", "torrent_proxy", proxy)) << proxy;
    EXPECT_TRUE(accepts("network", "torrent_proxy", ""));
    EXPECT_FALSE(accepts("notify", "webhook_url", "file:///etc/passwd"));
    EXPECT_TRUE(accepts("notify", "smtp_url", "smtps://mail.example.com:465"));
    EXPECT_FALSE(accepts("notify", "smtp_url", "mail.example.com"));
    EXPECT_FALSE(accepts("notify", "telegram_token", "1/../x"));
    EXPECT_FALSE(accepts("notify", "ntfy_token", "a\r\nX: y"));
    EXPECT_FALSE(accepts("backup", "backup_keep", 0));
    EXPECT_EQ(settings.get("control")["seed_ratio_limit"].asDouble(), 0) << "no limit until one is chosen";
    for (const double ratio : {1.5, 2.0, 0.0, 1000.0})
    {
        EXPECT_TRUE(accepts("control", "seed_ratio_limit", ratio)) << ratio;
        EXPECT_EQ(settings.get("control")["seed_ratio_limit"].asDouble(), ratio);
    }
    EXPECT_TRUE(accepts("control", "seed_ratio_limit", 1));
    for (const Json::Value& ratio : {Json::Value(-1), Json::Value(-0.5), Json::Value(1000.5), Json::Value("1"), Json::Value(true), Json::Value()})
        EXPECT_FALSE(accepts("control", "seed_ratio_limit", ratio)) << ratio;
    EXPECT_EQ(settings.get("control")["seed_ratio_limit"].asDouble(), 1);
    EXPECT_TRUE(accepts("notify", "discord_url", "https://discord.com/api/webhooks/1/a_B-c"));
    EXPECT_FALSE(accepts("notify", "discord_url", "http://discord.com/api/webhooks/1/a"));
    EXPECT_TRUE(accepts("notify", "whatsapp_to", "491701234567"));
    EXPECT_FALSE(accepts("notify", "whatsapp_to", "+49 170"));
    EXPECT_FALSE(accepts("notify", "whatsapp_phone_id", "1/../2"));
    EXPECT_TRUE(accepts("usenet", "usenet_host", "news.example.com"));
    EXPECT_FALSE(accepts("usenet", "usenet_host", "news.example.com/x"));
    EXPECT_FALSE(accepts("usenet", "usenet_port", 0));
    EXPECT_FALSE(accepts("usenet", "usenet_password", "a\r\nQUIT"));
    EXPECT_FALSE(accepts("ed2k", "ed2k_upload_slots", 0));
    EXPECT_FALSE(accepts("ed2k", "ed2k_nodes_url", "file:///etc/passwd"));
    EXPECT_FALSE(settings.get("ed2k")["ed2k_share"].asBool()) << "sharing must be a choice";
    for (const auto* key : {"whatsapp_token", "discord_url", "usenet_password", "torrentclaw_key"}) EXPECT_TRUE(application::AdminSettings::is_secret(key)) << key;
}

TEST(AdminSettingsTemplate, ContainsAllSettingsTabsAndSaveControls)
{
    const auto html = infrastructure::web::TemplateEngine::admin_settings_template();
    for (const std::string category : application::AdminSettings::categories)
    {
        EXPECT_NE(html.find("  " + category + ": {icon"), std::string::npos) << category;
        // Every setting has a description of its own.
        for (const auto& key : application::AdminSettings::defaults(category, {}).getMemberNames())
            EXPECT_NE(html.find(key + ": {"), std::string::npos) << key;
    }
    for (const auto& engine : application::AdminSettings::defaults("search", {})["enabled_engines"])
        EXPECT_NE(html.find("'" + engine.asString() + "'"), std::string::npos) << engine.asString();
    EXPECT_NE(html.find("admin-settings-form"), std::string::npos);
    EXPECT_NE(html.find("Reset to defaults"), std::string::npos);
    EXPECT_NE(html.find("/api/admin/settings/"), std::string::npos);
}

TEST(ActivityLogger, LogFilterPaginationAndPruneInMemory)
{
    infrastructure::persistence::SqliteDatabase database(":memory:");
    infrastructure::persistence::SchemaManager::initialize(database);
    infrastructure::persistence::SqliteActivityLogger logger(database);

    logger.log("alice", "transfer.created", "transfer-1", "127.0.0.1");
    logger.log("bob", "auth.login", "", "192.0.2.1");
    logger.log("alice", "transfer.paused", "transfer-1");

    application::ActivityFilter filter;
    EXPECT_EQ(logger.list(filter).size(), 3u);
    filter.user_id = "alice";
    EXPECT_EQ(logger.list(filter).size(), 2u);
    filter.action = "transfer.created";
    auto entries = logger.list(filter);
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries.front().detail, "transfer-1");
    EXPECT_EQ(entries.front().ip_address, "127.0.0.1");
    EXPECT_GT(entries.front().created_at, 0);

    filter.action.clear();
    filter.limit = 1;
    filter.page = 2;
    EXPECT_EQ(logger.list(filter).size(), 1u);

    EXPECT_THROW(logger.prune(0), std::invalid_argument);
    EXPECT_EQ(logger.prune(90), 0);

    ASSERT_EQ(sqlite3_exec(database.handle(),
        "UPDATE activity_log SET created_at = unixepoch() - 100 * 86400 "
        "WHERE user_id = 'bob'", nullptr, nullptr, nullptr), SQLITE_OK);
    EXPECT_EQ(logger.prune(90), 1);
    filter = {};
    EXPECT_EQ(logger.list(filter).size(), 2u);
}

TEST(ActivitySettings, RetentionDefaultsAndCanBeUpdated)
{
    infrastructure::persistence::SqliteDatabase database(":memory:");
    infrastructure::persistence::SchemaManager::initialize(database);
    infrastructure::persistence::SqliteAdminSettingsRepository repository(database);
    application::AdminSettings settings(repository, infrastructure::AppConfig{});
    EXPECT_EQ(settings.get("activity")["activity_retention_days"].asInt(), 90);

    Json::Value changes;
    changes["activity_retention_days"] = 30;
    ASSERT_TRUE(settings.update("activity", changes));
    EXPECT_EQ(settings.get("activity")["activity_retention_days"].asInt(), 30);
    settings.reset("activity");
    EXPECT_EQ(settings.get("activity")["activity_retention_days"].asInt(), 90);
}

TEST(AdminSettings, SearchEngineConfigurationPersists)
{
    infrastructure::persistence::SqliteDatabase database(":memory:");
    infrastructure::persistence::SchemaManager::initialize(database);
    infrastructure::persistence::SqliteAdminSettingsRepository repository(database);
    application::AdminSettings settings(repository, infrastructure::AppConfig{});

    ASSERT_EQ(settings.get("search")["enabled_engines"].size(), 5u);
    Json::Value changes;
    changes["enabled_engines"] = Json::arrayValue;
    changes["enabled_engines"].append("The Pirate Bay");
    changes["engine_order"] = Json::arrayValue;
    changes["engine_order"].append("The Pirate Bay");
    ASSERT_TRUE(settings.update("search", changes));
    EXPECT_EQ(settings.get("search")["enabled_engines"].size(), 1u);

    application::AdminSettings restarted(repository, infrastructure::AppConfig{});
    EXPECT_EQ(restarted.get("search")["engine_order"][0].asString(),
              "The Pirate Bay");
    restarted.reset("search");
    EXPECT_EQ(restarted.get("search")["enabled_engines"].size(), 5u);
}


TEST(TorrentSearchParser, ParsesPirateBayResultsAndMagnetLinks)
{
    const auto results = infrastructure::engines::ApiTorrentSearchEngine::parse(
        "The Pirate Bay",
        R"([{"name":"Ubuntu Linux","info_hash":"0123456789abcdef0123456789abcdef01234567","size":"1073741824","seeders":"125","leechers":"12"}])");

    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].name, "Ubuntu Linux");
    EXPECT_EQ(results[0].engine_name, "The Pirate Bay");
    EXPECT_EQ(results[0].size, 1073741824);
    EXPECT_EQ(results[0].seeds, 125);
    EXPECT_EQ(results[0].peers, 12);
    EXPECT_TRUE(results[0].magnet_or_download_url.starts_with(
        "magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567&dn=Ubuntu%20Linux&tr=udp%3A%2F%2F"))
        << results[0].magnet_or_download_url;
}

TEST(TorrentSearchParser, ReadsTheTorrentsOfEachTitle)
{
    // As TorrentClaw answers: titles, each with a list of torrents
    const std::string hash = "0123456789abcdef0123456789abcdef01234567";
    const auto results = infrastructure::engines::ApiTorrentSearchEngine::parse("TorrentClaw",
        R"({"total":2,"results":[{"id":1,"title":"Sintel","torrents":[
            {"rawTitle":"Sintel.2010.2160p.mkv","sizeBytes":5490455040,"seeders":7,"leechers":9,"infoHash":")" + hash + R"(","magnetUrl":"magnet:?xt=urn:btih:)" + hash + R"(&tr=x"},
            {"rawTitle":"Sintel.2010.1080p.mkv","sizeBytes":1,"seeders":1,"leechers":0,"infoHash":")" + hash + R"("},
            {"rawTitle":"Without a key there is no link","sizeBytes":1,"seeders":1,"leechers":0}]},
            {"id":2,"title":"Nothing to download","torrents":[]}]})");
    ASSERT_EQ(results.size(), 2u);
    EXPECT_EQ(results[0].name, "Sintel.2010.2160p.mkv");
    EXPECT_EQ(results[0].magnet_or_download_url, "magnet:?xt=urn:btih:" + hash + "&tr=x");
    EXPECT_EQ(results[0].size, 5490455040);
    EXPECT_EQ(results[0].seeds, 7);
    EXPECT_EQ(results[0].peers, 9);
    EXPECT_TRUE(results[1].magnet_or_download_url.starts_with("magnet:?xt=urn:btih:" + hash + "&dn=Sintel"));
    EXPECT_TRUE(infrastructure::engines::ApiTorrentSearchEngine::parse("TorrentClaw", R"({"total":0,"results":[]})").empty());
    // Its answer to a wrong key
    EXPECT_THROW(infrastructure::engines::ApiTorrentSearchEngine::parse("TorrentClaw",
        R"({"total":1,"_notice":"Magnet links require a free API key.","results":[{"title":"Sintel","torrents":[{"rawTitle":"Sintel.mkv","seeders":1}]}]})"),
        application::SearchProblem);
}

TEST(TorrentSearchParser, ReadsFeedsOfMagnetLinks)
{
    // As DMHY answers: short hashes, no name in the link, a made-up length, and sometimes very many trackers
    const std::string hash = "IVA75QZVNYL2I7KLTQM5UR2FVSU5U64F";
    std::string many;
    for (int i = 0; i < 900; ++i) many += "&amp;tr=http%3A%2F%2Ftracker" + std::to_string(i) + ".example%2Fannounce";
    const auto item = [](const std::string& title, const std::string& link) {
        return "<item><title><![CDATA[" + title + "]]></title><link>http://share.dmhy.org/topics/view/1.html</link>"
               "<enclosure url=\"" + link + "\"  length=\"1\"  type=\"application/x-bittorrent\" ></enclosure></item>";
    };
    const auto results = infrastructure::engines::ApiTorrentSearchEngine::parse_feed("DMHY", "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel>" +
        item("[字幕组] Big Buck Bunny & friends", "magnet:?xt=urn:btih:" + hash + "&amp;dn=&amp;tr=http%3A%2F%2Fopen.acgtracker.com%3A1096%2Fannounce") +
        item("Many", "magnet:?xt=urn:btih:" + hash + "&amp;dn=" + many) +
        item("No torrent", "https://example.com/file.zip") + item("Broken", "magnet:?xt=urn:btih:../../x&amp;dn=") + "</channel></rss>");
    ASSERT_EQ(results.size(), 2u);
    EXPECT_EQ(results[0].name, "[字幕组] Big Buck Bunny & friends");
    EXPECT_TRUE(results[0].magnet_or_download_url.starts_with("magnet:?xt=urn:btih:" + hash + "&dn=%5B%E5%AD%97")) << results[0].magnet_or_download_url;
    EXPECT_TRUE(results[0].magnet_or_download_url.ends_with("&tr=http%3A%2F%2Fopen.acgtracker.com%3A1096%2Fannounce")) << results[0].magnet_or_download_url;
    EXPECT_EQ(results[0].size, 0);
    EXPECT_EQ(results[0].seeds, -1);
    EXPECT_LE(results[1].magnet_or_download_url.size(), 4000u);
    EXPECT_NE(results[1].magnet_or_download_url.find("tracker0.example"), std::string::npos);

    EXPECT_TRUE(infrastructure::engines::ApiTorrentSearchEngine::parse_feed("DMHY", "<rss><channel></channel></rss>").empty());
    EXPECT_THROW(infrastructure::engines::ApiTorrentSearchEngine::parse_feed("DMHY", "<html>Busy</html>"), std::runtime_error);
}

TEST(TorrentSearchParser, OffersTorrentClawOnlyWithAKey)
{
    std::string key;
    const auto engines = infrastructure::engines::default_torrent_search_engines([&] { return key; });
    ASSERT_EQ(engines.back()->name(), "TorrentClaw");
    EXPECT_TRUE(engines.front()->ready());
    EXPECT_FALSE(engines.back()->ready());
    EXPECT_THROW(engines.back()->search("sintel"), application::SearchProblem);
    key = "abc";
    EXPECT_TRUE(engines.back()->ready());
}

TEST(TorrentSearchParser, IgnoresIncompleteResultsAndRejectsInvalidJson)
{
    const auto results = infrastructure::engines::ApiTorrentSearchEngine::parse(
        "Mock",
        R"({"results":[{"name":"Incomplete"},{"name":"Valid","magnet":"magnet:?xt=urn:btih:abcdef","seeds":9}]})");

    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].name, "Valid");
    EXPECT_EQ(results[0].seeds, 9);

    // Torrents-CSV and BitSearch name their fields differently.
    const auto csv = infrastructure::engines::ApiTorrentSearchEngine::parse("Mock",
        R"({"torrents":[{"infohash":"abc1","name":"One","size_bytes":4096,"seeders":8}]})");
    ASSERT_EQ(csv.size(), 1u);
    EXPECT_EQ(csv[0].size, 4096);
    EXPECT_TRUE(csv[0].magnet_or_download_url.starts_with("magnet:?xt=urn:btih:abc1&"));
    const auto bitsearch = infrastructure::engines::ApiTorrentSearchEngine::parse("Mock",
        R"({"results":[{"infohash":"abc2","title":"Two","size":5}]})");
    ASSERT_EQ(bitsearch.size(), 1u);
    EXPECT_EQ(bitsearch[0].name, "Two");
    EXPECT_TRUE(infrastructure::engines::ApiTorrentSearchEngine::parse("Mock",
        R"([{"name":"No results returned","info_hash":"0000000000000000000000000000000000000000"}])").empty());

    EXPECT_THROW(
        infrastructure::engines::ApiTorrentSearchEngine::parse("Mock", "invalid"),
        std::runtime_error);
}
