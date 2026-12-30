#include <gtest/gtest.h>

#include "../src/application/event_bus.hpp"
#include "../src/domain/transfer.hpp"
#include "../src/domain/user_settings.hpp"
#include "../src/infrastructure/engines/libtorrent_engine.hpp"
#include "../src/infrastructure/events/in_memory_event_bus.hpp"
#include "engine_test_support.hpp"

#include <libtorrent/create_torrent.hpp>
#include <cstring>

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

TEST_F(TorrentTransfer, StopsSeedingOnceTheRatioIsReached)
{
    LibTorrentEngine engine(bus, state.path);
    ASSERT_EQ(download(engine), TransferStatus::Completed) << engine.error("get");
    engine.set_limits("get", {.seed_ratio_limit = 0.5});  // Set while it is seeding
    for (int i = 0; i < 5; ++i) engine.poll();
    EXPECT_TRUE(engine.seeding("get")) << "nothing was uploaded yet";

    TemporaryDirectory other;
    LibTorrentEngine leecher(bus);
    leecher.start(transfer("take", other.path));
    leecher.connect_peer("take", "127.0.0.1", engine.listen_port());
    EXPECT_TRUE(poll_until(engine, [&] { leecher.poll(); return !engine.seeding("get"); }));
    EXPECT_GE(engine.stats("get")->uploaded_bytes, 1000000);
    EXPECT_EQ(engine.status("get"), TransferStatus::Completed);
    EXPECT_FALSE(engine.should_resume_seeding("get"));
    EXPECT_TRUE(read_file(target.path / "shared.bin") == content);
}

TEST_F(TorrentTransfer, StopsSeedingWhenThatIsTurnedOff)
{
    {
        LibTorrentEngine engine(bus, state.path);
        ASSERT_EQ(download(engine), TransferStatus::Completed) << engine.error("get");
        ASSERT_TRUE(engine.should_resume_seeding("get"));
    }
    // Turned off while the server was stopped
    auto item = transfer("get", target.path);
    item.status = TransferStatus::Completed;
    {
        LibTorrentEngine engine(bus, state.path);
        engine.set_limits("get", {.seed_on_complete = false});
        engine.start(item);
        EXPECT_EQ(wait_for_end(engine, "get"), TransferStatus::Completed);
        EXPECT_FALSE(engine.seeding("get"));
        EXPECT_FALSE(engine.should_resume_seeding("get"));
    }
    // Turned off while it is seeding
    LibTorrentEngine engine(bus, state.path);
    engine.start(item);
    ASSERT_TRUE(poll_until(engine, [&] { return engine.seeding("get"); }));
    engine.set_limits("get", {.seed_on_complete = false});
    engine.poll();
    EXPECT_FALSE(engine.seeding("get"));
    EXPECT_FALSE(engine.should_resume_seeding("get"));
    EXPECT_TRUE(read_file(target.path / "shared.bin") == content);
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

TEST_F(TorrentTransfer, SaysThatATorrentWasAddedTwice)
{
    LibTorrentEngine engine(bus);
    engine.start(transfer("get", target.path));
    engine.start(transfer("again", target.path));
    ASSERT_EQ(wait_for_end(engine, "again"), TransferStatus::Failed);
    EXPECT_EQ(engine.error("again"), "This torrent is already in the transfer list");
    EXPECT_NE(engine.status("get"), TransferStatus::Failed);
    engine.forget(transfer("again", target.path));  // Leaves the first one alone
    engine.poll();
    EXPECT_EQ(engine.status("get"), TransferStatus::Running);
    EXPECT_EQ(engine.files("get").size(), 1u);
}

TEST_F(TorrentTransfer, CanBeDownloadedAgainAfterSeeding)
{
    LibTorrentEngine engine(bus, state.path);
    ASSERT_EQ(download(engine), TransferStatus::Completed) << engine.error("get");
    engine.start(transfer("early", target.path));
    EXPECT_EQ(wait_for_end(engine, "early"), TransferStatus::Failed);  // Still seeding
    engine.stop_seeding("get");
    std::filesystem::remove(target.path / "shared.bin");

    engine.start(transfer("again", target.path));
    engine.connect_peer("again", "127.0.0.1", seeder.listen_port());
    poll_until(engine, [&] { seeder.poll(); return engine.status("again") != TransferStatus::Running; });
    EXPECT_EQ(engine.status("again"), TransferStatus::Completed) << engine.error("again");
    EXPECT_TRUE(read_file(target.path / "shared.bin") == content);
    EXPECT_EQ(engine.files("get").size(), 1u);  // The first one is still known
}

TEST_F(TorrentTransfer, KnowsLinksAndFilesOfTheSameTorrent)
{
    LibTorrentEngine engine(bus);
    auto item = transfer("", target.path);
    const auto id = engine.torrent_id(item);
    EXPECT_EQ(id.size(), 40u);
    engine.start(transfer("get", target.path));
    EXPECT_EQ(engine.torrent_id(transfer("get", target.path)), id);
    item.source = "magnet:?xt=urn:btih:" + id + "&dn=Other%20name";
    EXPECT_EQ(engine.torrent_id(item), id);
    item.source = "magnet:?xt=urn:btih:" + std::string(40, '1');
    EXPECT_NE(engine.torrent_id(item), id);
    for (const auto* unknown : {"https://example.com/a.torrent", "/nonexistent/a.torrent", "magnet:?dn=x"})
    {
        item.source = unknown;
        EXPECT_EQ(engine.torrent_id(item), "") << unknown;
    }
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

// Anyone can make a torrent that lists the files of others.
TEST_F(TorrentTransfer, NeverReplacesOrDeletesFilesThatItDidNotDownload)
{
    std::ofstream(target.path / "shared.bin") << "from someone else";
    LibTorrentEngine engine(bus, state.path);
    const auto item = transfer("get", target.path);
    EXPECT_FALSE(engine.remove_data(item)) << "not started yet";
    EXPECT_EQ(download(engine), TransferStatus::Failed);
    EXPECT_NE(engine.error("get").find("shared.bin"), std::string::npos) << engine.error("get");
    EXPECT_FALSE(engine.remove_data(item));
    EXPECT_TRUE(read_file(target.path / "shared.bin") == "from someone else");

    // Of a magnet link the names are only known later.
    auto magnet = transfer("magnet", target.path);
    magnet.source = "magnet:?xt=urn:btih:" + engine.torrent_id(item) + "&x.pe=127.0.0.1:" + std::to_string(seeder.listen_port());
    engine.start(magnet);
    EXPECT_EQ(wait_for_end(engine, "magnet"), TransferStatus::Failed);
    EXPECT_NE(engine.error("magnet").find("shared.bin"), std::string::npos) << engine.error("magnet");
    EXPECT_TRUE(read_file(target.path / "shared.bin") == "from someone else");
    std::filesystem::remove(target.path / "shared.bin");
    EXPECT_TRUE(engine.remove_data(item)) << "nothing in the way";
}

TEST_F(TorrentTransfer, IsDeletedWhereItWasMovedTo)
{
    LibTorrentEngine engine(bus, state.path);
    ASSERT_EQ(download(engine), TransferStatus::Completed) << engine.error("get");
    engine.release("get");
    EXPECT_TRUE(engine.seeding("get")) << "still in use";
    engine.stop_seeding("get");
    for (int i = 0; i < 20; ++i) { engine.poll(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
    engine.release("get");
    EXPECT_FALSE(engine.status("get").has_value());
    ASSERT_EQ(engine.files("get").size(), 1u);  // From its saved state
    EXPECT_EQ(engine.files("get")[0].progress, 1.0);
    EXPECT_NE(engine.files("get")[0].priority, 0);

    TemporaryDirectory other;
    std::filesystem::rename(target.path / "shared.bin", other.path / "shared.bin");
    std::ofstream(target.path / "shared.bin") << "something else";
    auto item = transfer("get", other.path);
    item.status = TransferStatus::Completed;
    ASSERT_TRUE(engine.remove_data(item));
    EXPECT_TRUE(poll_until(engine, [&] { return !std::filesystem::exists(other.path / "shared.bin"); }));
    EXPECT_EQ(read_file(target.path / "shared.bin"), "something else");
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

namespace
{
// A SOCKS5 proxy for TCP that counts its connections.
class SocksProxy
{
public:
    SocksProxy() : socket_(listen_on_loopback(port)), thread_([this] {
        for (int client; (client = ::accept(socket_, nullptr, nullptr)) >= 0;)
        {
            std::lock_guard lock(mutex_);
            open_.push_back(client);
            workers_.emplace_back([this, client] { serve(client); });
        }
    }) {}
    ~SocksProxy()
    {
        ::shutdown(socket_, SHUT_RDWR);
        thread_.join();
        {
            std::lock_guard lock(mutex_);
            for (const int descriptor : open_) ::shutdown(descriptor, SHUT_RDWR);
        }
        for (auto& worker : workers_) worker.join();
        for (const int descriptor : open_) ::close(descriptor);
        ::close(socket_);
    }
    std::uint16_t port{0};
    std::atomic<int> connections{0};

private:
    static bool read(int descriptor, unsigned char* data, std::size_t size)
    {
        return ::recv(descriptor, data, size, MSG_WAITALL) == static_cast<ssize_t>(size);
    }
    static void copy(int from, int to)
    {
        char data[16384];
        for (ssize_t size; (size = ::recv(from, data, sizeof data, 0)) > 0;)
            if (::send(to, data, static_cast<std::size_t>(size), MSG_NOSIGNAL) != size) break;
        ::shutdown(to, SHUT_RDWR);
        ::shutdown(from, SHUT_RDWR);
    }
    void serve(int client)
    {
        unsigned char data[300];
        if (!read(client, data, 2) || !read(client, data + 2, data[1])) return;
        (void)::send(client, "\x05\x00", 2, MSG_NOSIGNAL);
        if (!read(client, data, 4)) return;
        const bool connect = data[1] == 1;
        sockaddr_in target{};
        target.sin_family = AF_INET;
        if (data[3] == 1) { if (!read(client, data, 4)) return; std::memcpy(&target.sin_addr, data, 4); }
        else if (data[3] == 3)
        {
            if (!read(client, data, 1) || !read(client, data + 1, data[0])) return;
            if (::inet_pton(AF_INET, std::string(reinterpret_cast<char*>(data + 1), data[0]).c_str(), &target.sin_addr) != 1) return;
        }
        else return;
        if (!read(client, data, 2)) return;
        std::memcpy(&target.sin_port, data, 2);
        unsigned char reply[10]{5, static_cast<unsigned char>(connect ? 0 : 7), 0, 1};
        const int server = connect ? ::socket(AF_INET, SOCK_STREAM, 0) : -1;
        if (connect && ::connect(server, reinterpret_cast<sockaddr*>(&target), sizeof target) != 0) reply[1] = 5;
        if (server >= 0) { std::lock_guard lock(mutex_); open_.push_back(server); }
        (void)::send(client, reply, sizeof reply, MSG_NOSIGNAL);
        if (reply[1]) { ::shutdown(client, SHUT_RDWR); return; }
        ++connections;
        std::thread back([&] { copy(server, client); });
        copy(client, server);
        back.join();
    }
    std::mutex mutex_;
    std::vector<int> open_;
    std::vector<std::thread> workers_;
    int socket_;
    std::thread thread_;
};
} // namespace

TEST_F(TorrentTransfer, GoesThroughTheProxyOnly)
{
    SocksProxy proxy;
    const auto encoded = read_file(torrent_file);
    std::atomic<int> direct{0};
    HttpServer server([&](const Request&) { ++direct; return Response{200, encoded}; });
    LibTorrentEngine engine(bus, {}, {.proxy_host = "127.0.0.1", .proxy_port = proxy.port});
    auto item = transfer("get", target.path);
    item.source = server.url("/shared.torrent");  // Its link must use the proxy as well
    engine.start(item);
    ASSERT_TRUE(poll_until(engine, [&] { return !engine.files("get").empty(); })) << engine.error("get");
    EXPECT_EQ(direct, 1);
    EXPECT_GE(proxy.connections, 1);
    const int before = proxy.connections;
    engine.connect_peer("get", "127.0.0.1", seeder.listen_port());
    ASSERT_EQ(wait_for_end(engine, "get"), TransferStatus::Completed) << engine.error("get");
    EXPECT_TRUE(read_file(target.path / "shared.bin") == content);
    EXPECT_GT(proxy.connections, before);
}

TEST_F(TorrentTransfer, DoesNotGoAroundAMissingProxyOrInterface)
{
    std::uint16_t unused = 0;
    ::close(listen_on_loopback(unused));
    std::atomic<int> direct{0};
    HttpServer server([&](const Request&) { ++direct; return Response{200, ""}; });
    for (const auto& network : {TorrentNetwork{.proxy_host = "127.0.0.1", .proxy_port = unused}, TorrentNetwork{.network_interface = "missing0"}})
    {
        LibTorrentEngine engine(bus, {}, network);
        engine.start(transfer("get", target.path));
        engine.connect_peer("get", "127.0.0.1", seeder.listen_port());
        EXPECT_FALSE(poll_until(engine, [&] { seeder.poll(); return engine.stats("get")->downloaded_bytes > 0; }, std::chrono::seconds(4)))
            << network.network_interface;
        auto link = transfer("link", target.path);
        link.source = server.url("/shared.torrent");
        engine.start(link);
        EXPECT_EQ(wait_for_end(engine, "link"), TransferStatus::Failed);
        EXPECT_EQ(direct, 0) << network.network_interface;

        engine.configure_network({});  // Back to normal, without a restart
        poll_until(engine, [&] {
            engine.connect_peer("get", "127.0.0.1", seeder.listen_port());
            seeder.poll();
            return engine.status("get") == TransferStatus::Completed;
        });
        EXPECT_EQ(engine.status("get"), TransferStatus::Completed) << network.network_interface;
        engine.stop_seeding("get");
        std::filesystem::remove(target.path / "shared.bin");
    }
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
