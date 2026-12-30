#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <stdlib.h>

#include "application/transfer_scheduler.hpp"
#include "application/default_transfer_manager.hpp"
#include "application/in_memory_queue_manager.hpp"
#include "application/bittorrent_engine.hpp"
#include "application/fetcher_engine.hpp"
#include "application/youtube_engine.hpp"
#include "application/ed2k_engine.hpp"
#include "application/event_bus.hpp"
#include "infrastructure/events/in_memory_event_bus.hpp"
#include "infrastructure/persistence/schema_manager.hpp"
#include "infrastructure/persistence/sqlite_database.hpp"
#include "infrastructure/persistence/sqlite_transfer_repository.hpp"
#include "infrastructure/persistence/sqlite_stats_repository.hpp"
#include "infrastructure/persistence/sqlite_transfer_settings_repository.hpp"

using namespace tf::domain;
using namespace tf::application;
using namespace tf::infrastructure::events;

namespace
{

// Simple in-memory engine implementations for testing the scheduler.

class MockBitTorrentEngine final : public BitTorrentEngine
{
public:
    explicit MockBitTorrentEngine(EventBus& bus) : event_bus_(bus) {}

    void start(const Transfer& transfer) override
    {
        statuses_[transfer.id] = TransferStatus::Running;
        event_bus_.publish({transfer.id, TransferEventType::Started, std::chrono::system_clock::now()});
    }
    void pause(const std::string& id) override { if (statuses_.count(id)) statuses_[id] = TransferStatus::Paused; }
    void resume(const std::string& id) override { if (statuses_.count(id)) statuses_[id] = TransferStatus::Running; }
    void cancel(const std::string& id) override { statuses_.erase(id); }
    std::string torrent_id(const Transfer& transfer) override { return transfer.source.substr(0, transfer.source.find('&')); }
    std::optional<TransferStatus> status(const std::string& id) override
    {
        auto it = statuses_.find(id);
        return it != statuses_.end() ? std::optional(it->second) : std::nullopt;
    }
private:
    EventBus& event_bus_;
    std::unordered_map<std::string, TransferStatus> statuses_;
};

class MockFetcherEngine : public FetcherEngine
{
public:
    explicit MockFetcherEngine(EventBus& bus) : event_bus_(bus) {}

    void start(const Transfer& transfer) override
    {
        statuses_[transfer.id] = TransferStatus::Running;
        event_bus_.publish({transfer.id, TransferEventType::Started, std::chrono::system_clock::now()});
    }
    void pause(const std::string& id) override { if (statuses_.count(id)) statuses_[id] = TransferStatus::Paused; }
    void resume(const std::string& id) override { if (statuses_.count(id)) statuses_[id] = TransferStatus::Running; }
    void cancel(const std::string& id) override { statuses_.erase(id); }
    std::optional<TransferStatus> status(const std::string& id) override
    {
        auto it = statuses_.find(id);
        return it != statuses_.end() ? std::optional(it->second) : std::nullopt;
    }
private:
    EventBus& event_bus_;
    std::unordered_map<std::string, TransferStatus> statuses_;
};

class MockYouTubeEngine final : public YouTubeEngine
{
public:
    explicit MockYouTubeEngine(EventBus& bus) : event_bus_(bus) {}

    void start(const Transfer& transfer) override
    {
        statuses_[transfer.id] = TransferStatus::Running;
        event_bus_.publish({transfer.id, TransferEventType::Started, std::chrono::system_clock::now()});
    }
    void pause(const std::string& id) override { if (statuses_.count(id)) statuses_[id] = TransferStatus::Paused; }
    void resume(const std::string& id) override { if (statuses_.count(id)) statuses_[id] = TransferStatus::Running; }
    void cancel(const std::string& id) override { statuses_.erase(id); }
    std::optional<TransferStatus> status(const std::string& id) override
    {
        auto it = statuses_.find(id);
        return it != statuses_.end() ? std::optional(it->second) : std::nullopt;
    }
private:
    EventBus& event_bus_;
    std::unordered_map<std::string, TransferStatus> statuses_;
};

class MockEd2kEngine final : public Ed2kEngine
{
public:
    explicit MockEd2kEngine(EventBus& bus) : event_bus_(bus) {}

    void start(const Transfer& transfer) override
    {
        statuses_[transfer.id] = TransferStatus::Running;
        event_bus_.publish({transfer.id, TransferEventType::Started, std::chrono::system_clock::now()});
    }
    void pause(const std::string& id) override { if (statuses_.count(id)) statuses_[id] = TransferStatus::Paused; }
    void resume(const std::string& id) override { if (statuses_.count(id)) statuses_[id] = TransferStatus::Running; }
    void cancel(const std::string& id) override { statuses_.erase(id); }
    std::optional<TransferStatus> status(const std::string& id) override
    {
        auto it = statuses_.find(id);
        return it != statuses_.end() ? std::optional(it->second) : std::nullopt;
    }
private:
    EventBus& event_bus_;
    std::unordered_map<std::string, TransferStatus> statuses_;
};

} // namespace

TEST(TransferScheduler, ReturnsEngineStatsForActiveTransfers)
{
    class StatsFetcher final : public MockFetcherEngine
    {
    public:
        using MockFetcherEngine::MockFetcherEngine;

        std::optional<TransferStats> stats(const std::string& id) override
        {
            if (!status(id)) return std::nullopt;
            TransferStats result;
            result.progress = 0.5;
            result.total_bytes = 2048;
            result.downloaded_bytes = 1024;
            result.download_rate = 256.0;
            result.eta_seconds = 4.0;
            result.state = "downloading";
            return result;
        }
    };

    InMemoryEventBus bus;
    StatsFetcher fetcher(bus);

    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);
    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);

    TransferScheduler scheduler(queue, manager, bus, nullptr, &fetcher, nullptr, nullptr);

    EXPECT_FALSE(scheduler.get_stats("missing").has_value());
    EXPECT_TRUE(scheduler.get_all_stats().empty());

    Transfer transfer;
    transfer.id = "stats-fetch";
    transfer.source = "https://example.com/archive.zip";
    transfer.destination = "/downloads";
    queue.enqueue(transfer);
    ASSERT_TRUE(scheduler.dispatch_next());

    auto stats = scheduler.get_stats(transfer.id);
    ASSERT_TRUE(stats.has_value());
    EXPECT_DOUBLE_EQ(stats->progress, 0.5);
    EXPECT_EQ(stats->total_bytes, 2048);
    EXPECT_EQ(stats->downloaded_bytes, 1024);
    EXPECT_DOUBLE_EQ(stats->download_rate, 256.0);
    EXPECT_DOUBLE_EQ(stats->eta_seconds, 4.0);
    EXPECT_EQ(stats->state, "downloading");

    auto all = scheduler.get_all_stats();
    ASSERT_EQ(all.size(), 1u);
    EXPECT_EQ(all.at(transfer.id).downloaded_bytes, 1024);

    ASSERT_TRUE(scheduler.cancel(transfer.id));
    EXPECT_FALSE(scheduler.get_stats(transfer.id).has_value());
    EXPECT_TRUE(scheduler.get_all_stats().empty());
}

TEST(TransferScheduler, DispatchesMagnetToBitTorrentEngine)
{
    InMemoryEventBus bus;
    MockBitTorrentEngine bt(bus);
    MockFetcherEngine fetcher(bus);
    MockYouTubeEngine yt(bus);
    MockEd2kEngine ed2k(bus);

    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);

    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);

    TransferScheduler scheduler(queue, manager, bus, &bt, &fetcher, &yt, &ed2k);

    Transfer transfer;
    transfer.id = "sched-001";
    transfer.owner_user_id = "user-1";
    transfer.source = "magnet:?xt=urn:btih:abc123";
    transfer.destination = "/downloads";
    queue.enqueue(transfer);

    bool dispatched = scheduler.dispatch_next();

    EXPECT_TRUE(dispatched);
    EXPECT_EQ(scheduler.active_count(), 1u);
    auto status = bt.status("sched-001");
    ASSERT_TRUE(status.has_value());
    EXPECT_EQ(*status, TransferStatus::Running);
}

TEST(TransferScheduler, DispatchesHttpToFetcherEngine)
{
    InMemoryEventBus bus;
    MockBitTorrentEngine bt(bus);
    MockFetcherEngine fetcher(bus);
    MockYouTubeEngine yt(bus);
    MockEd2kEngine ed2k(bus);

    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);

    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);

    TransferScheduler scheduler(queue, manager, bus, &bt, &fetcher, &yt, &ed2k);

    Transfer transfer;
    transfer.id = "sched-002";
    transfer.source = "https://example.com/file.zip";
    transfer.destination = "/downloads";
    queue.enqueue(transfer);

    bool dispatched = scheduler.dispatch_next();

    EXPECT_TRUE(dispatched);
    auto status = fetcher.status("sched-002");
    ASSERT_TRUE(status.has_value());
    EXPECT_EQ(*status, TransferStatus::Running);
}

TEST(TransferScheduler, FindsTheSameTorrentUnlessItEnded)
{
    InMemoryEventBus bus;
    MockBitTorrentEngine bt(bus);
    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);
    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);
    TransferScheduler scheduler(queue, manager, bus, &bt, nullptr, nullptr, nullptr);

    Transfer transfer;
    transfer.id = "same-001";
    transfer.owner_user_id = "user-1";
    transfer.source = "magnet:?xt=urn:btih:abc123&dn=One";
    transfer.destination = "/downloads";
    const std::string again = "magnet:?xt=urn:btih:abc123&dn=Two";
    for (const auto status : {TransferStatus::Queued, TransferStatus::Running, TransferStatus::Paused})
    {
        transfer.status = status;
        repo.save(transfer);
        const auto same = scheduler.same_torrent(again);
        ASSERT_TRUE(same);
        EXPECT_EQ(same->id, transfer.id);
    }
    EXPECT_FALSE(scheduler.same_torrent("magnet:?xt=urn:btih:def456"));
    EXPECT_FALSE(scheduler.same_torrent("https://example.com/file.zip"));
    for (const auto status : {TransferStatus::Completed, TransferStatus::Failed})
    {
        transfer.status = status;
        repo.save(transfer);
        EXPECT_FALSE(scheduler.same_torrent(again));
    }
}

TEST(TransferScheduler, DispatchesYoutubeToYouTubeEngine)
{
    InMemoryEventBus bus;
    MockBitTorrentEngine bt(bus);
    MockFetcherEngine fetcher(bus);
    MockYouTubeEngine yt(bus);
    MockEd2kEngine ed2k(bus);

    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);

    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);

    TransferScheduler scheduler(queue, manager, bus, &bt, &fetcher, &yt, &ed2k);

    Transfer transfer;
    transfer.id = "sched-003";
    transfer.source = "https://www.youtube.com/watch?v=abc123";
    transfer.destination = "/downloads";
    queue.enqueue(transfer);

    bool dispatched = scheduler.dispatch_next();

    EXPECT_TRUE(dispatched);
    auto status = yt.status("sched-003");
    ASSERT_TRUE(status.has_value());
    EXPECT_EQ(*status, TransferStatus::Running);
}

TEST(TransferScheduler, DispatchesEd2kToEd2kEngine)
{
    InMemoryEventBus bus;
    MockBitTorrentEngine bt(bus);
    MockFetcherEngine fetcher(bus);
    MockYouTubeEngine yt(bus);
    MockEd2kEngine ed2k(bus);

    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);

    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);

    TransferScheduler scheduler(queue, manager, bus, &bt, &fetcher, &yt, &ed2k);

    Transfer transfer;
    transfer.id = "sched-004";
    transfer.source = "ed2k://|file|test.mp4|1024|abc123|/";
    transfer.destination = "/downloads";
    queue.enqueue(transfer);

    bool dispatched = scheduler.dispatch_next();

    EXPECT_TRUE(dispatched);
    auto status = ed2k.status("sched-004");
    ASSERT_TRUE(status.has_value());
    EXPECT_EQ(*status, TransferStatus::Running);
}

TEST(TransferScheduler, ReturnsFalseOnEmptyQueue)
{
    InMemoryEventBus bus;
    MockBitTorrentEngine bt(bus);
    MockFetcherEngine fetcher(bus);
    MockYouTubeEngine yt(bus);
    MockEd2kEngine ed2k(bus);

    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);

    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);

    TransferScheduler scheduler(queue, manager, bus, &bt, &fetcher, &yt, &ed2k);

    EXPECT_FALSE(scheduler.dispatch_next());
    EXPECT_EQ(scheduler.active_count(), 0u);
}

TEST(TransferScheduler, PauseAndResumeThroughScheduler)
{
    InMemoryEventBus bus;
    MockBitTorrentEngine bt(bus);
    MockFetcherEngine fetcher(bus);
    MockYouTubeEngine yt(bus);
    MockEd2kEngine ed2k(bus);

    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);

    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);

    TransferScheduler scheduler(queue, manager, bus, &bt, &fetcher, &yt, &ed2k);

    Transfer transfer;
    transfer.id = "sched-005";
    transfer.source = "magnet:?xt=urn:btih:test";
    queue.enqueue(transfer);
    scheduler.dispatch_next();

    EXPECT_TRUE(scheduler.pause("sched-005"));
    auto paused = bt.status("sched-005");
    ASSERT_TRUE(paused.has_value());
    EXPECT_EQ(*paused, TransferStatus::Paused);

    EXPECT_TRUE(scheduler.resume("sched-005"));
    auto resumed = bt.status("sched-005");
    ASSERT_TRUE(resumed.has_value());
    EXPECT_EQ(*resumed, TransferStatus::Running);
}

TEST(TransferScheduler, CancelThroughScheduler)
{
    InMemoryEventBus bus;
    MockBitTorrentEngine bt(bus);
    MockFetcherEngine fetcher(bus);
    MockYouTubeEngine yt(bus);
    MockEd2kEngine ed2k(bus);

    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);

    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);

    TransferScheduler scheduler(queue, manager, bus, &bt, &fetcher, &yt, &ed2k);

    Transfer transfer;
    transfer.id = "sched-006";
    transfer.source = "magnet:?xt=urn:btih:test";
    queue.enqueue(transfer);
    scheduler.dispatch_next();

    EXPECT_TRUE(scheduler.cancel("sched-006"));
    EXPECT_EQ(scheduler.active_count(), 0u);
}

TEST(TransferScheduler, DispatchAllDrainsQueue)
{
    InMemoryEventBus bus;
    MockBitTorrentEngine bt(bus);
    MockFetcherEngine fetcher(bus);
    MockYouTubeEngine yt(bus);
    MockEd2kEngine ed2k(bus);

    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);

    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);

    TransferScheduler scheduler(queue, manager, bus, &bt, &fetcher, &yt, &ed2k);

    for (int i = 0; i < 5; ++i)
    {
        Transfer transfer;
        transfer.id = "sched-batch-" + std::to_string(i);
        transfer.source = "https://example.com/file" + std::to_string(i) + ".zip";
        queue.enqueue(transfer);
    }

    int count = scheduler.dispatch_all();

    EXPECT_EQ(count, 5);
    EXPECT_EQ(scheduler.active_count(), 5u);
    EXPECT_EQ(queue.size(), 0u);
}
TEST(ExtendedTransferActions, DequeuePreservesRecordAndRemovesQueuedItem)
{
    InMemoryEventBus bus;
    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);
    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);
    TransferScheduler scheduler(queue, manager, bus, nullptr, nullptr, nullptr, nullptr);

    Transfer transfer;
    transfer.id = "dequeue-test";
    transfer.owner_user_id = "owner";
    transfer.source = "https://example.com/file.zip";
    manager.enqueue(transfer);

    ASSERT_EQ(queue.size(), 1u);
    EXPECT_TRUE(scheduler.dequeue(transfer.id));
    EXPECT_EQ(queue.size(), 0u);
    EXPECT_EQ(scheduler.active_count(), 0u);
    ASSERT_TRUE(repo.find_by_id(transfer.id));
    EXPECT_EQ(repo.find_by_id(transfer.id)->status, TransferStatus::Paused);
    EXPECT_FALSE(scheduler.dispatch_next());
    EXPECT_FALSE(scheduler.dequeue(transfer.id));
}

TEST(ExtendedTransferActions, ForceStopSetsFailedAndRemovesActiveEngine)
{
    InMemoryEventBus bus;
    MockFetcherEngine fetcher(bus);
    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);
    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);
    TransferScheduler scheduler(queue, manager, bus, nullptr, &fetcher, nullptr, nullptr);

    Transfer transfer;
    transfer.id = "force-stop-test";
    transfer.source = "https://example.com/file.zip";
    manager.enqueue(transfer);
    ASSERT_TRUE(scheduler.dispatch_next());
    ASSERT_EQ(scheduler.active_count(), 1u);

    EXPECT_TRUE(scheduler.force_stop(transfer.id));
    EXPECT_EQ(scheduler.active_count(), 0u);
    EXPECT_FALSE(fetcher.status(transfer.id).has_value());
    ASSERT_TRUE(repo.find_by_id(transfer.id));
    EXPECT_EQ(repo.find_by_id(transfer.id)->status, TransferStatus::Failed);
    EXPECT_FALSE(scheduler.force_stop(transfer.id));
}

TEST(ExtendedTransferActions, RestartResetsProgressAndRequeuesForDispatch)
{
    InMemoryEventBus bus;
    MockFetcherEngine fetcher(bus);
    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);
    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);
    TransferScheduler scheduler(queue, manager, bus, nullptr, &fetcher, nullptr, nullptr);

    Transfer transfer;
    transfer.id = "restart-test";
    transfer.source = "https://example.com/file.zip";
    transfer.status = TransferStatus::Failed;
    transfer.total_bytes = 123456;
    transfer.error_message = "Previous failure";
    repo.save(transfer);

    ASSERT_TRUE(scheduler.restart(transfer.id));
    ASSERT_TRUE(repo.find_by_id(transfer.id));
    EXPECT_EQ(repo.find_by_id(transfer.id)->status, TransferStatus::Queued);
    EXPECT_EQ(repo.find_by_id(transfer.id)->total_bytes, 0);
    EXPECT_TRUE(repo.find_by_id(transfer.id)->error_message.empty());
    EXPECT_EQ(queue.size(), 1u);
    EXPECT_TRUE(scheduler.dispatch_next());
    EXPECT_EQ(scheduler.active_count(), 1u);
    EXPECT_EQ(repo.find_by_id(transfer.id)->status, TransferStatus::Running);
    EXPECT_FALSE(scheduler.restart("missing-transfer"));
}

TEST(ExtendedTransferActions, ErrorMessagePersistsAcrossRepositoryOperations)
{
    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);

    Transfer transfer;
    transfer.id = "error-persistence-test";
    transfer.error_message = "Force stopped";
    repo.save(transfer);

    auto loaded = repo.find_by_id(transfer.id);
    ASSERT_TRUE(loaded);
    EXPECT_EQ(loaded->error_message, "Force stopped");
    repo.update_status(transfer.id, TransferStatus::Failed);
    loaded = repo.find_by_id(transfer.id);
    ASSERT_TRUE(loaded);
    EXPECT_EQ(loaded->error_message, "Force stopped");
}


TEST(ExtendedTransferActions, RemoveDataDeletesOnlyVerifiedFetcherOutput)
{
    class OutputFetcher final : public MockFetcherEngine
    {
    public:
        using MockFetcherEngine::MockFetcherEngine;
        std::unordered_map<std::string, std::string> paths;
        std::optional<std::string> output_path(const std::string& id) override
        {
            const auto it = paths.find(id);
            if (it == paths.end()) return std::nullopt;
            return it->second;
        }
    };

    InMemoryEventBus bus;
    OutputFetcher fetcher(bus);
    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);
    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);
    TransferScheduler scheduler(queue, manager, bus, nullptr, &fetcher, nullptr, nullptr);

    const auto root = std::filesystem::temp_directory_path() / "tf-extended-removal-test";
    std::filesystem::create_directories(root);
    const auto owned = root / "owned.bin";
    const auto unrelated = root / "unrelated.bin";
    { std::ofstream file(owned); file << "owned"; }
    { std::ofstream file(unrelated); file << "unrelated"; }

    Transfer transfer;
    transfer.id = "owned-fetch";
    transfer.source = "https://example.com/owned.bin";
    transfer.destination = root.string();
    repo.save(transfer);
    fetcher.paths[transfer.id] = owned.string();

    EXPECT_TRUE(scheduler.remove_data(transfer.id));
    EXPECT_FALSE(std::filesystem::exists(owned));
    EXPECT_TRUE(std::filesystem::exists(unrelated));
    EXPECT_TRUE(repo.find_by_id(transfer.id).has_value());

    EXPECT_FALSE(scheduler.remove_data(transfer.id));
    EXPECT_FALSE(scheduler.remove_data("unknown"));
    std::filesystem::remove_all(root);
}

TEST(ExtendedTransferActions, RemoveDataRejectsSharedOutputsAndSymlinks)
{
    class OutputFetcher final : public MockFetcherEngine
    {
    public:
        using MockFetcherEngine::MockFetcherEngine;
        std::unordered_map<std::string, std::string> paths;
        std::optional<std::string> output_path(const std::string& id) override
        {
            auto it = paths.find(id);
            return it == paths.end() ? std::nullopt : std::optional(it->second);
        }
    };

    InMemoryEventBus bus;
    OutputFetcher fetcher(bus);
    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);
    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);
    TransferScheduler scheduler(queue, manager, bus, nullptr, &fetcher, nullptr, nullptr);

    const auto root = std::filesystem::temp_directory_path() / "tf-extended-ownership-test";
    std::filesystem::create_directories(root);
    const auto shared = root / "shared.bin";
    const auto link = root / "linked.bin";
    { std::ofstream file(shared); file << "shared"; }
    std::error_code ec;
    std::filesystem::create_symlink(shared, link, ec);
    ASSERT_FALSE(ec);

    Transfer first;
    first.id = "first";
    first.source = "https://example.com/shared.bin";
    repo.save(first);
    Transfer second = first;
    second.id = "second";
    repo.save(second);

    fetcher.paths[first.id] = shared.string();
    fetcher.paths[second.id] = shared.string();
    EXPECT_FALSE(scheduler.remove_data(first.id));
    EXPECT_TRUE(std::filesystem::exists(shared));

    fetcher.paths[second.id] = link.string();
    EXPECT_FALSE(scheduler.remove_data(second.id));
    EXPECT_TRUE(std::filesystem::exists(shared));

    std::filesystem::remove_all(root);
}

TEST(TransferScheduler, PollRecordsStatsSnapshot)
{
    class StatsFetcher final : public MockFetcherEngine
    {
    public:
        using MockFetcherEngine::MockFetcherEngine;

        std::optional<TransferStats> stats(const std::string& id) override
        {
            if (!status(id)) return std::nullopt;
            TransferStats value;
            value.downloaded_bytes = finished ? 10000 : 4096;
            value.uploaded_bytes = 256;
            value.download_rate = 100;
            value.num_seeds = 2;
            value.num_peers = 4;
            return value;
        }

        std::optional<TransferStatus> status(const std::string& id) override
        {
            return finished ? std::optional(TransferStatus::Completed) : MockFetcherEngine::status(id);
        }

        bool finished{false};
    };

    InMemoryEventBus bus;
    StatsFetcher fetcher(bus);
    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository transfers(db);
    tf::infrastructure::persistence::SqliteStatsRepository stats(db);
    InMemoryQueueManager queue;
    DefaultTransferManager manager(transfers, queue, bus);
    TransferScheduler scheduler(queue, manager, bus, nullptr, &fetcher, nullptr, nullptr);
    scheduler.configure_stats(stats, 300, 90);

    Transfer transfer;
    transfer.id = "snapshot-test";
    transfer.owner_user_id = "snapshot-user";
    transfer.source = "https://example.com/data.bin";
    transfer.destination = "/downloads";
    transfers.save(transfer);
    queue.enqueue(transfer);

    ASSERT_TRUE(scheduler.dispatch_next());
    scheduler.poll();

    const auto timeline = stats.transfer_timeline(transfer.id);
    ASSERT_EQ(timeline.size(), 1);
    EXPECT_EQ(timeline[0]["download_rate"].asDouble(), 100);
    EXPECT_EQ(timeline[0]["seeds"].asInt(), 2);
    EXPECT_EQ(timeline[0]["peers"].asInt(), 4);

    const auto totals = stats.user_totals_by_year("snapshot-user");
    ASSERT_EQ(totals.size(), 1);
    EXPECT_EQ(totals[0]["downloaded"].asInt64(), 4096);
    EXPECT_EQ(totals[0]["uploaded"].asInt64(), 256);

    scheduler.poll();
    EXPECT_EQ(stats.transfer_timeline(transfer.id).size(), 1);

    // What arrived after the last periodic sample is counted when it ends.
    fetcher.finished = true;
    scheduler.poll();
    scheduler.poll();
    EXPECT_EQ(stats.transfer_timeline(transfer.id).size(), 2);
    EXPECT_EQ(stats.user_totals_by_year("snapshot-user")[0]["downloaded"].asInt64(), 10000);
}

TEST(TransferLogger, CreatesFileAndReturnsLastTwoHundredLines)
{
    const auto directory = std::filesystem::temp_directory_path() /
        ("tf-transfer-log-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    {
        TransferLogger logger(directory);
        for (int i = 0; i < 205; ++i)
            logger.append("example-transfer", "Progress milestone " + std::to_string(i));

        EXPECT_TRUE(std::filesystem::exists(directory / "example-transfer.log"));
        const auto lines = logger.last_lines("example-transfer");
        ASSERT_EQ(lines.size(), 200u);
        EXPECT_NE(lines.front().find("Progress milestone 5"), std::string::npos);
        EXPECT_NE(lines.back().find("Progress milestone 204"), std::string::npos);
        EXPECT_TRUE(logger.log_path("../escape").empty());
    }
    std::filesystem::remove_all(directory);
}

TEST(TransferLogger, SchedulerRecordsStartedAndFailed)
{
    const auto directory = std::filesystem::temp_directory_path() /
        ("tf-scheduler-log-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    TransferLogger logger(directory);
    InMemoryEventBus bus;
    MockFetcherEngine fetcher(bus);
    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);
    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);
    TransferScheduler scheduler(queue, manager, bus, nullptr, &fetcher, nullptr, nullptr);
    scheduler.configure_logger(logger);

    Transfer transfer;
    transfer.id = "logged-transfer";
    transfer.source = "https://example.com/file.zip";
    manager.enqueue(transfer);
    ASSERT_TRUE(scheduler.dispatch_next());
    ASSERT_TRUE(scheduler.cancel(transfer.id));

    const auto lines = logger.last_lines(transfer.id);
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_NE(lines[0].find("transfer.started"), std::string::npos);
    EXPECT_NE(lines[1].find("Failed"), std::string::npos);
    std::filesystem::remove_all(directory);
}

TEST(TransferLogger, PollRecordsProgressMilestonesOnlyOnce)
{
    class ProgressFetcher final : public MockFetcherEngine
    {
    public:
        using MockFetcherEngine::MockFetcherEngine;
        double progress_value = 0.0;
        std::optional<TransferStats> stats(const std::string& id) override
        {
            if (!status(id)) return std::nullopt;
            TransferStats stats;
            stats.progress = progress_value;
            return stats;
        }
    };

    const auto directory = std::filesystem::temp_directory_path() /
        ("tf-progress-log-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    TransferLogger logger(directory);
    InMemoryEventBus bus;
    ProgressFetcher fetcher(bus);
    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);
    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);
    TransferScheduler scheduler(queue, manager, bus, nullptr, &fetcher, nullptr, nullptr);
    scheduler.configure_logger(logger);

    Transfer transfer;
    transfer.id = "progress-transfer";
    transfer.source = "https://example.com/progress.zip";
    manager.enqueue(transfer);
    ASSERT_TRUE(scheduler.dispatch_next());

    fetcher.progress_value = 0.25;
    scheduler.poll();
    scheduler.poll();
    fetcher.progress_value = 0.35;
    scheduler.poll();

    const auto lines = logger.last_lines(transfer.id);
    ASSERT_EQ(lines.size(), 4u);
    EXPECT_NE(lines[1].find("Progress: 10%"), std::string::npos);
    EXPECT_NE(lines[2].find("Progress: 20%"), std::string::npos);
    EXPECT_NE(lines[3].find("Progress: 30%"), std::string::npos);
    std::filesystem::remove_all(directory);
}


namespace
{
// A fetcher whose transfers end when the test says so.
class ControlledFetcher final : public FetcherEngine
{
public:
    void start(const Transfer& transfer) override { statuses[transfer.id] = TransferStatus::Running; started.push_back(transfer.id); }
    void pause(const std::string& id) override { statuses[id] = TransferStatus::Paused; }
    void resume(const std::string& id) override { statuses[id] = TransferStatus::Running; }
    void cancel(const std::string& id) override { statuses.erase(id); }
    std::optional<TransferStatus> status(const std::string& id) override
    {
        const auto it = statuses.find(id);
        return it == statuses.end() ? std::nullopt : std::optional(it->second);
    }
    std::string error(const std::string&) override { return "disk full"; }
    std::optional<std::string> output_path(const std::string& id) override { return "/files/" + id; }
    void set_limits(const std::string& id, const TransferLimits& value) override { limits[id] = value; }

    std::unordered_map<std::string, TransferStatus> statuses;
    std::unordered_map<std::string, TransferLimits> limits;
    std::vector<std::string> started;
};

class SchedulerPolicyTest : public ::testing::Test
{
protected:
    SchedulerPolicyTest()
    {
        tf::infrastructure::persistence::SchemaManager::initialize(db);
        scheduler.configure_settings(settings);
    }
    void add(const std::string& id, TransferStatus status = TransferStatus::Queued)
    {
        Transfer transfer;
        transfer.id = id;
        transfer.source = "https://example.com/" + id;
        transfer.status = status;
        if (status == TransferStatus::Queued) manager.enqueue(transfer);
        else repo.save(transfer);
    }
    TransferStatus status(const std::string& id) { return repo.find_by_id(id)->status; }

    InMemoryEventBus bus;
    ControlledFetcher fetcher;
    tf::infrastructure::persistence::SqliteDatabase db{":memory:"};
    tf::infrastructure::persistence::SqliteTransferRepository repo{db};
    tf::infrastructure::persistence::SqliteTransferSettingsRepository settings{db};
    InMemoryQueueManager queue;
    DefaultTransferManager manager{repo, queue, bus};
    TransferScheduler scheduler{queue, manager, bus, nullptr, &fetcher, nullptr, nullptr};
};
} // namespace

TEST_F(SchedulerPolicyTest, LimitsRunningTransfersAndStartsTheNextWhenOneEnds)
{
    scheduler.configure_policy({.max_concurrent = 2});
    for (const auto* id : {"a", "b", "c", "d"}) add(id);
    scheduler.poll();
    EXPECT_EQ(fetcher.started, (std::vector<std::string>{"a", "b"}));
    EXPECT_EQ(status("c"), TransferStatus::Queued);
    fetcher.statuses["a"] = TransferStatus::Completed;
    scheduler.poll();
    EXPECT_EQ(status("a"), TransferStatus::Completed);
    EXPECT_EQ(repo.find_by_id("a")->output_path, "/files/a");
    EXPECT_EQ(status("c"), TransferStatus::Running);
    ASSERT_TRUE(scheduler.pause("b"));  // A paused transfer gives up its slot
    scheduler.poll();
    EXPECT_EQ(status("d"), TransferStatus::Running);
}

TEST_F(SchedulerPolicyTest, StartsEverythingWhenQueueingIsOff)
{
    scheduler.configure_policy({.queue_enabled = false, .max_concurrent = 1});
    for (const auto* id : {"a", "b", "c"}) add(id);
    scheduler.poll();
    EXPECT_EQ(fetcher.started.size(), 3u);
}

TEST_F(SchedulerPolicyTest, RecordsTheEnginesFailureReason)
{
    add("a");
    scheduler.poll();
    fetcher.statuses["a"] = TransferStatus::Failed;
    scheduler.poll();
    EXPECT_EQ(status("a"), TransferStatus::Failed);
    EXPECT_EQ(repo.find_by_id("a")->error_message, "disk full");
}

TEST_F(SchedulerPolicyTest, RestoresInterruptedTransfersAfterRestart)
{
    add("paused", TransferStatus::Paused);
    add("running", TransferStatus::Running);
    add("done", TransferStatus::Completed);
    scheduler.restore();
    scheduler.poll();
    EXPECT_EQ(fetcher.started, std::vector<std::string>{"running"});
    EXPECT_EQ(status("running"), TransferStatus::Running);
    EXPECT_EQ(status("paused"), TransferStatus::Paused);
    EXPECT_TRUE(scheduler.resume("paused"));
    EXPECT_EQ(status("paused"), TransferStatus::Running);
}

TEST_F(SchedulerPolicyTest, AppliesDefaultAndPerTransferLimits)
{
    scheduler.configure_policy({.default_limits = {.max_download_rate = 1000, .max_connections = 50}});
    add("a");
    scheduler.save_settings("a", {.max_download_rate = 300});
    scheduler.poll();
    EXPECT_EQ(fetcher.limits["a"].max_download_rate, 300);
    EXPECT_EQ(fetcher.limits["a"].max_connections, 50);
    scheduler.save_settings("a", {});
    EXPECT_EQ(fetcher.limits["a"].max_download_rate, 1000);
    scheduler.configure_policy({.default_limits = {.max_download_rate = 7}});
    EXPECT_EQ(fetcher.limits["a"].max_download_rate, 7);
}

TEST_F(SchedulerPolicyTest, StopsSeedingAtTheServerRatioUnlessATransferHasItsOwn)
{
    scheduler.configure_policy({.default_limits = {.seed_ratio_limit = 1.5}});
    add("a");
    add("own");
    scheduler.save_settings("own", {.seed_ratio_limit = 3});
    scheduler.poll();
    EXPECT_EQ(fetcher.limits["a"].seed_ratio_limit, 1.5);
    EXPECT_EQ(fetcher.limits["own"].seed_ratio_limit, 3);
    scheduler.configure_policy({.default_limits = {.seed_ratio_limit = 2}});  // Reaches those already active
    EXPECT_EQ(fetcher.limits["a"].seed_ratio_limit, 2);
    EXPECT_EQ(fetcher.limits["own"].seed_ratio_limit, 3);
}

TEST_F(SchedulerPolicyTest, RemovesCompletedTransfersWhenAsked)
{
    add("a");
    add("b");
    scheduler.save_settings("a", {.completion_activity = "remove"});
    scheduler.poll();
    fetcher.statuses["a"] = fetcher.statuses["b"] = TransferStatus::Completed;
    scheduler.poll();
    EXPECT_FALSE(repo.find_by_id("a"));
    EXPECT_TRUE(repo.find_by_id("b"));
    EXPECT_FALSE(settings.find("a"));
}

TEST_F(SchedulerPolicyTest, ExplainsDisabledProtocols)
{
    Transfer transfer;
    transfer.id = "yt";
    transfer.source = "https://youtu.be/jNQXAC9IVRw";
    manager.enqueue(transfer);
    add("a");
    scheduler.poll();
    EXPECT_EQ(status("yt"), TransferStatus::Failed);
    EXPECT_NE(repo.find_by_id("yt")->error_message.find("YouTube is disabled"), std::string::npos);
    EXPECT_EQ(status("a"), TransferStatus::Running);  // Not held up by the failure
}

TEST(TransferSource, IsClassifiedByWhatItPointsTo)
{
    const std::pair<const char*, SourceType> cases[] = {
        {"magnet:?xt=urn:btih:x", SourceType::BitTorrent}, {"/uploads/a.torrent", SourceType::BitTorrent},
        {"https://x.org/a.TORRENT?key=1", SourceType::BitTorrent}, {"https://x.org/get.php?id=5#.torrent", SourceType::BitTorrent},
        {"https://x.org/get.php?file=a.torrent", SourceType::Fetch}, {"https://m.youtube.com/watch?v=1", SourceType::YouTube},
        {"https://youtu.be/1", SourceType::YouTube}, {"https://notyoutube.com/a", SourceType::Fetch},
        {"https://x.org/?u=youtube.com/watch", SourceType::Fetch}, {"ed2k://|file|a|1|x|/", SourceType::Ed2k},
        {"ftp://x.org/a", SourceType::Fetch}};
    for (const auto& [source, type] : cases) EXPECT_EQ(classify_source(source), type) << source;
    EXPECT_EQ(as_torrent_source("https://x.org/get.php?id=5"), "https://x.org/get.php?id=5#.torrent");
    EXPECT_EQ(as_torrent_source("https://x.org/a.torrent"), "https://x.org/a.torrent");
    EXPECT_FALSE(is_remote_source("/etc/passwd"));
    EXPECT_FALSE(is_remote_source("file:///etc/passwd"));
}

namespace
{

// A scheduler on a disk whose free space the test sets.
class FreeSpaceTest : public ::testing::Test
{
protected:
    static constexpr std::int64_t kGigabyte = 1024 * 1024 * 1024;

    void SetUp() override
    {
        setup(scheduler);
    }

    void setup(TransferScheduler& target, int max_concurrent = 0)
    {
        target.configure_free_space([this](const std::filesystem::path& path) { return space(path); });
        TransferPolicy policy;
        policy.min_free_bytes = 5 * kGigabyte;
        policy.max_concurrent = max_concurrent;
        target.configure_policy(policy);
    }

    std::optional<std::uint64_t> space(const std::filesystem::path& path)
    {
        if (path == "/other") return 100 * kGigabyte;
        return free_bytes;
    }

    void add(const std::string& id, const std::string& destination = "/downloads",
             const std::string& source = "https://example.com/file.bin")
    {
        Transfer transfer;
        transfer.id = id;
        transfer.source = source;
        transfer.destination = destination;
        manager.enqueue(transfer);
    }

    TransferStatus status(const std::string& id) { return manager.find_by_id(id)->status; }
    std::string reason(const std::string& id) { return manager.find_by_id(id)->error_message; }

    std::optional<std::uint64_t> free_bytes{20 * kGigabyte};
    InMemoryEventBus bus;
    MockFetcherEngine fetcher{bus};
    MockBitTorrentEngine torrents{bus};
    tf::infrastructure::persistence::SqliteDatabase db{":memory:"};
    struct Schema { explicit Schema(tf::infrastructure::persistence::SqliteDatabase& d) { tf::infrastructure::persistence::SchemaManager::initialize(d); } } schema{db};
    tf::infrastructure::persistence::SqliteTransferRepository repo{db};
    InMemoryQueueManager queue;
    DefaultTransferManager manager{repo, queue, bus};
    TransferScheduler scheduler{queue, manager, bus, &torrents, &fetcher, nullptr, nullptr};
};

} // namespace

TEST_F(FreeSpaceTest, PausesRunningDownloadsAndContinuesThem)
{
    add("a");
    add("b", "/downloads", "magnet:?xt=urn:btih:abc");
    scheduler.poll();
    EXPECT_EQ(status("a"), TransferStatus::Running);

    free_bytes = 5 * kGigabyte - 1;
    scheduler.poll();
    for (const auto* id : {"a", "b"})
    {
        EXPECT_EQ(status(id), TransferStatus::Paused) << id;
        EXPECT_NE(reason(id).find("Not enough free disk space: less than 5 GB left"), std::string::npos) << reason(id);
        EXPECT_TRUE(TransferScheduler::waits_for_space(*manager.find_by_id(id)));
    }
    EXPECT_EQ(fetcher.status("a"), TransferStatus::Paused);

    // Slightly above the limit is not enough yet, or it would stop at once.
    free_bytes = 5 * kGigabyte + 1;
    scheduler.poll();
    EXPECT_EQ(status("a"), TransferStatus::Paused);

    free_bytes = 6 * kGigabyte;
    scheduler.poll();
    for (const auto* id : {"a", "b"})
    {
        EXPECT_EQ(status(id), TransferStatus::Running) << id;
        EXPECT_EQ(reason(id), "") << id;
    }
    EXPECT_EQ(fetcher.status("a"), TransferStatus::Running);
}

TEST_F(FreeSpaceTest, NewDownloadsWaitAndOtherDisksGoOn)
{
    free_bytes = kGigabyte;
    add("full");
    add("fine", "/other");
    EXPECT_EQ(scheduler.dispatch_all(), 1);
    EXPECT_EQ(status("full"), TransferStatus::Paused);
    EXPECT_FALSE(fetcher.status("full").has_value()) << "must not start";
    EXPECT_EQ(status("fine"), TransferStatus::Running);

    // Asking for it does not start it, but it still waits for space.
    EXPECT_TRUE(scheduler.resume("full"));
    EXPECT_EQ(status("full"), TransferStatus::Paused);
    free_bytes = 20 * kGigabyte;
    scheduler.poll();
    EXPECT_EQ(status("full"), TransferStatus::Running);
}

TEST_F(FreeSpaceTest, LeavesTransfersPausedByTheirUserAlone)
{
    add("user");
    add("both");
    scheduler.poll();
    ASSERT_TRUE(scheduler.pause("user"));
    free_bytes = 0;
    scheduler.poll();
    EXPECT_EQ(reason("user"), "");
    ASSERT_TRUE(scheduler.pause("both"));  // While it waits for space
    EXPECT_EQ(reason("both"), "");

    free_bytes = 20 * kGigabyte;
    scheduler.poll();
    EXPECT_EQ(status("user"), TransferStatus::Paused);
    EXPECT_EQ(status("both"), TransferStatus::Paused);
    EXPECT_TRUE(scheduler.resume("both"));
    EXPECT_EQ(status("both"), TransferStatus::Running);
}

TEST_F(FreeSpaceTest, CancelledAndRemovedTransfersDoNotComeBack)
{
    add("cancelled");
    add("removed");
    scheduler.poll();
    free_bytes = 0;
    scheduler.poll();
    ASSERT_TRUE(scheduler.cancel("cancelled"));
    scheduler.remove_transfer("removed");
    manager.delete_transfer("removed");
    free_bytes = 20 * kGigabyte;
    scheduler.poll();
    EXPECT_EQ(status("cancelled"), TransferStatus::Failed);
    EXPECT_FALSE(manager.find_by_id("removed").has_value());
}

TEST_F(FreeSpaceTest, ContinuesAfterARestartOfTheServer)
{
    add("a");
    scheduler.poll();
    free_bytes = 0;
    scheduler.poll();
    ASSERT_EQ(status("a"), TransferStatus::Paused);

    InMemoryQueueManager new_queue;
    DefaultTransferManager new_manager(repo, new_queue, bus);
    MockFetcherEngine new_fetcher(bus);
    TransferScheduler restarted(new_queue, new_manager, bus, nullptr, &new_fetcher, nullptr, nullptr);
    setup(restarted);
    restarted.restore();
    restarted.poll();
    EXPECT_EQ(status("a"), TransferStatus::Paused);  // Still no space
    EXPECT_NE(reason("a"), "");
    free_bytes = 20 * kGigabyte;
    restarted.poll();
    EXPECT_EQ(status("a"), TransferStatus::Running);
    EXPECT_EQ(reason("a"), "");
}

TEST_F(FreeSpaceTest, CanBeTurnedOffAndIgnoresAnUnknownDisk)
{
    free_bytes = std::nullopt;
    add("a");
    scheduler.poll();
    EXPECT_EQ(status("a"), TransferStatus::Running);

    free_bytes = 0;
    scheduler.poll();
    EXPECT_EQ(status("a"), TransferStatus::Paused);
    scheduler.configure_policy({});  // Zero turns it off
    scheduler.poll();
    EXPECT_EQ(status("a"), TransferStatus::Running);
}

TEST_F(FreeSpaceTest, KeepsToTheNumberOfTransfersAtTheSameTime)
{
    setup(scheduler, 1);
    add("first");
    scheduler.poll();
    free_bytes = 0;
    scheduler.poll();
    add("elsewhere", "/other");
    scheduler.poll();
    EXPECT_EQ(status("elsewhere"), TransferStatus::Running);
    free_bytes = 20 * kGigabyte;
    scheduler.poll();
    EXPECT_EQ(status("first"), TransferStatus::Paused);  // The only slot is taken
    ASSERT_TRUE(scheduler.cancel("elsewhere"));
    scheduler.poll();
    EXPECT_EQ(status("first"), TransferStatus::Running);
}

TEST(TransferScheduler, MeasuresFreeSpaceOfAFolderThatDoesNotExistYet)
{
    InMemoryEventBus bus;
    MockFetcherEngine fetcher(bus);
    tf::infrastructure::persistence::SqliteDatabase db(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(db);
    tf::infrastructure::persistence::SqliteTransferRepository repo(db);
    InMemoryQueueManager queue;
    DefaultTransferManager manager(repo, queue, bus);
    TransferScheduler scheduler(queue, manager, bus, nullptr, &fetcher, nullptr, nullptr);
    TransferPolicy policy;
    policy.min_free_bytes = std::numeric_limits<std::int64_t>::max() / 2;  // More than any disk has
    scheduler.configure_policy(policy);

    Transfer transfer;
    transfer.id = "real";
    transfer.source = "https://example.com/file.bin";
    transfer.destination = (std::filesystem::temp_directory_path() / "fs-not-there" / "deeper").string();
    manager.enqueue(transfer);
    scheduler.poll();
    EXPECT_TRUE(TransferScheduler::waits_for_space(*manager.find_by_id("real")));
}

TEST(SpeedScheduleTest, KnowsItsHours)
{
    const auto at = [](int weekday, int hour, int minute = 0) {
        std::tm time{};
        time.tm_wday = weekday;  // From Sunday
        time.tm_hour = hour;
        time.tm_min = minute;
        return time;
    };
    SpeedSchedule schedule;
    schedule.from = 8 * 60;
    schedule.to = 17 * 60 + 30;
    schedule.days[0] = true;  // Monday
    EXPECT_FALSE(schedule.active(at(1, 9)));
    schedule.enabled = true;
    EXPECT_FALSE(schedule.active(at(1, 7, 59)));
    EXPECT_TRUE(schedule.active(at(1, 8)));
    EXPECT_TRUE(schedule.active(at(1, 17, 29)));
    EXPECT_FALSE(schedule.active(at(1, 17, 30)));
    EXPECT_FALSE(schedule.active(at(2, 9)));

    schedule.from = 22 * 60;  // Past midnight, from Monday to Tuesday
    schedule.to = 6 * 60;
    EXPECT_TRUE(schedule.active(at(1, 23)));
    EXPECT_TRUE(schedule.active(at(2, 5, 59)));
    EXPECT_FALSE(schedule.active(at(2, 6)));
    EXPECT_FALSE(schedule.active(at(1, 5)));
    EXPECT_FALSE(schedule.active(at(2, 23)));

    schedule.from = schedule.to;  // All day
    EXPECT_TRUE(schedule.active(at(1, 0)));
    EXPECT_FALSE(schedule.active(at(0, 12)));
    schedule.days = {};
    schedule.days[6] = true;  // Sunday into Monday
    schedule.from = 23 * 60;
    schedule.to = 60;
    EXPECT_TRUE(schedule.active(at(0, 23)));
    EXPECT_TRUE(schedule.active(at(1, 0, 30)));

    EXPECT_EQ(SpeedSchedule::parse_time("08:30"), 510);
    for (const auto* text : {"", "8:30", "24:00", "12:60", "ab:cd", "12:3", "12-30", "12:300"})
        EXPECT_FALSE(SpeedSchedule::parse_time(text).has_value()) << text;
}

namespace
{
class LimitedFetcher final : public MockFetcherEngine
{
public:
    using MockFetcherEngine::MockFetcherEngine;
    void set_limits(const std::string& id, const TransferLimits& value) override { limits[id] = value; }
    std::optional<TransferStats> stats(const std::string& id) override
    {
        return status(id) ? std::optional(progress[id]) : std::nullopt;
    }
    std::optional<TransferStatus> status(const std::string& id) override
    {
        return ended.contains(id) ? std::optional(ended[id]) : MockFetcherEngine::status(id);
    }
    std::optional<std::string> output_path(const std::string& id) override { return "/downloads/" + id + ".bin"; }
    std::string error(const std::string&) override { return "No such file"; }
    std::unordered_map<std::string, TransferLimits> limits;
    std::unordered_map<std::string, TransferStats> progress;
    std::unordered_map<std::string, TransferStatus> ended;
};

class SharedServerTest : public ::testing::Test
{
protected:
    void add(const std::string& id, const std::string& owner = "ann")
    {
        Transfer transfer;
        transfer.id = id;
        transfer.owner_user_id = owner;
        transfer.source = "https://example.com/" + id;
        transfer.destination = "/downloads";
        manager.enqueue(transfer);
    }
    TransferStatus status(const std::string& id) { return manager.find_by_id(id)->status; }
    std::string reason(const std::string& id) { return manager.find_by_id(id)->error_message; }

    static constexpr std::int64_t kGigabyte = 1024 * 1024 * 1024;
    InMemoryEventBus bus;
    LimitedFetcher fetcher{bus};
    tf::infrastructure::persistence::SqliteDatabase db{":memory:"};
    struct Schema { explicit Schema(tf::infrastructure::persistence::SqliteDatabase& d) { tf::infrastructure::persistence::SchemaManager::initialize(d); } } schema{db};
    tf::infrastructure::persistence::SqliteTransferRepository repo{db};
    InMemoryQueueManager queue;
    DefaultTransferManager manager{repo, queue, bus};
    TransferScheduler scheduler{queue, manager, bus, nullptr, &fetcher, nullptr, nullptr};
};
} // namespace

TEST_F(SharedServerTest, SharesTheScheduledSpeedAndFreesItLater)
{
    std::tm now{};
    now.tm_wday = 1;
    now.tm_hour = 12;
    scheduler.configure_clock([&] { return now; });
    TransferPolicy policy;
    policy.default_limits.max_upload_rate = 5000;
    policy.schedule = {.enabled = true, .from = 8 * 60, .to = 18 * 60, .days = {true}, .max_download_rate = 300000, .max_upload_rate = 100000};
    scheduler.configure_policy(policy);

    add("a");
    scheduler.poll();
    scheduler.poll();
    EXPECT_EQ(fetcher.limits["a"].max_download_rate, 300000);
    EXPECT_EQ(fetcher.limits["a"].max_upload_rate, 5000);  // Its own limit is lower
    add("b");
    add("c");
    scheduler.poll();
    scheduler.poll();
    for (const auto* id : {"a", "b", "c"}) EXPECT_EQ(fetcher.limits[id].max_download_rate, 100000) << id;
    scheduler.pause("c");
    scheduler.poll();
    EXPECT_EQ(fetcher.limits["a"].max_download_rate, 150000);

    now.tm_hour = 18;
    scheduler.poll();
    EXPECT_EQ(fetcher.limits["a"].max_download_rate, 0);  // Full speed
    EXPECT_EQ(fetcher.limits["a"].max_upload_rate, 5000);
}

TEST_F(SharedServerTest, UsersStayWithinTheirStorage)
{
    std::unordered_map<std::string, std::int64_t> limit{{"ann", 10 * kGigabyte}}, stored{{"ann", 6 * kGigabyte}};
    scheduler.configure_storage([&](const std::string& user) { return limit[user]; },
                                [&](const std::string& user) { return stored[user]; });
    add("big");
    add("small");
    add("bobs", "bob");  // Without a limit
    scheduler.poll();
    fetcher.progress["big"].total_bytes = 5 * kGigabyte;
    fetcher.progress["small"].total_bytes = 2 * kGigabyte;
    fetcher.progress["bobs"].total_bytes = 500 * kGigabyte;
    scheduler.poll();
    EXPECT_EQ(status("big"), TransferStatus::Paused);
    EXPECT_EQ(reason("big"), "Storage limit: this needs 5.0 GB more, but only 4.0 GB of 10.0 GB are left. "
                             "Continues by itself when there is room.");
    EXPECT_EQ(status("small"), TransferStatus::Running);
    EXPECT_EQ(status("bobs"), TransferStatus::Running);

    // What is still being downloaded counts, and does not count twice.
    fetcher.progress["small"].downloaded_bytes = 2 * kGigabyte - 1;
    EXPECT_EQ(scheduler.storage_used("ann"), 8 * kGigabyte - 1);
    scheduler.poll();
    EXPECT_EQ(status("small"), TransferStatus::Running);

    stored["ann"] = 10 * kGigabyte;
    scheduler.poll();
    EXPECT_EQ(status("small"), TransferStatus::Paused);
    EXPECT_TRUE(reason("small").starts_with("Storage limit reached: ")) << reason("small");
    add("later");
    scheduler.poll();
    EXPECT_EQ(status("later"), TransferStatus::Paused);

    stored["ann"] = 0;  // Files were deleted
    scheduler.poll();
    for (const auto* id : {"big", "small", "later"}) EXPECT_EQ(status(id), TransferStatus::Running) << id;
}

TEST_F(SharedServerTest, TellsAboutTheEndOfTransfers)
{
    std::vector<std::string> notices;
    scheduler.configure_notices([&](TransferNotice notice, const Transfer& transfer, const std::string& path) {
        notices.push_back(std::to_string(static_cast<int>(notice)) + " " + transfer.id + " " + path + transfer.error_message);
    });
    for (const auto* id : {"good", "bad", "stopped"}) add(id);
    scheduler.poll();
    EXPECT_TRUE(notices.empty());
    ASSERT_TRUE(scheduler.cancel("stopped"));  // By its user, who knows
    fetcher.ended["good"] = TransferStatus::Completed;
    scheduler.poll();
    fetcher.ended["bad"] = TransferStatus::Failed;
    scheduler.poll();
    scheduler.poll();
    EXPECT_EQ(notices, (std::vector<std::string>{"0 good /downloads/good.bin", "1 bad No such file"}));

    notices.clear();
    scheduler.configure_free_space([](const auto&) { return std::optional<std::uint64_t>(0); });
    TransferPolicy policy;
    policy.min_free_bytes = 1;
    scheduler.configure_policy(policy);
    add("w1");
    add("w2");
    scheduler.poll();
    ASSERT_EQ(notices.size(), 1u);  // One message is enough
    EXPECT_TRUE(notices[0].starts_with("2 w1")) << notices[0];
}

namespace
{
// A torrent engine that knows the files of each torrent, and which ones are seeding.
class FilesTorrentEngine final : public BitTorrentEngine
{
public:
    void start(const Transfer& transfer) override { statuses[transfer.id] = TransferStatus::Running; }
    void pause(const std::string&) override {}
    void resume(const std::string&) override {}
    void cancel(const std::string&) override {}
    std::optional<TransferStatus> status(const std::string& id) override
    {
        const auto it = statuses.find(id);
        return it == statuses.end() ? std::nullopt : std::optional(it->second);
    }
    bool seeding(const std::string& id) override { return shared.contains(id); }
    std::vector<TorrentFileEntry> files(const std::string& id) override
    {
        const auto it = listed.find(id);
        return it != listed.end() ? it->second : std::vector<TorrentFileEntry>{{names[id] + "/film.mkv", 1, 1.0, 4}};
    }
    void release(const std::string& id) override { released.push_back(id); }
    bool remove_data(const Transfer&) override { return true; }

    std::unordered_map<std::string, TransferStatus> statuses;
    std::unordered_map<std::string, std::string> names;
    std::unordered_map<std::string, std::vector<TorrentFileEntry>> listed;
    std::set<std::string> shared;
    std::vector<std::string> released;
};

class MoveFilesTest : public ::testing::Test
{
protected:
    MoveFilesTest() : root(std::filesystem::canonical(make_root()))
    {
        tf::infrastructure::persistence::SchemaManager::initialize(db);
        for (const auto* folder : {"One", "Two", "Films/Three", "Other"}) std::filesystem::create_directories(root / folder);
        for (const auto* file : {"One/film.mkv", "Two/film.mkv", "Films/Three/film.mkv", "page.html"}) std::ofstream(root / file) << file;
    }
    ~MoveFilesTest() override { std::filesystem::remove_all(root); }
    static std::string make_root()
    {
        std::string name = (std::filesystem::temp_directory_path() / "fs-move-XXXXXX").string();
        return ::mkdtemp(name.data()) ? name : "";
    }
    void torrent(const std::string& id, const std::string& name, const std::string& folder = "", TransferStatus status = TransferStatus::Completed)
    {
        Transfer transfer;
        transfer.id = id;
        transfer.source = "magnet:?xt=urn:btih:" + id;
        transfer.destination = (root / folder).string();
        transfer.status = status;
        engine.names[id] = name;
        if (status == TransferStatus::Queued) manager.enqueue(transfer); else repo.save(transfer);
    }
    std::string move(const std::string& from, const std::string& to) { return scheduler.move_files(root / from, root / to); }
    Transfer now(const std::string& id) { return *repo.find_by_id(id); }

    const std::filesystem::path root;
    InMemoryEventBus bus;
    FilesTorrentEngine engine;
    ControlledFetcher fetcher;
    tf::infrastructure::persistence::SqliteDatabase db{":memory:"};
    tf::infrastructure::persistence::SqliteTransferRepository repo{db};
    InMemoryQueueManager queue;
    DefaultTransferManager manager{repo, queue, bus};
    TransferScheduler scheduler{queue, manager, bus, &engine, &fetcher, nullptr, nullptr};
};
} // namespace

// Anyone can make a torrent that lists the files of others.
TEST_F(MoveFilesTest, KnowsWhichFilesATorrentReallyWrote)
{
    torrent("t", "");
    const auto found = [&] {
        std::set<std::string> names;
        for (const auto& file : scheduler.stored_files(now("t").owner_user_id, "t")) names.insert(file.path.lexically_relative(root).string());
        return names;
    };
    const std::int64_t size = 12;  // Of "One/film.mkv", which is its own content
    engine.listed["t"] = {{"One/film.mkv", size, 1.0, 4}, {"Two/film.mkv", size, 0.5, 4}, {"Films/Three/film.mkv", 20, 1.0, 0}, {"page.html", 0, 0.0, 4}};
    EXPECT_EQ(found(), std::set<std::string>{"One/film.mkv"}) << "not incomplete ones, skipped ones or those of another size";
    ASSERT_EQ(move("One", "Other/Uno"), "");
    auto transfer = now("t");
    transfer.destination = root.string();
    transfer.output_path = (root / "Other/Uno").string();
    repo.save(transfer);
    engine.listed["t"].resize(1);
    EXPECT_EQ(found(), std::set<std::string>{"Other/Uno/film.mkv"}) << "renamed";
    transfer.status = TransferStatus::Failed;
    repo.save(transfer);
    EXPECT_TRUE(found().empty());
}

TEST_F(MoveFilesTest, NeverReplacesWhatIsThere)
{
    std::ofstream(root / "Other/page.html") << "keep";
    EXPECT_EQ(move("page.html", "Other/page.html"), "There is already something with that name.");
    EXPECT_EQ(move("One", "Other"), "There is already something with that name.");  // Not even an empty folder
    EXPECT_EQ(std::filesystem::file_size(root / "Other/page.html"), 4u);
    EXPECT_TRUE(std::filesystem::exists(root / "page.html"));
    EXPECT_EQ(move("Films", "Films/Three/Films"), "A folder cannot be moved into itself.");
    EXPECT_TRUE(std::filesystem::exists(root / "Films/Three/film.mkv"));
    EXPECT_NE(move("missing", "Other/missing"), "");
    EXPECT_EQ(move("page.html", std::string(300, 'x')), "That name is too long.");
    EXPECT_EQ(move("page.html", "Other/new.html"), "");
    EXPECT_TRUE(std::filesystem::exists(root / "Other/new.html"));
}

TEST_F(MoveFilesTest, FinishedTorrentsAreStillFound)
{
    torrent("one", "One");
    torrent("three", "Three", "Films");
    std::vector<std::string> told;
    scheduler.configure_moves([&](const std::string& from, const std::string& to) { told = {from, to}; });

    ASSERT_EQ(move("One", "Other/One"), "");
    EXPECT_EQ(told, (std::vector<std::string>{(root / "One").string(), (root / "Other/One").string()}));
    EXPECT_EQ(now("one").destination, (root / "Other").string());
    EXPECT_EQ(scheduler.stored_path(now("one")), (root / "Other/One").string());
    EXPECT_EQ(engine.released, (std::vector<std::string>{"one"}));
    EXPECT_TRUE(scheduler.remove_data("one"));

    // The folder above it
    ASSERT_EQ(move("Films", "Cinema"), "");
    EXPECT_EQ(scheduler.stored_path(now("three")), (root / "Cinema/Three").string());

    // Its own folder gets another name, then moves, then gets its name back
    ASSERT_EQ(move("Cinema/Three", "Cinema/Drei"), "");
    EXPECT_EQ(scheduler.stored_path(now("three")), (root / "Cinema/Drei").string());
    EXPECT_FALSE(scheduler.remove_data("three")) << "a renamed folder may hold other files";
    ASSERT_EQ(move("Cinema/Drei", "Other/Drei"), "");
    EXPECT_EQ(scheduler.stored_path(now("three")), (root / "Other/Drei").string());
    EXPECT_EQ(now("three").destination, (root / "Other").string());
    ASSERT_EQ(move("Other/Drei", "Other/Three"), "");
    EXPECT_EQ(now("three").output_path, "");
    EXPECT_EQ(scheduler.stored_path(now("three")), (root / "Other/Three").string());
    EXPECT_EQ(now("three").status, TransferStatus::Completed);

    // A file inside changes nothing for the torrent
    ASSERT_EQ(move("Other/Three/film.mkv", "film.mkv"), "");
    EXPECT_EQ(scheduler.stored_path(now("three")), (root / "Other/Three").string());
}

TEST_F(MoveFilesTest, FinishedFilesAreStillFoundAndCanBeDeleted)
{
    Transfer page;
    page.id = "page";
    page.source = "https://example.com/page.html";
    page.destination = root.string();
    page.output_path = (root / "page.html").string();
    page.status = TransferStatus::Completed;
    repo.save(page);
    ASSERT_EQ(move("page.html", "Other/index.html"), "");
    EXPECT_EQ(now("page").output_path, (root / "Other/index.html").string());
    EXPECT_EQ(now("page").destination, (root / "Other").string());
    ASSERT_EQ(move("Other", "Else"), "");
    EXPECT_EQ(now("page").output_path, (root / "Else/index.html").string());
    EXPECT_EQ(now("page").destination, (root / "Else").string());
    EXPECT_TRUE(scheduler.remove_data("page"));  // Though the engine still tells the old place
    EXPECT_FALSE(std::filesystem::exists(root / "Else/index.html"));
}

TEST_F(MoveFilesTest, LeavesFilesInUseAlone)
{
    torrent("one", "One", "", TransferStatus::Queued);
    torrent("two", "Two");
    torrent("three", "Three", "Films", TransferStatus::Paused);
    scheduler.poll();
    for (const auto* path : {"One", "One/film.mkv", "Films", "Films/Three"})
        EXPECT_NE(move(path, "Other/x").find("still downloading"), std::string::npos) << path;
    EXPECT_NE(scheduler.incomplete(root / "One"), "");
    EXPECT_NE(scheduler.incomplete(root / "Films"), "");
    EXPECT_EQ(scheduler.incomplete(root / "Two"), "");
    EXPECT_EQ(move("Two", "Other/Two"), "");  // Finished
    EXPECT_EQ(move("page.html", "Other/page.html"), "");  // Beside them

    engine.statuses["one"] = TransferStatus::Completed;
    engine.shared.insert("one");
    scheduler.poll();
    EXPECT_NE(move("One", "Other/One").find("still seeding"), std::string::npos);
    EXPECT_EQ(scheduler.incomplete(root / "One"), "") << "it can be copied";
    EXPECT_TRUE(std::filesystem::exists(root / "One/film.mkv"));
    engine.shared.clear();
    scheduler.poll();
    EXPECT_EQ(move("One", "Other/One"), "");

    // Nothing arrived yet, but it will be saved there
    Transfer waiting;
    waiting.id = "waiting";
    waiting.source = "https://example.com/x";
    waiting.destination = (root / "Other").string();
    waiting.status = TransferStatus::Paused;
    repo.save(waiting);
    EXPECT_EQ(move("Other", "Else"), "A transfer that is not complete saves its files in this folder.");
}
