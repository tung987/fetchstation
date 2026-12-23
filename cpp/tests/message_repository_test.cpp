#include <gtest/gtest.h>

#include "infrastructure/persistence/schema_manager.hpp"
#include "infrastructure/persistence/sqlite_message_repository.hpp"

namespace
{
using tf::domain::Message;
using tf::infrastructure::persistence::SchemaManager;
using tf::infrastructure::persistence::SqliteDatabase;
using tf::infrastructure::persistence::SqliteMessageRepository;

class MessageRepositoryTest : public ::testing::Test
{
protected:
    SqliteDatabase database{":memory:"};

    void SetUp() override
    {
        SchemaManager::initialize(database);
    }
};

Message sample_message(std::string id = "m1", std::string sender = "alice",
                       std::string recipient = "bob", std::int64_t created_at = 100)
{
    return {.id = std::move(id),
            .sender_id = std::move(sender),
            .recipient_id = std::move(recipient),
            .subject = "Subject",
            .body = "Message body",
            .read = false,
            .created_at = created_at};
}
} // namespace

TEST_F(MessageRepositoryTest, SaveAndFindByIdPreserveAllFields)
{
    SqliteMessageRepository repository(database);
    auto message = sample_message();
    repository.save(message);

    auto loaded = repository.find_by_id("m1");
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->id, message.id);
    EXPECT_EQ(loaded->sender_id, message.sender_id);
    EXPECT_EQ(loaded->recipient_id, message.recipient_id);
    EXPECT_EQ(loaded->subject, message.subject);
    EXPECT_EQ(loaded->body, message.body);
    EXPECT_FALSE(loaded->read);
    EXPECT_EQ(loaded->created_at, message.created_at);
    EXPECT_FALSE(repository.find_by_id("missing").has_value());

    message.subject = "Updated";
    message.body = "Revised";
    message.read = true;
    repository.save(message);
    loaded = repository.find_by_id("m1");
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->subject, "Updated");
    EXPECT_EQ(loaded->body, "Revised");
    EXPECT_TRUE(loaded->read);
    EXPECT_EQ(repository.list_inbox("bob").size(), 1U);
}

TEST_F(MessageRepositoryTest, InboxAndOutboxFilterByUserAndOrderNewestFirst)
{
    SqliteMessageRepository repository(database);
    repository.save(sample_message("first", "alice", "bob", 10));
    repository.save(sample_message("second", "carol", "bob", 20));
    repository.save(sample_message("third", "bob", "alice", 30));
    repository.save(sample_message("fourth", "alice", "carol", 40));

    const auto inbox = repository.list_inbox("bob");
    ASSERT_EQ(inbox.size(), 2U);
    EXPECT_EQ(inbox[0].id, "second");
    EXPECT_EQ(inbox[1].id, "first");

    const auto outbox = repository.list_outbox("alice");
    ASSERT_EQ(outbox.size(), 2U);
    EXPECT_EQ(outbox[0].id, "fourth");
    EXPECT_EQ(outbox[1].id, "first");
    EXPECT_TRUE(repository.list_inbox("nobody").empty());
    EXPECT_TRUE(repository.list_outbox("nobody").empty());
}

TEST_F(MessageRepositoryTest, MarkReadChangesUnreadCountOnlyForRecipient)
{
    SqliteMessageRepository repository(database);
    repository.save(sample_message("one", "alice", "bob"));
    repository.save(sample_message("two", "carol", "bob"));
    repository.save(sample_message("three", "bob", "alice"));

    EXPECT_EQ(repository.unread_count("bob"), 2U);
    EXPECT_EQ(repository.unread_count("alice"), 1U);
    EXPECT_TRUE(repository.mark_read("one"));
    EXPECT_EQ(repository.unread_count("bob"), 1U);
    ASSERT_TRUE(repository.find_by_id("one").has_value());
    EXPECT_TRUE(repository.find_by_id("one")->read);
    EXPECT_FALSE(repository.mark_read("missing"));
    EXPECT_EQ(repository.unread_count("bob"), 1U);
}

TEST_F(MessageRepositoryTest, DeleteRemovesMessageAndUpdatesUnreadCount)
{
    SqliteMessageRepository repository(database);
    repository.save(sample_message());
    EXPECT_TRUE(repository.delete_message("m1"));
    EXPECT_FALSE(repository.find_by_id("m1").has_value());
    EXPECT_TRUE(repository.list_inbox("bob").empty());
    EXPECT_TRUE(repository.list_outbox("alice").empty());
    EXPECT_EQ(repository.unread_count("bob"), 0U);
    EXPECT_FALSE(repository.delete_message("m1"));
}

TEST_F(MessageRepositoryTest, SchemaInitializationIsIdempotentAndCreatesIndex)
{
    SchemaManager::initialize(database);
    sqlite3_stmt* statement = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(database.handle(),
        "SELECT name FROM sqlite_master WHERE type='index' AND name='idx_messages_recipient_read'",
        -1, &statement, nullptr), SQLITE_OK);
    EXPECT_EQ(sqlite3_step(statement), SQLITE_ROW);
    sqlite3_finalize(statement);
}