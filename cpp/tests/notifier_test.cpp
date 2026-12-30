#include <gtest/gtest.h>
#include "../src/infrastructure/notifier.hpp"
#include "../src/infrastructure/persistence/schema_manager.hpp"
#include "../src/infrastructure/persistence/sqlite_storage_ledger.hpp"
#include "../src/infrastructure/persistence/sqlite_user_repository.hpp"
#include "engine_test_support.hpp"

#include <future>

using namespace tf::infrastructure;
using namespace tf::test;

namespace
{
Notifier::Results send(Notifier& notifier, Notifier::Message message = {"completed", "Download finished", "file \xC3\xBC.iso"})
{
    std::promise<Notifier::Results> done;
    auto result = done.get_future();
    notifier.send(std::move(message), [&](const auto& results) { done.set_value(results); });
    return result.get();
}

// Accepts one message and remembers what the client said.
class MailServer
{
public:
    MailServer() : socket_(listen_on_loopback(port)), thread_([this] { serve(); }) {}
    ~MailServer()
    {
        ::shutdown(socket_, SHUT_RDWR);
        thread_.join();
        ::close(socket_);
    }
    std::uint16_t port{0};
    std::string received;  // Read it after the client is done

private:
    void serve()
    {
        const int client = ::accept(socket_, nullptr, nullptr);
        if (client < 0) return;
        const auto say = [&](const std::string& line) { (void)::send(client, line.data(), line.size(), MSG_NOSIGNAL); };
        say("220 test\r\n");
        std::string line;
        bool data = false;
        for (char c; ::recv(client, &c, 1, 0) == 1;)
        {
            received += c;
            line += c;
            if (c != '\n') continue;
            if (data) { if (line == ".\r\n") { data = false; say("250 ok\r\n"); } }
            else if (line.starts_with("DATA")) { data = true; say("354 go\r\n"); }
            else if (line.starts_with("QUIT")) { say("221 bye\r\n"); break; }
            else say("250 ok\r\n");
            line.clear();
        }
        ::close(client);
    }
    int socket_;
    std::thread thread_;
};
}

TEST(NotifierTest, WritesToEachWebService)
{
    std::mutex mutex;
    std::map<std::string, Request> requests;
    HttpServer server([&](const Request& request) {
        std::lock_guard lock(mutex);
        requests[request.target] = request;
        return Response{200, "{}"};
    });
    Notifier notifier(server.url(""));
    EXPECT_TRUE(send(notifier).empty());  // Nothing is set up

    notifier.configure({.telegram_token = "12:ab", .telegram_chat = "42", .ntfy_url = server.url("/topic"), .ntfy_token = "tk",
                        .webhook_url = server.url("/hook")});
    const Notifier::Results expected{{"Telegram", ""}, {"ntfy", ""}, {"webhook", ""}};
    EXPECT_EQ(send(notifier), expected);
    Json::Value telegram, hook;
    ASSERT_TRUE(Json::Reader().parse(requests.at("/bot12:ab/sendMessage").body, telegram));
    EXPECT_EQ(telegram["chat_id"].asString(), "42");
    EXPECT_EQ(telegram["text"].asString(), "Download finished\nfile \xC3\xBC.iso");
    EXPECT_EQ(requests.at("/topic").body, "file \xC3\xBC.iso");
    EXPECT_EQ(requests.at("/topic").header("Title"), "Download finished");
    EXPECT_EQ(requests.at("/topic").header("Authorization"), "Bearer tk");
    ASSERT_TRUE(Json::Reader().parse(requests.at("/hook").body, hook));
    EXPECT_EQ(hook["event"].asString(), "completed");
    EXPECT_EQ(hook["content"].asString(), telegram["text"].asString());
}

TEST(NotifierTest, WritesToWhatsAppAndDiscord)
{
    std::mutex mutex;
    std::map<std::string, Request> requests;
    HttpServer server([&](const Request& request) {
        std::lock_guard lock(mutex);
        requests[request.target] = request;
        return Response{200, "{}"};
    });
    Notifier notifier("", server.url("/v23.0"));
    Notifier::Settings settings{.discord_url = server.url("/api/webhooks/1/secret"), .whatsapp_token = "tk", .whatsapp_phone_id = "555", .whatsapp_to = "491701234567"};
    notifier.configure(settings);
    const Notifier::Results expected{{"WhatsApp", ""}, {"Discord", ""}};
    EXPECT_EQ(send(notifier, {"completed", "Download finished", "@everyone.iso"}), expected);
    Json::Value whatsapp, discord;
    const auto& request = requests.at("/v23.0/555/messages");
    EXPECT_EQ(request.header("Authorization"), "Bearer tk");
    ASSERT_TRUE(Json::Reader().parse(request.body, whatsapp));
    EXPECT_EQ(whatsapp["messaging_product"].asString(), "whatsapp");
    EXPECT_EQ(whatsapp["to"].asString(), "491701234567");
    EXPECT_EQ(whatsapp["text"]["body"].asString(), "Download finished\n@everyone.iso");
    ASSERT_TRUE(Json::Reader().parse(requests.at("/api/webhooks/1/secret").body, discord));
    EXPECT_EQ(discord["content"].asString(), "Download finished\n@everyone.iso");
    EXPECT_TRUE(discord["allowed_mentions"]["parse"].isArray());
    EXPECT_TRUE(discord["allowed_mentions"]["parse"].empty());

    settings.whatsapp_template = "download_event";
    settings.whatsapp_language = "de";
    notifier.configure(settings);
    std::string text = "a\nb";
    for (int i = 0; i < 2000; ++i) text += "\xC3\xBC";
    EXPECT_EQ(send(notifier, {"completed", "Download finished", text}), expected);
    ASSERT_TRUE(Json::Reader().parse(requests.at("/v23.0/555/messages").body, whatsapp));
    EXPECT_EQ(whatsapp["type"].asString(), "template");
    EXPECT_EQ(whatsapp["template"]["name"].asString(), "download_event");
    EXPECT_EQ(whatsapp["template"]["language"]["code"].asString(), "de");
    const auto& values = whatsapp["template"]["components"][0]["parameters"];
    ASSERT_EQ(values.size(), 2u);
    EXPECT_EQ(values[0]["text"].asString(), "Download finished");
    EXPECT_EQ(values[1]["text"].asString().substr(0, 5), "a b\xC3\xBC");
    ASSERT_TRUE(Json::Reader().parse(requests.at("/api/webhooks/1/secret").body, discord));
    EXPECT_LE(discord["content"].asString().size(), 2000u);
    EXPECT_TRUE(discord["content"].asString().ends_with("\xBC...")) << "cut between characters";
}

TEST(NotifierTest, OneBrokenServiceDoesNotStopTheOthers)
{
    HttpServer server([](const Request& request) { return Response{request.target == "/hook" ? 200 : 403, ""}; });
    Notifier notifier(server.url(""));
    notifier.configure({.telegram_token = "secret", .telegram_chat = "42", .webhook_url = server.url("/hook")});
    const auto results = send(notifier);
    ASSERT_EQ(results.size(), 2u);
    EXPECT_NE(results[0].second.find("403"), std::string::npos);
    EXPECT_EQ(results[0].second.find("secret"), std::string::npos);
    EXPECT_EQ(results[1].second, "");
}

TEST(NotifierTest, SendsEmail)
{
    MailServer server;
    Notifier notifier;
    notifier.configure({.smtp_url = "smtp://127.0.0.1:" + std::to_string(server.port), .email_from = "me@example.com",
                        .email_to = "you@example.com\r\nBcc: other@example.com"});
    const Notifier::Results expected{{"email", ""}};
    ASSERT_EQ(send(notifier, {"failed", "Download failed", "a\n.\nb"}), expected);
    EXPECT_NE(server.received.find("MAIL FROM:<me@example.com>"), std::string::npos) << server.received;
    EXPECT_NE(server.received.find("\r\nSubject: Download failed\r\n"), std::string::npos);
    EXPECT_NE(server.received.find("\r\n\r\na\r\n..\r\nb\r\n"), std::string::npos) << server.received;
    EXPECT_EQ(server.received.find("\nBcc:"), std::string::npos) << "headers must not be added";
}

TEST(NotifierTest, NeverSendsAPasswordUnencrypted)
{
    MailServer server;
    Notifier notifier;
    notifier.configure({.smtp_url = "smtp://127.0.0.1:" + std::to_string(server.port), .smtp_user = "me", .smtp_password = "secret",
                        .email_to = "you@example.com"});
    const auto results = send(notifier);
    ASSERT_EQ(results.size(), 1u);
    EXPECT_NE(results[0].second, "");
    EXPECT_EQ(server.received.find("AUTH"), std::string::npos);
}

TEST(StorageLedgerTest, CountsWhatStillExists)
{
    persistence::SqliteDatabase database(":memory:");
    persistence::SchemaManager::initialize(database);
    persistence::SqliteStorageLedger ledger(database);
    TemporaryDirectory folder;
    std::ofstream(folder.path / "file") << std::string(1000, 'x');
    std::filesystem::create_directories(folder.path / "torrent");
    ledger.record("ann", (folder.path / "file").string(), 5);  // The real size counts
    ledger.record("ann", (folder.path / "file").string(), 5);
    ledger.record("ann", (folder.path / "torrent").string(), 300);
    ledger.record("bob", (folder.path / "missing").string(), 0);
    ledger.record("bob", "", 100);
    EXPECT_EQ(ledger.stored("ann"), 1300);
    EXPECT_EQ(ledger.stored("bob"), 0);
    std::filesystem::rename(folder.path / "file", folder.path / "away");
    EXPECT_EQ(ledger.stored("ann"), 300);
    std::filesystem::rename(folder.path / "away", folder.path / "file");  // Such as a share that is back
    EXPECT_EQ(ledger.stored("ann"), 1300);
}

TEST(StorageLimitTest, IsKeptWithTheUserAndAddedToOldDatabases)
{
    persistence::SqliteDatabase database(":memory:");
    sqlite3_exec(database.handle(), "CREATE TABLE users(id TEXT PRIMARY KEY, username TEXT NOT NULL, password_hash TEXT NOT NULL, "
                 "role TEXT NOT NULL); INSERT INTO users VALUES('1','ann','x','User')", nullptr, nullptr, nullptr);
    persistence::SchemaManager::initialize(database);
    persistence::SqliteUserRepository users(database);
    ASSERT_TRUE(users.find_by_id("1"));
    EXPECT_EQ(users.find_by_id("1")->storage_limit_gb, 0);
    EXPECT_TRUE(users.set_storage_limit("1", 50));
    EXPECT_FALSE(users.set_storage_limit("2", 50));
    auto user = *users.find_by_username("ann");
    EXPECT_EQ(user.storage_limit_gb, 50);
    user.password_hash = "y";
    users.save(user);  // Changing the password must not lose the limit
    EXPECT_EQ(users.list_all().front().storage_limit_gb, 50);
}

TEST(StorageLedgerTest, ANewFileCountsAtOnceEvenWithACache)
{
    persistence::SqliteDatabase database(":memory:");
    persistence::SchemaManager::initialize(database);
    persistence::SqliteStorageLedger ledger(database, std::chrono::seconds(60));
    TemporaryDirectory folder;
    for (const auto* name : {"a", "b"}) std::ofstream(folder.path / name) << std::string(100, 'x');
    ledger.record("ann", (folder.path / "a").string(), 0);
    ledger.record("ann", (folder.path / "a").string(), 1);
    EXPECT_EQ(ledger.stored("ann"), 100);
    ledger.record("ann", (folder.path / "b").string(), 1);
    EXPECT_EQ(ledger.stored("ann"), 200);
    std::filesystem::remove(folder.path / "a");
    EXPECT_EQ(ledger.stored("ann"), 200);  // Noticed later
}

TEST(StorageLedgerTest, FollowsWhatIsMoved)
{
    persistence::SqliteDatabase database(":memory:");
    persistence::SchemaManager::initialize(database);
    persistence::SqliteStorageLedger ledger(database, std::chrono::seconds(60));
    TemporaryDirectory folder;
    const auto at = [&](const char* name) { return (folder.path / name).string(); };
    std::filesystem::create_directories(folder.path / "Größe");
    std::filesystem::create_directories(folder.path / "Größe 2");
    for (const auto* name : {"Größe/a", "Größe 2/b"}) std::ofstream(folder.path / name) << std::string(100, 'x');
    ledger.record("ann", at("Größe/a"), 0);
    ledger.record("ann", at("Größe 2/b"), 0);
    std::filesystem::rename(at("Größe"), at("Moved"));
    ledger.moved(at("Größe"), at("Moved"));
    EXPECT_EQ(ledger.stored("ann"), 200);
    std::filesystem::rename(at("Moved/a"), at("a%_"));
    ledger.moved(at("Moved/a"), at("a%_"));
    EXPECT_EQ(ledger.stored("ann"), 200);
}
