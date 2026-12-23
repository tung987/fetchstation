#include <gtest/gtest.h>

#include "../src/infrastructure/persistence/schema_manager.hpp"
#include "../src/infrastructure/rss_downloader.hpp"
#include "../src/infrastructure/watch_directory_manager.hpp"
#include "engine_test_support.hpp"

using namespace tf::infrastructure;
using namespace tf::test;

TEST(RssFeedParser, ReadsRssWithEntitiesAndCdata)
{
    const auto items = RssFeedParser::parse(R"(<?xml version="1.0"?><rss><channel><title>Feed</title>
        <item><title><![CDATA[A & B <1080p>]]></title><link>https://x.org/view?a=1&amp;b=2</link>
          <description>Caf&#233; &quot;x&quot;</description><pubDate>Tue, 01 Dec 2026 10:00:00 GMT</pubDate>
          <enclosure url="https://x.org/get?id=1&amp;k=2" length="1234" type="application/x-bittorrent"/></item>
        <ITEM><link>https://x.org/plain.zip</link></ITEM>
        <item><title>No link</title></item></channel></rss>)", "feed");
    ASSERT_EQ(items.size(), 2u);
    EXPECT_EQ(items[0].title, "A & B <1080p>");
    EXPECT_EQ(items[0].link, "https://x.org/view?a=1&b=2");
    EXPECT_EQ(items[0].description, "Caf\xC3\xA9 \"x\"");
    EXPECT_EQ(items[0].enclosure_url, "https://x.org/get?id=1&k=2#.torrent");
    EXPECT_EQ(items[0].enclosure_size, 1234);
    EXPECT_EQ(items[0].published_at, 1796119200);
    EXPECT_EQ(items[1].link, "https://x.org/plain.zip");
}

TEST(RssFeedParser, ReadsAtom)
{
    const auto items = RssFeedParser::parse(R"(<feed><link href="https://x.org/"/><entry><title>One</title>
        <link rel="alternate" href="https://x.org/1"/><link rel="enclosure" href="https://x.org/1.torrent" length="5"/>
        <published>2026-12-01T12:00:00+02:00</published></entry></feed>)", "feed");
    ASSERT_EQ(items.size(), 1u);
    EXPECT_EQ(items[0].link, "https://x.org/1");
    EXPECT_EQ(items[0].enclosure_url, "https://x.org/1.torrent");
    EXPECT_EQ(items[0].published_at, 1796119200);
}

TEST(RssFeedParser, SurvivesBrokenAndLargeInput)
{
    for (const auto* text : {"", "<item", "<item>", "<item><link>x", "<item a=\"", "<![CDATA[", "<item><link>&#xZZ;&;&#0;</link></item>"})
        RssFeedParser::parse(text, "feed");
    const auto items = RssFeedParser::parse("<item><link>x</link><description>" + std::string(3000000, 'a') + "</description></item>", "feed");
    ASSERT_EQ(items.size(), 1u);
    EXPECT_EQ(items[0].description.size(), 3000000u);
}

TEST(RssDownloaderTest, DownloadsOnlyItemsThatAppearLaterAndOnlyWhenEnabled)
{
    std::mutex mutex;
    int count = 1;
    HttpServer server([&](const Request&) {
        std::lock_guard lock(mutex);
        std::string body = "<rss>";
        for (int i = 1; i <= count; ++i) body += "<item><link>https://x.org/" + std::to_string(i) + ".zip</link></item>";
        return Response{200, body + "</rss>"};
    });
    const auto publish = [&](int total) { std::lock_guard lock(mutex); count = total; };
    persistence::SqliteDatabase database(":memory:");
    persistence::SchemaManager::initialize(database);
    persistence::SqliteRssRepository repository(database);
    std::vector<std::string> added;
    RssDownloader rss(repository, [&](const std::string& source) { added.push_back(source); return true; });

    rss.set_auto_download(true);
    rss.add_feed(server.url("/feed"));
    EXPECT_EQ(repository.items(server.url("/feed")).size(), 1u);
    EXPECT_TRUE(added.empty());
    publish(2);
    rss.scan_new_entries();
    rss.scan_new_entries();
    EXPECT_EQ(added, std::vector<std::string>{"https://x.org/2.zip"});
    rss.set_auto_download(false);
    publish(3);
    rss.scan_new_entries();
    EXPECT_EQ(added.size(), 1u);
    EXPECT_EQ(repository.items(server.url("/feed")).size(), 3u);
    EXPECT_FALSE(rss.refresh("https://unknown.example/feed"));
}

TEST(WatchDirectoryTest, TakesEachTorrentOnce)
{
    TemporaryDirectory watched, uploads;
    const auto place = [&](const std::string& name) {
        std::ofstream(watched.path / name) << name;
        std::filesystem::last_write_time(watched.path / name, std::filesystem::file_time_type::clock::now() - std::chrono::minutes(1));
    };
    place("a.torrent");
    place("notes.txt");
    std::ofstream(watched.path / "copying.torrent") << "partial";
    std::vector<std::string> added;
    std::vector<std::string> saved;
    bool accept = false;
    const auto ingest = [&](const std::string& source) { if (accept) added.push_back(source); return accept; };
    WatchDirectoryManager manager(ingest, uploads.path, [&](const auto& directories) { saved = directories; });
    manager.add_watch_directory(watched.path.string());
    EXPECT_EQ(saved, std::vector<std::string>{watched.path.string()});

    manager.scan_new_files();  // Refused, so the file must remain available
    EXPECT_TRUE(std::filesystem::exists(watched.path / "a.torrent"));
    EXPECT_TRUE(uploads.files().empty());
    accept = true;
    manager.scan_new_files();
    manager.scan_new_files();
    ASSERT_EQ(added.size(), 1u);
    EXPECT_EQ(read_file(added[0]), "a.torrent");
    EXPECT_EQ(watched.files(), (std::vector<std::string>{"a.torrent.added", "copying.torrent", "notes.txt"}));

    WatchDirectoryManager restarted(ingest, uploads.path);
    restarted.set_directories(saved);
    restarted.scan_new_files();
    EXPECT_EQ(added.size(), 1u);
}
