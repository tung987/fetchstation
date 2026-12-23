#include <gtest/gtest.h>

#include "../src/application/event_bus.hpp"
#include "../src/domain/transfer.hpp"
#include "../src/domain/user_settings.hpp"
#include "../src/infrastructure/engines/libtorrent_engine.hpp"
#include "../src/infrastructure/events/in_memory_event_bus.hpp"
#include "engine_test_support.hpp"

#include <libtorrent/create_torrent.hpp>

using namespace tf::domain;
using namespace tf::application;
using namespace tf::infrastructure::engines;
using namespace tf::infrastructure::events;
using namespace tf::test;

TEST(BitTorrentEngineTest, HostsAndScrapeReturnEmptyForUnknownTransfer)
{
    InMemoryEventBus bus;
    LibTorrentEngine engine(bus);

    EXPECT_TRUE(engine.hosts("unknown-transfer").empty());
    const auto scrape = engine.scrape("unknown-transfer");
    EXPECT_EQ(scrape.complete, 0);
    EXPECT_EQ(scrape.downloaded, 0);
    EXPECT_EQ(scrape.incomplete, 0);
    EXPECT_TRUE(scrape.tracker_url.empty());
}

TEST(BitTorrentEngineTest, HostsAndScrapeHandleInvalidTorrent)
{
    InMemoryEventBus bus;
    LibTorrentEngine engine(bus);

    Transfer transfer;
    transfer.id = "invalid-torrent";
    transfer.source = "/nonexistent/fetchstation-test.torrent";
    engine.start(transfer);

    EXPECT_TRUE(engine.hosts(transfer.id).empty());
    const auto scrape = engine.scrape(transfer.id);
    EXPECT_EQ(scrape.complete, 0);
    EXPECT_EQ(scrape.incomplete, 0);
    EXPECT_TRUE(scrape.tracker_url.empty());
}

TEST(BitTorrentEngineTest, StartPublishesStartedEvent)
{
    InMemoryEventBus bus;
    LibTorrentEngine engine(bus);

    bool started_received = false;
    bus.subscribe([&](const tf::domain::TransferEvent& event) {
        if (event.transfer_id == "bt-001" && event.type == TransferEventType::Started)
        {
            started_received = true;
        }
    });

    Transfer transfer;
    transfer.id = "bt-001";
    transfer.source = "magnet:?xt=urn:btih:test";

    engine.start(transfer);

    EXPECT_TRUE(engine.status("bt-001").has_value());
    EXPECT_EQ(*engine.status("bt-001"), TransferStatus::Running);
    EXPECT_TRUE(started_received);
}

TEST(BitTorrentEngineTest, PausePublishesPausedEvent)
{
    InMemoryEventBus bus;
    LibTorrentEngine engine(bus);

    bool paused_received = false;
    bus.subscribe([&](const tf::domain::TransferEvent& event) {
        if (event.transfer_id == "bt-002" && event.type == TransferEventType::Paused)
        {
            paused_received = true;
        }
    });

    Transfer transfer;
    transfer.id = "bt-002";
    engine.start(transfer);

    engine.pause("bt-002");

    EXPECT_EQ(*engine.status("bt-002"), TransferStatus::Paused);
    EXPECT_TRUE(paused_received);
}

TEST(BitTorrentEngineTest, ResumePublishesResumedEvent)
{
    InMemoryEventBus bus;
    LibTorrentEngine engine(bus);

    bool resumed_received = false;
    bus.subscribe([&](const tf::domain::TransferEvent& event) {
        if (event.transfer_id == "bt-003" && event.type == TransferEventType::Resumed)
        {
            resumed_received = true;
        }
    });

    Transfer transfer;
    transfer.id = "bt-003";
    engine.start(transfer);
    engine.pause("bt-003");

    engine.resume("bt-003");

    EXPECT_EQ(*engine.status("bt-003"), TransferStatus::Running);
    EXPECT_TRUE(resumed_received);
}

TEST(BitTorrentEngineTest, CancelPublishesRemovedEvent)
{
    InMemoryEventBus bus;
    LibTorrentEngine engine(bus);

    bool removed_received = false;
    bus.subscribe([&](const tf::domain::TransferEvent& event) {
        if (event.transfer_id == "bt-004" && event.type == TransferEventType::Removed)
        {
            removed_received = true;
        }
    });

    Transfer transfer;
    transfer.id = "bt-004";
    engine.start(transfer);

    engine.cancel("bt-004");

    EXPECT_EQ(*engine.status("bt-004"), TransferStatus::Failed);
    EXPECT_TRUE(removed_received);
}

namespace
{
// One engine that has a file and shares it, and another that downloads it.
class TorrentTransfer : public ::testing::Test
{
protected:
    void SetUp() override
    {
        std::ofstream(source.path / "shared.bin", std::ios::binary) << content;
        libtorrent::create_torrent torrent(libtorrent::list_files((source.path / "shared.bin").string()));
        libtorrent::set_piece_hashes(torrent, source.path.string());
        const auto encoded = torrent.generate_buf();
        std::ofstream(torrent_file, std::ios::binary).write(encoded.data(), static_cast<std::streamsize>(encoded.size()));

        seeder.start(transfer("seed", source.path));
        ASSERT_EQ(wait_for_end(seeder, "seed"), TransferStatus::Completed) << seeder.error("seed");
    }

    Transfer transfer(const std::string& id, const std::filesystem::path& destination)
    {
        Transfer result;
        result.id = id;
        result.source = torrent_file;
        result.destination = destination.string();
        return result;
    }

    TransferStatus download(LibTorrentEngine& engine)
    {
        engine.start(transfer("get", target.path));
        engine.connect_peer("get", "127.0.0.1", seeder.listen_port());
        poll_until(engine, [&] { seeder.poll(); return engine.status("get") != TransferStatus::Running; });
        return *engine.status("get");
    }

    const std::string content = random_bytes(2000000);
    TemporaryDirectory source, target, state, torrents;
    const std::string torrent_file = (torrents.path / "shared.torrent").string();
    InMemoryEventBus bus;
    LibTorrentEngine seeder{bus};
};
} // namespace

TEST_F(TorrentTransfer, DownloadsReportsCompletionAndSeeds)
{
    int completed = 0;
    bus.subscribe([&](const TransferEvent& event) {
        if (event.transfer_id == "get" && event.type == TransferEventType::Completed) ++completed;
    });
    LibTorrentEngine engine(bus, state.path);
    ASSERT_EQ(download(engine), TransferStatus::Completed) << engine.error("get");
    EXPECT_TRUE(read_file(target.path / "shared.bin") == content);
    EXPECT_DOUBLE_EQ(engine.stats("get")->progress, 1.0);
    EXPECT_EQ(engine.stats("get")->total_bytes, 2000000);
    EXPECT_TRUE(engine.seeding("get"));
    ASSERT_EQ(engine.files("get").size(), 1u);
    EXPECT_EQ(engine.files("get")[0].name, "shared.bin");
    for (int i = 0; i < 5; ++i) engine.poll();
    EXPECT_EQ(completed, 1);

    engine.stop_seeding("get");
    EXPECT_FALSE(engine.seeding("get"));
    EXPECT_FALSE(engine.should_resume_seeding("get"));
}

TEST_F(TorrentTransfer, DoesNotSeedWhenToldNotTo)
{
    LibTorrentEngine engine(bus, state.path);
    engine.set_limits("get", {.seed_on_complete = false});
    ASSERT_EQ(download(engine), TransferStatus::Completed) << engine.error("get");
    EXPECT_FALSE(engine.seeding("get"));
}

TEST_F(TorrentTransfer, ContinuesSeedingAfterRestart)
{
    {
        LibTorrentEngine engine(bus, state.path);
        ASSERT_EQ(download(engine), TransferStatus::Completed) << engine.error("get");
    }
    std::filesystem::remove(torrent_file);  // The saved state is enough
    LibTorrentEngine engine(bus, state.path);
    EXPECT_EQ(engine.files("get").size(), 1u);
    ASSERT_TRUE(engine.should_resume_seeding("get"));
    auto item = transfer("get", target.path);
    item.status = TransferStatus::Completed;
    int completed = 0;
    bus.subscribe([&](const TransferEvent& event) { if (event.type == TransferEventType::Completed) ++completed; });
    engine.start(item);
    EXPECT_TRUE(poll_until(engine, [&] { return engine.seeding("get"); }));
    EXPECT_EQ(completed, 0);  // Not reported a second time
}

TEST_F(TorrentTransfer, PausedTorrentStaysPaused)
{
    LibTorrentEngine engine(bus);
    engine.set_limits("get", {.max_download_rate = 100000});
    engine.start(transfer("get", target.path));
    engine.connect_peer("get", "127.0.0.1", seeder.listen_port());
    ASSERT_TRUE(poll_until(engine, [&] { return engine.stats("get")->downloaded_bytes > 0; }));
    engine.pause("get");
    for (int i = 0; i < 100; ++i) { engine.poll(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
    const auto bytes = engine.stats("get")->downloaded_bytes;
    for (int i = 0; i < 50; ++i) { engine.poll(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
    EXPECT_EQ(engine.status("get"), TransferStatus::Paused);
    EXPECT_EQ(engine.stats("get")->downloaded_bytes, bytes);
    EXPECT_EQ(engine.stats("get")->state, "paused");
}

TEST_F(TorrentTransfer, RemovesOnlyItsOwnData)
{
    std::ofstream(target.path / "other.txt") << "keep";
    LibTorrentEngine engine(bus, state.path);
    ASSERT_EQ(download(engine), TransferStatus::Completed) << engine.error("get");
    engine.stop_seeding("get");
    engine.poll();
    ASSERT_TRUE(engine.remove_data(transfer("get", target.path)));
    ASSERT_TRUE(poll_until(engine, [&] { return !std::filesystem::exists(target.path / "shared.bin"); }));
    EXPECT_TRUE(std::filesystem::exists(target.path / "other.txt"));
}

TEST_F(TorrentTransfer, LoadsTorrentFromWebLink)
{
    const auto encoded = read_file(torrent_file);
    HttpServer server([&](const Request&) { return Response{200, encoded}; });
    LibTorrentEngine engine(bus);
    auto item = transfer("get", target.path);
    item.source = server.url("/shared.torrent");
    engine.start(item);
    ASSERT_TRUE(poll_until(engine, [&] { return !engine.files("get").empty(); })) << engine.error("get");
    engine.connect_peer("get", "127.0.0.1", seeder.listen_port());
    ASSERT_EQ(wait_for_end(engine, "get"), TransferStatus::Completed) << engine.error("get");
    EXPECT_TRUE(read_file(target.path / "shared.bin") == content);
}

TEST(BitTorrentEngineTest, ExplainsUnusableTorrents)
{
    InMemoryEventBus bus;
    LibTorrentEngine engine(bus);
    Transfer transfer;
    transfer.id = "bad";
    transfer.destination = "/tmp";
    for (const auto* source : {"/nonexistent/file.torrent", "magnet:?xt=urn:btih:nonsense"})
    {
        transfer.source = source;
        engine.start(transfer);
        ASSERT_EQ(wait_for_end(engine, "bad"), TransferStatus::Failed) << source;
        EXPECT_NE(engine.error("bad").find("Cannot open torrent"), std::string::npos);
    }
}
