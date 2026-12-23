#include <gtest/gtest.h>

#include "application/default_transfer_manager.hpp"
#include "application/default_transfer_service.hpp"
#include "application/in_memory_queue_manager.hpp"
#include "application/queue_manager.hpp"
#include "application/transfer_repository.hpp"
#include "domain/transfer.hpp"
#include "infrastructure/events/in_memory_event_bus.hpp"

#include <algorithm>
#include <filesystem>
#include <unistd.h>
#include <string_view>
#include <vector>

namespace
{

class TestTransferRepository final : public tf::application::TransferRepository
{
public:
    void save(const tf::domain::Transfer& transfer) override
    {
        auto it = std::find_if(
            transfers.begin(),
            transfers.end(),
            [&](const auto& existing) { return existing.id == transfer.id; });

        if (it == transfers.end())
        {
            transfers.push_back(transfer);
        }
        else
        {
            *it = transfer;
        }
    }

    void delete_transfer(const std::string& id) override
    {
        transfers.erase(std::remove_if(transfers.begin(), transfers.end(),
            [&](const auto& transfer) { return transfer.id == id; }), transfers.end());
    }

    std::optional<tf::domain::Transfer> find_by_id(const std::string& id) override
    {
        for (const auto& t : transfers)
        {
            if (t.id == id) return t;
        }
        return std::nullopt;
    }

    std::vector<tf::domain::Transfer> list() override
    {
        return transfers;
    }

    bool reorder(const std::string&, const std::string&, const std::string&) override { return false; }

    void update_status(const std::string&, tf::domain::TransferStatus) override
    {
    }

    std::vector<tf::domain::Transfer> transfers;
};

class TestQueueManager final : public tf::application::QueueManager
{
public:
    void enqueue(const tf::domain::Transfer&) override {}
    std::optional<tf::domain::Transfer> dequeue() override { return std::nullopt; }
    std::size_t size() const override { return 0; }
};

class TestEventBus final : public tf::application::EventBus
{
public:
    void publish(const tf::domain::TransferEvent&) override {}
    void subscribe(tf::application::EventBus::EventHandler) override {}
};

} // namespace

TEST(TransferService, CreatesAndEnqueuesTransfer)
{
    TestTransferRepository repo;
    TestQueueManager queue;
    TestEventBus event_bus;

    tf::application::DefaultTransferManager manager(repo, queue, event_bus);
    tf::application::DefaultTransferService service(manager, repo);

    auto transfer = service.create("user-1", "magnet:?xt=urn:btih:test", "/downloads");

    ASSERT_TRUE(transfer.has_value());
    EXPECT_EQ(transfer->owner_user_id, "user-1");
    EXPECT_EQ(transfer->source, "magnet:?xt=urn:btih:test");
    EXPECT_EQ(transfer->destination, "/downloads");
    EXPECT_EQ(transfer->status, tf::domain::TransferStatus::Queued);
}

TEST(TransferService, ListForUserFiltersByOwnership)
{
    TestTransferRepository repo;
    TestQueueManager queue;
    TestEventBus event_bus;

    tf::application::DefaultTransferManager manager(repo, queue, event_bus);
    tf::application::DefaultTransferService service(manager, repo);

    auto t1 = service.create("user-1", "source-a", "dest-a");
    auto t2 = service.create("user-2", "source-b", "dest-b");

    ASSERT_TRUE(t1.has_value());
    ASSERT_TRUE(t2.has_value());

    auto user1_transfers = service.list_for_user("user-1");
    EXPECT_EQ(user1_transfers.size(), 1u);
    EXPECT_EQ(user1_transfers.front().owner_user_id, "user-1");

    auto user2_transfers = service.list_for_user("user-2");
    EXPECT_EQ(user2_transfers.size(), 1u);
    EXPECT_EQ(user2_transfers.front().owner_user_id, "user-2");
}

TEST(TransferService, FindByIdEnforcesOwnership)
{
    TestTransferRepository repo;
    TestQueueManager queue;
    TestEventBus event_bus;

    tf::application::DefaultTransferManager manager(repo, queue, event_bus);
    tf::application::DefaultTransferService service(manager, repo);

    auto transfer = service.create("user-1", "source", "dest");
    ASSERT_TRUE(transfer.has_value());

    // Owner can find their own transfer
    auto found = service.find_by_id(transfer->id, "user-1");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->id, transfer->id);

    // Non-owner cannot find it
    auto denied = service.find_by_id(transfer->id, "user-2");
    EXPECT_FALSE(denied.has_value());
}

TEST(TransferService, DeleteTransferEnforcesOwnershipAndRemovesRecord)
{
    TestTransferRepository repo;
    TestQueueManager queue;
    TestEventBus event_bus;
    tf::application::DefaultTransferManager manager(repo, queue, event_bus);
    tf::application::DefaultTransferService service(manager, repo);

    auto transfer = service.create("user-1", "source", "dest");
    ASSERT_TRUE(transfer.has_value());
    EXPECT_FALSE(service.delete_transfer(transfer->id, "user-2"));
    EXPECT_TRUE(repo.find_by_id(transfer->id).has_value());
    EXPECT_TRUE(service.delete_transfer(transfer->id, "user-1"));
    EXPECT_FALSE(repo.find_by_id(transfer->id).has_value());
    EXPECT_FALSE(service.delete_transfer(transfer->id, "user-1"));
}

TEST(TransferService, FindByIdReturnsNulloptForMissingId)
{
    TestTransferRepository repo;
    TestQueueManager queue;
    TestEventBus event_bus;

    tf::application::DefaultTransferManager manager(repo, queue, event_bus);
    tf::application::DefaultTransferService service(manager, repo);

    auto found = service.find_by_id("nonexistent", "user-1");
    EXPECT_FALSE(found.has_value());
}

TEST(DownloadPath, ConfinesDestinationsToTheRoot)
{
    namespace fs = std::filesystem;
    using tf::application::resolve_download_path;
    const auto top = fs::temp_directory_path() / ("tf-download-path-" + std::to_string(::getpid()));
    const auto root = top / "root.d";
    fs::create_directories(root / "movies");
    fs::create_directories(top / "root.d-sibling");
    fs::create_directory_symlink(top, root / "escape");
    const auto base = fs::canonical(root).string();

    EXPECT_EQ(resolve_download_path(root, ""), base + "/");
    EXPECT_EQ(resolve_download_path(root, "/downloads"), base + "/");
    EXPECT_EQ(resolve_download_path(root, "/downloads/new/"), base + "/new/");
    EXPECT_EQ(resolve_download_path(root, "movies"), base + "/movies/");
    EXPECT_EQ(resolve_download_path(root, base + "/a.iso"), base + "/a.iso");
    EXPECT_EQ(resolve_download_path(root, base), base + "/");
    EXPECT_EQ(resolve_download_path(root.string() + "/", "movies"), base + "/movies/");

    for (const std::string bad : {std::string("/etc/cron.d"), std::string("../x"),
                                  std::string("/downloads/../../x"), std::string("escape/x"),
                                  base + "/../x", base + "-sibling/x", std::string("a\0b", 3)})
        EXPECT_FALSE(resolve_download_path(root, bad).has_value()) << bad;
    fs::remove_all(top);
}

TEST(TransferService, RefusesDestinationsOutsideTheRoot)
{
    TestTransferRepository repo;
    tf::application::InMemoryQueueManager queue;
    tf::infrastructure::events::InMemoryEventBus bus;
    tf::application::DefaultTransferManager manager(repo, queue, bus);
    tf::application::TransferScheduler scheduler(queue, manager, bus, nullptr, nullptr, nullptr, nullptr);
    tf::application::DefaultTransferService service(manager, repo, &scheduler, "/srv/tf-root");

    EXPECT_FALSE(service.create("u", "https://example.com/a", "/etc/cron.d").has_value());
    EXPECT_TRUE(repo.list().empty());
    EXPECT_TRUE(service.create("u", "https://example.com/a", "/srv/tf-root/x").has_value());

    // A record stored before confinement must not be restarted outside the root.
    tf::domain::Transfer old;
    old.id = "old";
    old.owner_user_id = "u";
    old.source = "https://example.com/a";
    old.destination = "/etc/cron.d";
    old.status = tf::domain::TransferStatus::Completed;
    repo.save(old);
    EXPECT_FALSE(service.restart("old", "u"));
}
