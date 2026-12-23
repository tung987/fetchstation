#include <gtest/gtest.h>

#include "application/default_transfer_manager.hpp"
#include "application/in_memory_queue_manager.hpp"
#include "application/queue_manager.hpp"
#include "application/transfer_repository.hpp"
#include "infrastructure/config.hpp"
#include "infrastructure/events/in_memory_event_bus.hpp"
#include "infrastructure/persistence/schema_manager.hpp"
#include "infrastructure/persistence/sqlite_database.hpp"
#include "infrastructure/persistence/sqlite_transfer_repository.hpp"
#include "infrastructure/persistence/sqlite_user_repository.hpp"

#include <algorithm>
#include <sqlite3.h>
#include <string_view>
#include <vector>

namespace
{

class TestTransferRepository final : public tf::application::TransferRepository
{
public:
    bool reorder(const std::string&, const std::string&, const std::string&) override { return false; }

    void save(const tf::domain::Transfer& transfer) override
    {
        saved = transfer;

        auto it = std::find_if(
            transfers.begin(),
            transfers.end(),
            [&](const auto& existing)
            {
                return existing.id == transfer.id;
            });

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
        if (saved && saved->id == id) saved.reset();
    }

    std::optional<tf::domain::Transfer> find_by_id(const std::string&) override
    {
        return saved;
    }

    std::vector<tf::domain::Transfer> list() override
    {
        return transfers;
    }

    void update_status(const std::string&, tf::domain::TransferStatus) override
    {
    }

    std::optional<tf::domain::Transfer> saved;
    std::vector<tf::domain::Transfer> transfers;
};

class TestQueueManager final : public tf::application::QueueManager
{
public:
    void enqueue(const tf::domain::Transfer& transfer) override
    {
        queued.push_back(transfer);
    }

    std::optional<tf::domain::Transfer> dequeue() override
    {
        return std::nullopt;
    }

    std::size_t size() const override
    {
        return queued.size();
    }

    std::vector<tf::domain::Transfer> queued;
};

class TestEventBus final : public tf::application::EventBus
{
public:
    void publish(const tf::domain::TransferEvent& event) override
    {
        events.push_back(event);
    }

    void subscribe(EventHandler) override
    {
    }

    std::vector<tf::domain::TransferEvent> events;
};

} // namespace

TEST(BuildSmoke, LinksGoogleTestAndSupportsCpp20)
{
    constexpr std::string_view project_name = "FetchStation";
    EXPECT_TRUE(project_name.starts_with("FetchStation"));
}

TEST(SchemaManager, CreatesExpectedTables)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);

    sqlite3_stmt* statement = nullptr;

    ASSERT_EQ(sqlite3_prepare_v2(
                  database.handle(),
                  "SELECT name FROM sqlite_master WHERE type='table' AND name='users'",
                  -1,
                  &statement,
                  nullptr),
              SQLITE_OK);
    EXPECT_EQ(sqlite3_step(statement), SQLITE_ROW);
    sqlite3_finalize(statement);

    statement = nullptr;

    ASSERT_EQ(sqlite3_prepare_v2(
                  database.handle(),
                  "SELECT name FROM sqlite_master WHERE type='table' AND name='transfers'",
                  -1,
                  &statement,
                  nullptr),
              SQLITE_OK);
    EXPECT_EQ(sqlite3_step(statement), SQLITE_ROW);
    sqlite3_finalize(statement);
}

TEST(SqliteTransferRepository, SavesAndLoadsTransfer)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);

    tf::infrastructure::persistence::SqliteTransferRepository repository(database);

    tf::domain::Transfer transfer{
        .id = "transfer-1",
        .owner_user_id = "user-1",
        .source = "magnet:?xt=urn:btih:test",
        .destination = "/downloads",
        .status = tf::domain::TransferStatus::Running};

    repository.save(transfer);

    const auto loaded = repository.find_by_id("transfer-1");

    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->id, transfer.id);
    EXPECT_EQ(loaded->owner_user_id, transfer.owner_user_id);
    EXPECT_EQ(loaded->source, transfer.source);
    EXPECT_EQ(loaded->destination, transfer.destination);
    EXPECT_EQ(loaded->status, tf::domain::TransferStatus::Running);
    EXPECT_NE(loaded->status, tf::domain::TransferStatus::Queued);
}

TEST(SqliteTransferRepository, ListsTransfers)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);

    tf::infrastructure::persistence::SqliteTransferRepository repository(database);

    repository.save(tf::domain::Transfer{
        .id = "transfer-1",
        .owner_user_id = "user-1",
        .source = "a",
        .destination = "b",
        .status = tf::domain::TransferStatus::Running});

    repository.save(tf::domain::Transfer{
        .id = "transfer-2",
        .owner_user_id = "user-1",
        .source = "c",
        .destination = "d",
        .status = tf::domain::TransferStatus::Failed});

    const auto transfers = repository.list();

    ASSERT_EQ(transfers.size(), 2u);
    EXPECT_EQ(transfers.front().status, tf::domain::TransferStatus::Running);
    EXPECT_EQ(transfers.front().id, "transfer-1");
    EXPECT_EQ(transfers.back().id, "transfer-2");
    EXPECT_EQ(transfers.back().status, tf::domain::TransferStatus::Failed);
}

TEST(DefaultTransferManager, EnqueuePersistsQueuesAndPublishesEvents)
{
    TestTransferRepository repository;
    TestQueueManager queue;
    TestEventBus event_bus;

    tf::application::DefaultTransferManager manager(repository, queue, event_bus);

    tf::domain::Transfer transfer{.id = "t1"};

    manager.enqueue(transfer);

    ASSERT_TRUE(repository.saved.has_value());
    EXPECT_EQ(repository.saved->id, "t1");

    ASSERT_EQ(queue.queued.size(), 1u);
    EXPECT_EQ(queue.queued.front().id, "t1");

    ASSERT_EQ(event_bus.events.size(), 2u);
    EXPECT_EQ(event_bus.events[0].type, tf::domain::TransferEventType::Created);
    EXPECT_EQ(event_bus.events[1].type, tf::domain::TransferEventType::Queued);
}

TEST(DefaultTransferManager, FindsTransferById)
{
    TestTransferRepository repository;
    TestQueueManager queue;
    TestEventBus event_bus;

    tf::application::DefaultTransferManager manager(repository, queue, event_bus);

    tf::domain::Transfer transfer{.id = "lookup"};
    repository.save(transfer);

    const auto loaded = manager.find_by_id("lookup");

    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->id, "lookup");
}

TEST(DefaultTransferManager, ListsTransfers)
{
    TestTransferRepository repository;
    TestQueueManager queue;
    TestEventBus event_bus;

    tf::application::DefaultTransferManager manager(repository, queue, event_bus);

    repository.save(tf::domain::Transfer{
        .id = "listed",
        .status = tf::domain::TransferStatus::Completed});

    const auto transfers = manager.list();

    ASSERT_EQ(transfers.size(), 1u);
    EXPECT_EQ(transfers.front().id, "listed");
    EXPECT_EQ(transfers.front().status, tf::domain::TransferStatus::Completed);
    EXPECT_NE(transfers.front().status, tf::domain::TransferStatus::Queued);
}

TEST(SqliteUserRepository, SavesAndLoadsUser)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);

    tf::infrastructure::persistence::SqliteUserRepository repository(database);

    tf::domain::User user{
        .id = "user-1",
        .username = "alice",
        .password_hash = "argon2id-hash",
        .role = tf::domain::UserRole::Admin};

    repository.save(user);

    const auto loaded = repository.find_by_id("user-1");

    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->id, user.id);
    EXPECT_EQ(loaded->username, user.username);
    EXPECT_EQ(loaded->password_hash, user.password_hash);
    EXPECT_EQ(loaded->role, tf::domain::UserRole::Admin);
}

TEST(SqliteUserRepository, FindsUserByUsername)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);

    tf::infrastructure::persistence::SqliteUserRepository repository(database);

    tf::domain::User user{
        .id = "user-1",
        .username = "alice",
        .password_hash = "argon2id-hash"};

    repository.save(user);

    const auto loaded = repository.find_by_username("alice");

    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->id, "user-1");
    EXPECT_EQ(loaded->username, "alice");
}

TEST(InMemoryQueueManager, PreservesFifoOrder)
{
    tf::application::InMemoryQueueManager queue;

    queue.enqueue(tf::domain::Transfer{.id = "first"});
    queue.enqueue(tf::domain::Transfer{.id = "second"});

    ASSERT_EQ(queue.size(), 2u);

    const auto first = queue.dequeue();
    const auto second = queue.dequeue();

    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());

    EXPECT_EQ(first->id, "first");
    EXPECT_EQ(second->id, "second");
}

TEST(InMemoryEventBus, DeliversEventsToSubscribers)
{
    tf::infrastructure::events::InMemoryEventBus bus;
    std::vector<tf::domain::TransferEventType> received;

    bus.subscribe([&received](const tf::domain::TransferEvent& event)
                  { received.push_back(event.type); });

    bus.publish({"t1", tf::domain::TransferEventType::Created, {}});
    bus.publish({"t1", tf::domain::TransferEventType::Queued, {}});

    ASSERT_EQ(received.size(), 2u);
    EXPECT_EQ(received[0], tf::domain::TransferEventType::Created);
    EXPECT_EQ(received[1], tf::domain::TransferEventType::Queued);
}

TEST(AppConfig, LoadDefaultsWhenFileMissing)
{
    auto config = tf::infrastructure::AppConfig::load("/nonexistent/path/config.toml");

    EXPECT_EQ(config.host, "0.0.0.0");
    EXPECT_EQ(config.port, 8080);
    EXPECT_EQ(config.database_path, "fetchstation.db");
    EXPECT_TRUE(config.bittorrent_enabled);
    EXPECT_TRUE(config.http_enabled);
    EXPECT_FALSE(config.ed2k_enabled);
    EXPECT_EQ(config.poll_interval_ms, 1000);
}

TEST(AppConfig, ParsesTomlFile)
{
    // Write a temp config file
    const char* path = "/tmp/tf_test_config.toml";
    {
        std::ofstream f(path);
        f << "[server]\n"
          << "port = 9090\n"
          << "host = \"127.0.0.1\"\n"
          << "\n"
          << "[database]\n"
          << "path = \"/data/test.db\"\n"
          << "\n"
          << "[protocols]\n"
          << "bittorrent_enabled = true\n"
          << "ed2k_enabled = true\n"
          << "youtube_enabled = false\n"
          << "\n"
          << "[scheduler]\n"
          << "poll_interval_ms = 500\n";
    }

    auto config = tf::infrastructure::AppConfig::load(path);

    EXPECT_EQ(config.port, 9090);
    EXPECT_EQ(config.host, "127.0.0.1");
    EXPECT_EQ(config.database_path, "/data/test.db");
    EXPECT_TRUE(config.bittorrent_enabled);
    EXPECT_TRUE(config.ed2k_enabled);
    EXPECT_FALSE(config.youtube_enabled);
    EXPECT_EQ(config.poll_interval_ms, 500);
}
TEST(SqliteTransferRepository, ReorderThreeTransfersPersistsOrderAndRejectsOtherOwners)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);
    tf::infrastructure::persistence::SqliteTransferRepository repository(database);
    for (const auto* id : {"a", "b", "c"})
        repository.save(tf::domain::Transfer{.id = id, .owner_user_id = "owner",
                                            .source = id, .destination = "/tmp"});
    ASSERT_TRUE(repository.reorder("a", "c", "owner"));
    auto transfers = repository.list();
    ASSERT_EQ(transfers.size(), 3u);
    EXPECT_EQ(transfers[0].id, "b");
    EXPECT_EQ(transfers[1].id, "c");
    EXPECT_EQ(transfers[2].id, "a");
    EXPECT_EQ(repository.find_by_id("a")->sort_order, 2);
    EXPECT_FALSE(repository.reorder("b", "a", "other"));
    EXPECT_FALSE(repository.reorder("b", "unknown", "owner"));
    EXPECT_TRUE(repository.reorder("a", "", "owner"));
    transfers = repository.list();
    EXPECT_EQ(transfers[0].id, "a");
    EXPECT_EQ(transfers[1].id, "b");
    EXPECT_EQ(transfers[2].id, "c");
}
