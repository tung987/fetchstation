#include <gtest/gtest.h>

#include "../src/infrastructure/engines/libcurl_fetcher_engine.hpp"
#include "../src/infrastructure/events/in_memory_event_bus.hpp"
#include "../src/infrastructure/persistence/schema_manager.hpp"
#include "../src/infrastructure/persistence/sqlite_user_cookie_repository.hpp"
#include "engine_test_support.hpp"

#include <csignal>
#include <cstdlib>
#include <set>
#include <sstream>
#include <sys/wait.h>

using namespace tf::domain;
using namespace tf::infrastructure::engines;
using namespace tf::infrastructure::events;
using namespace tf::test;

namespace
{
class FetcherEngineTest : public ::testing::Test
{
protected:
    Transfer transfer(const std::string& id, const std::string& source)
    {
        Transfer result;
        result.id = id;
        result.owner_user_id = "user";
        result.source = source;
        result.destination = directory.path.string() + "/";
        return result;
    }

    TemporaryDirectory directory;
    InMemoryEventBus bus;
};
} // namespace

TEST_F(FetcherEngineTest, DownloadsFileAndReportsCompletion)
{
    const auto content = random_bytes(300000);
    HttpServer server([&](const Request& request) { return HttpServer::file(request, content); });
    std::vector<TransferEventType> events;
    bus.subscribe([&](const TransferEvent& event) { events.push_back(event.type); });
    LibcurlFetcherEngine engine(bus);
    engine.start(transfer("a", server.url("/files/my%20file.bin?token=1")));
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Completed) << engine.error("a");
    EXPECT_EQ(read_file(directory.path / "my file.bin"), content);
    EXPECT_EQ(engine.output_path("a"), (directory.path / "my file.bin").string());
    EXPECT_EQ(directory.files().size(), 1u);  // No partial files left behind
    const auto stats = engine.stats("a");
    ASSERT_TRUE(stats);
    EXPECT_DOUBLE_EQ(stats->progress, 1.0);
    EXPECT_EQ(stats->total_bytes, 300000);
    EXPECT_EQ(events.front(), TransferEventType::Started);
    EXPECT_EQ(events.back(), TransferEventType::Completed);
}

TEST_F(FetcherEngineTest, KeepsUsersOffTheLocalNetwork)
{
    HttpServer server([&](const Request& request) { return HttpServer::file(request, "internal"); });
    struct Restore { ~Restore() { tf::infrastructure::HttpClient::set_local_access({}); } } restore;
    tf::infrastructure::HttpClient::set_local_access([](const std::string& user) { return user == "admin"; });
    LibcurlFetcherEngine engine(bus);
    const auto began = std::chrono::steady_clock::now();
    engine.start(transfer("a", server.url("/status")));
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Failed);
    EXPECT_NE(engine.error("a").find("own network"), std::string::npos) << engine.error("a");
    EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::seconds(3)) << "no use in trying again";
    auto allowed = transfer("b", server.url("/status"));
    allowed.owner_user_id = "admin";
    engine.start(allowed);
    EXPECT_EQ(wait_for_end(engine, "b"), TransferStatus::Completed) << engine.error("b");
}

TEST(PublicAddress, TellsTheInternetFromLocalNetworks)
{
    const auto is_public = [](const std::string& text) {
        sockaddr_storage storage{};
        if (text.find(':') == std::string::npos)
        {
            storage.ss_family = AF_INET;
            EXPECT_EQ(::inet_pton(AF_INET, text.c_str(), &reinterpret_cast<sockaddr_in&>(storage).sin_addr), 1) << text;
        }
        else
        {
            storage.ss_family = AF_INET6;
            EXPECT_EQ(::inet_pton(AF_INET6, text.c_str(), &reinterpret_cast<sockaddr_in6&>(storage).sin6_addr), 1) << text;
        }
        return tf::infrastructure::is_public_address(reinterpret_cast<const sockaddr*>(&storage));
    };
    for (const auto* address : {"0.0.0.0", "10.1.2.3", "100.64.0.1", "127.0.0.1", "169.254.169.254", "172.16.50.1", "172.31.255.255", "192.168.1.1",
                                "198.18.0.1", "224.0.0.1", "255.255.255.255", "::", "::1", "fe80::1", "fd00::1", "ff02::1",
                                "::ffff:127.0.0.1", "::ffff:192.168.1.1", "64:ff9b::a00:1", "2002:7f00:1::"})
        EXPECT_FALSE(is_public(address)) << address;
    for (const auto* address : {"1.1.1.1", "100.128.0.1", "172.15.0.1", "172.32.0.1", "192.167.0.1", "2606:4700::1111", "::ffff:8.8.8.8"})
        EXPECT_TRUE(is_public(address)) << address;
}

TEST_F(FetcherEngineTest, FollowsRedirects)
{
    HttpServer server([&](const Request& request) {
        return request.target == "/start.zip" ? Response{302, "moved", {{"Location", "/storage/0a1b2c"}}} : HttpServer::file(request, "content");
    });
    LibcurlFetcherEngine engine(bus);
    engine.start(transfer("a", server.url("/start.zip")));
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Completed) << engine.error("a");
    EXPECT_EQ(read_file(directory.path / "start.zip"), "content");
}

TEST_F(FetcherEngineTest, PauseAndResumeContinuesWithoutDamage)
{
    const auto content = random_bytes(3000000);
    HttpServer server([&](const Request& request) {
        auto response = HttpServer::file(request, content);
        response.piece_delay = std::chrono::milliseconds(20);
        return response;
    });
    LibcurlFetcherEngine engine(bus);
    engine.start(transfer("a", server.url("/large.bin")));
    ASSERT_TRUE(poll_until(engine, [&] { return engine.stats("a")->downloaded_bytes > 500000; }));
    engine.pause("a");
    ASSERT_EQ(engine.status("a"), TransferStatus::Paused);
    const auto paused_at = engine.stats("a")->downloaded_bytes;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EXPECT_EQ(engine.stats("a")->downloaded_bytes, paused_at);
    engine.resume("a");
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Completed) << engine.error("a");
    EXPECT_TRUE(read_file(directory.path / "large.bin") == content);
    const auto requests = server.requests();
    ASSERT_EQ(requests.size(), 2u);
    EXPECT_NE(requests[1].header("Range"), "");
}

TEST_F(FetcherEngineTest, ContinuesAfterRestart)
{
    const auto content = random_bytes(3000000);
    HttpServer server([&](const Request& request) {
        auto response = HttpServer::file(request, content);
        response.piece_delay = std::chrono::milliseconds(20);
        return response;
    });
    const auto item = transfer("a", server.url("/large.bin"));
    {
        LibcurlFetcherEngine engine(bus);
        engine.start(item);
        ASSERT_TRUE(poll_until(engine, [&] { return engine.stats("a")->downloaded_bytes > 500000; }));
    }
    LibcurlFetcherEngine engine(bus);
    engine.start(item);
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Completed) << engine.error("a");
    EXPECT_TRUE(read_file(directory.path / "large.bin") == content);
    EXPECT_NE(server.requests().back().header("Range"), "");
}

TEST_F(FetcherEngineTest, StartsOverWhenTheRemoteFileChanged)
{
    const auto old_content = random_bytes(200000, 1), new_content = random_bytes(200000, 2);
    std::atomic<int> count{0};
    HttpServer server([&](const Request& request) {
        if (count++ > 0) return HttpServer::file(request, new_content, "\"v2\"");
        auto response = HttpServer::file(request, old_content, "\"v1\"");
        response.cut_after = 90000;
        return response;
    });
    LibcurlFetcherEngine engine(bus);
    engine.start(transfer("a", server.url("/file.bin")));
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Completed) << engine.error("a");
    EXPECT_TRUE(read_file(directory.path / "file.bin") == new_content);
}

TEST_F(FetcherEngineTest, RetriesWhenTheConnectionDrops)
{
    const auto content = random_bytes(200000);
    std::atomic<int> count{0};
    HttpServer server([&](const Request& request) {
        auto response = HttpServer::file(request, content);
        if (count++ == 0) response.cut_after = 90000;
        return response;
    });
    LibcurlFetcherEngine engine(bus);
    engine.start(transfer("a", server.url("/file.bin")));
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Completed) << engine.error("a");
    EXPECT_TRUE(read_file(directory.path / "file.bin") == content);
}

TEST_F(FetcherEngineTest, ReportsMissingFileWithoutSavingTheErrorPage)
{
    HttpServer server([](const Request&) { return Response{404, "<h1>Not found</h1>"}; });
    LibcurlFetcherEngine engine(bus);
    engine.start(transfer("a", server.url("/missing.bin")));
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Failed);
    EXPECT_NE(engine.error("a").find("404"), std::string::npos);
    EXPECT_TRUE(std::filesystem::is_empty(directory.path));  // Nor an empty partial file
}

TEST_F(FetcherEngineTest, ReportsUnusableDestination)
{
    HttpServer server([](const Request& request) { return HttpServer::file(request, "content"); });
    std::ofstream(directory.path / "file") << "in the way";
    auto item = transfer("a", server.url("/file.bin"));
    item.destination = (directory.path / "file" / "sub").string() + "/";
    LibcurlFetcherEngine engine(bus);
    engine.start(item);
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Failed);
    EXPECT_FALSE(engine.error("a").empty());
}

TEST_F(FetcherEngineTest, UsesServerFilenameButStaysInsideDestination)
{
    HttpServer server([](const Request& request) {
        auto response = HttpServer::file(request, "content");
        response.headers["Content-Disposition"] = "attachment; filename=\"../../escape.txt\"";
        return response;
    });
    LibcurlFetcherEngine engine(bus);
    engine.start(transfer("a", server.url("/get.php?id=1")));
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Completed) << engine.error("a");
    EXPECT_EQ(directory.files(), std::vector<std::string>{"escape.txt"});
}

TEST_F(FetcherEngineTest, NeverOverwritesAnotherFile)
{
    std::ofstream(directory.path / "file.txt") << "mine";
    HttpServer server([](const Request& request) { return HttpServer::file(request, "theirs"); });
    LibcurlFetcherEngine engine(bus);
    engine.start(transfer("a", server.url("/file.txt")));
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Completed) << engine.error("a");
    EXPECT_EQ(read_file(directory.path / "file.txt"), "mine");
    EXPECT_EQ(read_file(directory.path / "file (1).txt"), "theirs");
}

TEST_F(FetcherEngineTest, CancelRemovesPartialFiles)
{
    const auto content = random_bytes(3000000);
    HttpServer server([&](const Request& request) {
        auto response = HttpServer::file(request, content);
        response.piece_delay = std::chrono::milliseconds(20);
        return response;
    });
    LibcurlFetcherEngine engine(bus);
    engine.start(transfer("a", server.url("/large.bin")));
    ASSERT_TRUE(poll_until(engine, [&] { return engine.stats("a")->downloaded_bytes > 100000; }));
    engine.cancel("a");
    EXPECT_EQ(engine.status("a"), TransferStatus::Failed);
    EXPECT_TRUE(directory.files().empty());
    engine.resume("a");  // A cancelled transfer cannot be resumed
    EXPECT_EQ(engine.status("a"), TransferStatus::Failed);
}

TEST_F(FetcherEngineTest, HonoursRateLimit)
{
    const auto content = random_bytes(400000);
    HttpServer server([&](const Request& request) { return HttpServer::file(request, content); });
    LibcurlFetcherEngine engine(bus);
    engine.set_limits("a", {.max_download_rate = 200000});
    const auto started = std::chrono::steady_clock::now();
    engine.start(transfer("a", server.url("/file.bin")));
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Completed) << engine.error("a");
    EXPECT_GT(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(900));
}

TEST_F(FetcherEngineTest, AppliesRateLimitChangedWhileRunning)
{
    const auto content = random_bytes(8000000);
    HttpServer server([&](const Request& request) {
        auto response = HttpServer::file(request, content);
        response.piece_delay = std::chrono::milliseconds(20);
        return response;
    });
    LibcurlFetcherEngine engine(bus);
    engine.start(transfer("a", server.url("/file.bin")));
    ASSERT_TRUE(poll_until(engine, [&] { return engine.stats("a")->downloaded_bytes > 500000; }));
    engine.set_limits("a", {.max_download_rate = 200000});
    std::this_thread::sleep_for(std::chrono::seconds(1));  // Data already in socket buffers may still arrive
    const auto before = engine.stats("a")->downloaded_bytes;
    std::this_thread::sleep_for(std::chrono::seconds(3));
    const auto received = engine.stats("a")->downloaded_bytes - before;
    EXPECT_GT(received, 200000);
    EXPECT_LT(received, 1000000);
}

TEST_F(FetcherEngineTest, SendsOnlyTheOwnersCookiesForTheHost)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);
    ASSERT_EQ(sqlite3_exec(database.handle(),
        "INSERT INTO user_cookies(id,user_id,name,value,domain) VALUES"
        "('1','user','mine','yes','127.0.0.1'),('2','other','theirs','no','127.0.0.1'),('3','user','elsewhere','no','example.com')",
        nullptr, nullptr, nullptr), SQLITE_OK);
    tf::infrastructure::persistence::SqliteUserCookieRepository cookies(database);
    HttpServer server([](const Request& request) { return HttpServer::file(request, "content"); });
    LibcurlFetcherEngine engine(bus, &cookies);
    engine.start(transfer("a", server.url("/file.txt")));
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Completed) << engine.error("a");
    EXPECT_EQ(server.requests().front().header("Cookie"), "mine=yes");
}

TEST(FetcherProtocols, CurlSupportsAllThatAreOffered)
{
    std::set<std::string> supported;
    for (const char* const* name = curl_version_info(CURLVERSION_NOW)->protocols; *name; ++name) supported.insert(*name);
    std::istringstream offered(tf::infrastructure::HttpClient::kProtocols);
    for (std::string name; std::getline(offered, name, ',');) EXPECT_TRUE(supported.contains(name)) << name;
}

namespace
{
// Runs ssh_server.py for as long as it exists
class SshServer
{
public:
    SshServer(const std::filesystem::path& folder, const std::filesystem::path& key, int wanted_port = 0) : log_(key.string() + ".log")
    {
        int ends[2];
        if (::pipe(ends) != 0) return;
        const auto number = std::to_string(wanted_port);
        process_ = ::fork();
        if (process_ == 0)
        {
            ::dup2(ends[1], STDOUT_FILENO);
            ::execlp("python3", "python3", FS_SSH_SERVER, folder.c_str(), key.c_str(), number.c_str(), nullptr);
            ::_exit(127);
        }
        ::close(ends[1]);
        char text[16]{};
        if (::read(ends[0], text, sizeof text - 1) > 0) port = std::atoi(text);
        ::close(ends[0]);
    }
    ~SshServer()
    {
        if (process_ <= 0) return;
        ::kill(process_, SIGKILL);
        ::waitpid(process_, nullptr, 0);
    }

    std::string url(const std::string& scheme, const std::string& path, const std::string& password = "pass%20word") const
    {
        return scheme + "://user:" + password + "@127.0.0.1:" + std::to_string(port) + path;
    }
    std::vector<std::string> log() const
    {
        std::vector<std::string> lines;
        std::ifstream file(log_);
        for (std::string line; std::getline(file, line);) lines.push_back(line);
        return lines;
    }

    int port{0};

private:
    std::string log_;
    pid_t process_{-1};
};

class SshFetcherTest : public FetcherEngineTest
{
protected:
    void SetUp() override
    {
        if (std::system("python3 -c 'import paramiko' 2>/dev/null") != 0) GTEST_SKIP() << "python3 has no paramiko";
        std::filesystem::create_directory(remote.path / "files");
        tf::infrastructure::HttpClient::set_known_hosts(remote.path / "known_hosts");
    }
    void write(const std::string& name, const std::string& content) { std::ofstream(remote.path / "files" / name, std::ios::binary) << content; }

    TemporaryDirectory remote;
};
}

TEST_F(SshFetcherTest, DownloadsOverSftpAndScp)
{
    const auto content = random_bytes(700000);
    write("my file.bin", content);
    SshServer server(remote.path / "files", remote.path / "key");
    ASSERT_GT(server.port, 0);
    LibcurlFetcherEngine engine(bus);
    for (const std::string scheme : {"sftp", "scp"})
    {
        engine.start(transfer(scheme, server.url(scheme, "/my%20file.bin")));
        ASSERT_EQ(wait_for_end(engine, scheme), TransferStatus::Completed) << engine.error(scheme);
        EXPECT_TRUE(read_file(*engine.output_path(scheme)) == content) << scheme;
        EXPECT_EQ(engine.stats(scheme)->total_bytes, 700000) << scheme;
    }
    EXPECT_EQ(directory.files().size(), 2u);

    engine.start(transfer("missing", server.url("sftp", "/missing.bin")));
    EXPECT_EQ(wait_for_end(engine, "missing"), TransferStatus::Failed);
    engine.start(transfer("password", server.url("sftp", "/my%20file.bin", "wrong")));
    EXPECT_EQ(wait_for_end(engine, "password"), TransferStatus::Failed);
    EXPECT_EQ(directory.files().size(), 2u);
}

TEST_F(SshFetcherTest, ContinuesAnSftpDownloadAfterAPause)
{
    const auto content = random_bytes(6000000);
    write("slow.bin", content);
    SshServer server(remote.path / "files", remote.path / "key");
    ASSERT_GT(server.port, 0);
    LibcurlFetcherEngine engine(bus);
    engine.start(transfer("a", server.url("sftp", "/slow.bin")));
    ASSERT_TRUE(poll_until(engine, [&] { return engine.stats("a")->downloaded_bytes > 500000; }));
    engine.pause("a");
    ASSERT_EQ(engine.status("a"), TransferStatus::Paused);
    engine.resume("a");
    ASSERT_EQ(wait_for_end(engine, "a"), TransferStatus::Completed) << engine.error("a");
    EXPECT_TRUE(read_file(directory.path / "slow.bin") == content);
    const auto log = server.log();
    ASSERT_EQ(log.size(), 4u);  // Two sign-ins, two reads
    EXPECT_EQ(log[1], "read 0");
    EXPECT_GT(std::atoi(log[3].substr(5).c_str()), 500000);
}

TEST_F(SshFetcherTest, RefusesAServerWhoseKeyChanged)
{
    write("a.bin", "content");
    LibcurlFetcherEngine engine(bus);
    int port = 0;
    {
        SshServer server(remote.path / "files", remote.path / "key");
        ASSERT_GT(port = server.port, 0);
        for (const std::string id : {"first", "again"})
        {
            engine.start(transfer(id, server.url("sftp", "/a.bin")));
            ASSERT_EQ(wait_for_end(engine, id), TransferStatus::Completed) << engine.error(id);
        }
    }
    SshServer impostor(remote.path / "files", remote.path / "other-key", port);
    ASSERT_EQ(impostor.port, port);
    engine.start(transfer("impostor", impostor.url("sftp", "/a.bin")));
    EXPECT_EQ(wait_for_end(engine, "impostor"), TransferStatus::Failed);
    EXPECT_NE(engine.error("impostor").find("SSH key has changed"), std::string::npos) << engine.error("impostor");
    EXPECT_TRUE(impostor.log().empty());  // The password was never sent
}
