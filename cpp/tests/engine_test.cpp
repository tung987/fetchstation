#include <gtest/gtest.h>

#include "application/bittorrent_engine.hpp"
#include "application/event_bus.hpp"
#include "domain/transfer.hpp"
#include "domain/transfer_event.hpp"
#include "infrastructure/events/in_memory_event_bus.hpp"

namespace
{

class MockBitTorrentEngine final : public tf::application::BitTorrentEngine
{
public:
    explicit MockBitTorrentEngine(tf::application::EventBus& bus)
        : event_bus_(bus)
    {
    }
public:
    void start(const tf::domain::Transfer& transfer) override
    {
        active_id_ = transfer.id;
        status_ = tf::domain::TransferStatus::Running;
        event_bus_.publish({
            transfer.id,
            tf::domain::TransferEventType::Started,
            std::chrono::system_clock::now()});
    }

    void pause(const std::string& transfer_id) override
    {
        if (transfer_id == active_id_)
        {
            status_ = tf::domain::TransferStatus::Paused;
            event_bus_.publish({
                transfer_id,
                tf::domain::TransferEventType::Paused,
                std::chrono::system_clock::now()});
        }
    }

    void resume(const std::string& transfer_id) override
    {
        if (transfer_id == active_id_)
        {
            status_ = tf::domain::TransferStatus::Running;
            event_bus_.publish({
                transfer_id,
                tf::domain::TransferEventType::Resumed,
                std::chrono::system_clock::now()});
        }
    }

    void cancel(const std::string& transfer_id) override
    {
        if (transfer_id == active_id_)
        {
            status_ = tf::domain::TransferStatus::Failed;
            event_bus_.publish({
                transfer_id,
                tf::domain::TransferEventType::Removed,
                std::chrono::system_clock::now()});
        }
    }

    std::optional<tf::domain::TransferStatus> status(
        const std::string& transfer_id) override
    {
        if (transfer_id == active_id_) return status_;
        return std::nullopt;
    }

private:
    tf::application::EventBus& event_bus_;
    std::string active_id_;
    tf::domain::TransferStatus status_{tf::domain::TransferStatus::Queued};
};

} // namespace

TEST(BitTorrentEngineInterface, StartPublishesStartedEvent)
{
    tf::infrastructure::events::InMemoryEventBus bus;
    std::vector<tf::domain::TransferEventType> received;

    bus.subscribe([&received](const tf::domain::TransferEvent& event)
                  { received.push_back(event.type); });

    MockBitTorrentEngine engine(bus);

    tf::domain::Transfer transfer{
        .id = "bt-1",
        .owner_user_id = "user-1",
        .source = "magnet:?xt=urn:btih:test",
        .destination = "/downloads"};

    engine.start(transfer);

    ASSERT_EQ(received.size(), 1u);
    EXPECT_EQ(received[0], tf::domain::TransferEventType::Started);
}

TEST(BitTorrentEngineInterface, PauseChangesStatusAndPublishesEvent)
{
    tf::infrastructure::events::InMemoryEventBus bus;
    std::vector<tf::domain::TransferEventType> received;

    bus.subscribe([&received](const tf::domain::TransferEvent& event)
                  { received.push_back(event.type); });

    MockBitTorrentEngine engine(bus);

    tf::domain::Transfer transfer{.id = "bt-2"};
    engine.start(transfer);

    engine.pause("bt-2");

    auto status = engine.status("bt-2");
    ASSERT_TRUE(status.has_value());
    EXPECT_EQ(*status, tf::domain::TransferStatus::Paused);

    // Check that Paused event was published after Started
    EXPECT_EQ(received[1], tf::domain::TransferEventType::Paused);
}

TEST(BitTorrentEngineInterface, ResumeChangesStatusAndPublishesEvent)
{
    tf::infrastructure::events::InMemoryEventBus bus;
    std::vector<tf::domain::TransferEventType> received;

    bus.subscribe([&received](const tf::domain::TransferEvent& event)
                  { received.push_back(event.type); });

    MockBitTorrentEngine engine(bus);

    tf::domain::Transfer transfer{.id = "bt-3"};
    engine.start(transfer);
    engine.pause("bt-3");
    engine.resume("bt-3");

    auto status = engine.status("bt-3");
    ASSERT_TRUE(status.has_value());
    EXPECT_EQ(*status, tf::domain::TransferStatus::Running);
}

TEST(BitTorrentEngineInterface, CancelPublishesRemovedEvent)
{
    tf::infrastructure::events::InMemoryEventBus bus;
    std::vector<tf::domain::TransferEventType> received;

    bus.subscribe([&received](const tf::domain::TransferEvent& event)
                  { received.push_back(event.type); });

    MockBitTorrentEngine engine(bus);

    tf::domain::Transfer transfer{.id = "bt-4"};
    engine.start(transfer);
    engine.cancel("bt-4");

    EXPECT_EQ(received.back(), tf::domain::TransferEventType::Removed);
}

TEST(BitTorrentEngineInterface, StatusReturnsNulloptForUnknownId)
{
    tf::infrastructure::events::InMemoryEventBus bus;
    MockBitTorrentEngine engine(bus);

    auto status = engine.status("nonexistent");
    EXPECT_FALSE(status.has_value());
}