#include <gtest/gtest.h>

#include "../src/infrastructure/engines/usenet_engine.hpp"
#include "../src/infrastructure/events/in_memory_event_bus.hpp"
#include "engine_test_support.hpp"

using namespace tf::domain;
using namespace tf::infrastructure::engines;
using namespace tf::infrastructure::events;
using namespace tf::test;

namespace
{
constexpr std::size_t kPiece = 100000;

std::string yenc(const std::string& name, const std::string& content, std::size_t start, std::size_t size)
{
    const auto data = content.substr(start, size);
    char crc[16];
    std::snprintf(crc, sizeof crc, "%08lx", ::crc32(0, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size())));
    std::string text = "=ybegin part=" + std::to_string(start / kPiece + 1) + " line=128 size=" + std::to_string(content.size()) + " name=" + name +
        "\r\n=ypart begin=" + std::to_string(start + 1) + " end=" + std::to_string(start + data.size()) + "\r\n";
    std::string line;
    const auto end_line = [&] { text += (line.starts_with('.') ? "." : "") + line + "\r\n"; line.clear(); };
    for (const char byte : data)
    {
        const auto value = static_cast<unsigned char>(byte + 42);
        if (value == 0 || value == '\n' || value == '\r' || value == '=') { line += '='; line += static_cast<char>(value + 64); }
        else line += static_cast<char>(value);
        if (line.size() >= 128) end_line();
    }
    if (!line.empty()) end_line();
    return text + "=yend size=" + std::to_string(data.size()) + " part=1 pcrc32=" + crc + "\r\n";
}

// A news server that asks for a password.
class NewsServer
{
public:
    explicit NewsServer(int most_connections = 100) : most_(most_connections), socket_(listen_on_loopback(port))
    {
        thread_ = std::thread([this] {
            while (!stop_)
            {
                pollfd entry{socket_, POLLIN, 0};
                if (::poll(&entry, 1, 50) <= 0) continue;
                const int client = ::accept(socket_, nullptr, nullptr);
                clients_.emplace_back([this, client] { serve(client); ::close(client); });
            }
        });
    }
    ~NewsServer()
    {
        stop_ = true;
        thread_.join();
        for (auto& client : clients_) client.join();
        ::close(socket_);
    }

    // Post a file and return its entry for an NZB file.
    std::string post(const std::string& name, const std::string& content, const std::string& posted_name = "")
    {
        std::string xml = "<file poster=\"a > b\" subject=\"[1/1] - &quot;" + (posted_name.empty() ? name : posted_name) +
            "&quot; yEnc (1/9)\"><groups><group>alt.test</group></groups><segments>";
        for (std::size_t start = 0, number = 1; start < content.size(); start += kPiece, ++number)
        {
            const auto id = name + "-" + std::to_string(number) + "&x@test";
            std::lock_guard lock(mutex_);
            articles_[id] = yenc(name, content, start, kPiece);
            xml += "<segment bytes=\"" + std::to_string(articles_[id].size()) + "\" number=\"" + std::to_string(number) + "\">" +
                name + "-" + std::to_string(number) + "&amp;x@test</segment>";
        }
        return xml + "</segments></file>";
    }
    void lose(const std::string& name, int number) { std::lock_guard lock(mutex_); articles_.erase(name + "-" + std::to_string(number) + "&x@test"); }
    void corrupt(const std::string& name, int number) { std::lock_guard lock(mutex_); articles_[name + "-" + std::to_string(number) + "&x@test"][300] ^= 1; }
    int asked(const std::string& name)
    {
        std::lock_guard lock(mutex_);
        int count = 0;
        for (const auto& [id, times] : asked_) if (id.starts_with(name)) count += times;
        return count;
    }
    UsenetOptions options(int connections = 4) const { return {{"127.0.0.1", port, false, "ann", "secret", connections}, true}; }

    std::uint16_t port{0};
    std::atomic<int> connections{0}, most_seen{0};
    std::atomic<bool> drop_connections{false};

private:
    void serve(int client)
    {
        const auto say = [&](const std::string& text) { (void)::send(client, text.data(), text.size(), MSG_NOSIGNAL); };
        struct Count { std::atomic<int>& value; ~Count() { --value; } } count{connections};
        const int now = ++connections;
        if (now > most_) { say("502 Too many connections\r\n"); return; }
        most_seen = std::max(most_seen.load(), now);
        say("200 hello\r\n");
        std::string buffer;
        bool signed_in = false;
        while (!stop_)
        {
            pollfd entry{client, POLLIN, 0};
            if (::poll(&entry, 1, 50) <= 0) continue;
            char chunk[4096];
            const auto size = ::recv(client, chunk, sizeof chunk, 0);
            if (size <= 0) return;
            buffer.append(chunk, static_cast<std::size_t>(size));
            const auto end = buffer.find("\r\n");
            if (end == std::string::npos) continue;
            const auto line = buffer.substr(0, end);
            buffer.erase(0, end + 2);
            if (line == "AUTHINFO USER ann") say("381 more\r\n");
            else if (line == "AUTHINFO PASS secret") { signed_in = true; say("281 ok\r\n"); }
            else if (line.starts_with("AUTHINFO")) say("481 Wrong password\r\n");
            else if (!signed_in) say("480 sign in\r\n");
            else if (line.starts_with("BODY <"))
            {
                const auto id = line.substr(6, line.size() - 7);
                std::string text;
                {
                    std::lock_guard lock(mutex_);
                    ++asked_[id];
                    if (const auto it = articles_.find(id); it != articles_.end()) text = it->second;
                }
                if (drop_connections.exchange(false)) { say("222 body\r\n" + text.substr(0, 50)); return; }
                say(text.empty() ? "430 No such article\r\n" : "222 body\r\n" + text + ".\r\n");
            }
            else say("500 what\r\n");
        }
    }

    const int most_;
    int socket_;
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    std::map<std::string, std::string> articles_;
    std::map<std::string, int> asked_;
    std::vector<std::thread> clients_;
    std::thread thread_;
};

bool have(const std::string& program)
{
    return std::system(("command -v " + program + " >/dev/null 2>&1").c_str()) == 0;
}

class UsenetEngineTest : public ::testing::Test
{
protected:
    Transfer transfer(const std::string& entries, const std::string& head = "")
    {
        const auto path = uploads.path / "nzb-0123456789abcdef-My show.nzb";
        std::ofstream(path) << "<?xml version=\"1.0\"?><!DOCTYPE nzb><nzb xmlns=\"x\"><head>" << head << "</head>" << entries << "</nzb>";
        Transfer result;
        result.id = "u";
        result.source = path.string();
        result.destination = directory.path.string() + "/";
        return result;
    }
    // Run a program in a folder to make test data.
    static void make(const std::filesystem::path& folder, const std::string& command)
    {
        ASSERT_EQ(std::system(("cd '" + folder.string() + "' && " + command + " >/dev/null 2>&1").c_str()), 0) << command;
    }
    TemporaryDirectory directory, uploads, work;
    InMemoryEventBus bus;
};
}

TEST(UsenetProtocol, ReadsNzbFiles)
{
    const auto nzb = usenet::parse_nzb("<nzb><head><meta type=\"password\">a&amp;b</meta></head><!-- <file> -->"
        "<file subject='x &quot;a b.rar&quot; yEnc (1/2)'><segments><segment bytes=\"5\" number=\"1\">a@b</segment>"
        "<segment bytes=\"5\" number=\"2\">evil\r\nQUIT</segment></segments></file><file subject=\"none.bin (1/1)\"><segments/></file></nzb>");
    EXPECT_EQ(nzb.password, "a&b");
    ASSERT_EQ(nzb.files.size(), 1u);
    EXPECT_EQ(nzb.files[0].name, "a b.rar");
    ASSERT_EQ(nzb.files[0].segments.size(), 1u) << "line breaks would be commands to the server";
    EXPECT_THROW(usenet::parse_nzb("<html>limit reached</html>"), std::runtime_error);
    EXPECT_THROW(usenet::parse_nzb("<nzb></nzb>"), std::runtime_error);
}

TEST(UsenetProtocol, DecodesAndChecksArticles)
{
    const auto content = random_bytes(3 * kPiece);
    const auto text = yenc("../../evil.bin", content, kPiece, kPiece);
    const auto article = usenet::decode_yenc(text);
    ASSERT_TRUE(article);
    EXPECT_EQ(article->name, "evil.bin");
    EXPECT_EQ(article->offset, kPiece);
    EXPECT_TRUE(article->data == content.substr(kPiece, kPiece));
    auto bad = text;
    bad[500] ^= 1;
    EXPECT_FALSE(usenet::decode_yenc(bad));
    EXPECT_FALSE(usenet::decode_yenc(text.substr(0, text.size() / 2)));
    EXPECT_FALSE(usenet::decode_yenc("begin 644 file\r\n"));
}

TEST(UsenetProtocol, KnowsNzbSources)
{
    using namespace tf::application;
    for (const auto* source : {"/uploads/a.nzb", "https://x.example/a.NZB", "https://x.example/getnzb/1.nzb&i=1&r=key",
                               "https://x.example/api?t=get&id=1&apikey=2", "https://x.example/dl?id=1#.nzb"})
        EXPECT_EQ(classify_source(source), SourceType::Usenet) << source;
    for (const auto* source : {"https://x.example/a.nzb.zip", "https://x.example/api?t=search&q=a", "ftp://x.example/a.nzb"})
        EXPECT_EQ(classify_source(source), SourceType::Fetch) << source;
    EXPECT_EQ(nzb_title("/uploads/nzb-0123456789abcdef-My show.nzb"), "My show");
    EXPECT_EQ(nzb_title("/downloads/Other.nzb"), "Other");
}

TEST_F(UsenetEngineTest, DownloadsFilesIntoAFolder)
{
    NewsServer server;
    const auto content = random_bytes(1234567), small = random_bytes(50, 2);
    UsenetEngine engine(bus, server.options());
    engine.start(transfer(server.post("a.bin", content) + server.post("b.txt", small)));
    ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Completed) << engine.error("u");
    EXPECT_EQ(engine.output_path("u"), (directory.path / "My show").string());
    EXPECT_TRUE(read_file(directory.path / "My show/a.bin") == content);
    EXPECT_TRUE(read_file(directory.path / "My show/b.txt") == small);
    EXPECT_EQ(directory.files(), std::vector<std::string>{"My show"}) << "nothing temporary is left";
    EXPECT_EQ(engine.stats("u")->total_bytes, 1234617);
    EXPECT_LE(server.most_seen, 4);
}

TEST_F(UsenetEngineTest, SurvivesLostConnectionsAndAStricterServer)
{
    NewsServer server(2);  // Fewer connections than the settings say
    server.drop_connections = true;
    const auto content = random_bytes(900000);
    UsenetEngine engine(bus, server.options(6));
    engine.start(transfer(server.post("a.bin", content)));
    ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Completed) << engine.error("u");
    EXPECT_TRUE(read_file(directory.path / "My show/a.bin") == content);
}

TEST_F(UsenetEngineTest, ContinuesAfterARestart)
{
    NewsServer server;
    const auto content = random_bytes(3000000);
    const auto item = transfer(server.post("a.bin", content));
    {
        UsenetEngine engine(bus, server.options());
        engine.set_limits("u", {.max_download_rate = 2000000});
        engine.start(item);
        ASSERT_TRUE(poll_until(engine, [&] { return engine.stats("u")->downloaded_bytes > 800000; }));
    }
    {
        UsenetEngine engine(bus, server.options());  // Removing it removes the partial data.
        auto other = item;
        other.id = "gone";
        engine.set_limits("gone", {.max_download_rate = 1000000});
        engine.start(other);
        ASSERT_TRUE(poll_until(engine, [&] { return engine.stats("gone")->downloaded_bytes > 0; }));
        engine.forget(other);
        for (const auto& name : directory.files()) EXPECT_EQ(name.find("gone"), std::string::npos) << name;
    }
    const int before = server.asked("a.bin");
    UsenetEngine engine(bus, server.options());
    engine.start(item);
    ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Completed) << engine.error("u");
    EXPECT_TRUE(read_file(directory.path / "My show/a.bin") == content);
    EXPECT_LE(server.asked("a.bin") - before, 24) << "only pieces under way are asked for again";
}

TEST_F(UsenetEngineTest, SaysWhatIsWrong)
{
    NewsServer server;
    const auto entry = server.post("a.bin", random_bytes(500000));
    server.lose("a.bin", 2);
    server.corrupt("a.bin", 3);
    const auto item = transfer(entry);
    auto options = server.options();
    UsenetEngine engine(bus, {});
    engine.start(item);
    ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Failed);
    EXPECT_NE(engine.error("u").find("No Usenet server"), std::string::npos) << engine.error("u");

    options.server.password = "wrong";
    engine.configure(options);
    engine.start(item);
    ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Failed);
    EXPECT_NE(engine.error("u").find("481 Wrong password"), std::string::npos) << engine.error("u");
    EXPECT_TRUE(directory.files().empty());

    engine.configure(server.options());
    engine.start(item);
    ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Failed);
    EXPECT_NE(engine.error("u").find("2 of 5 pieces"), std::string::npos) << engine.error("u");
    EXPECT_TRUE(directory.files().empty()) << "useless data is not kept";

    // A retry asks again.
    server.post("a.bin", random_bytes(500000));
    engine.start(item);
    ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Completed) << engine.error("u");
}

TEST_F(UsenetEngineTest, ReadsTheListFromALink)
{
    NewsServer server;
    const auto content = random_bytes(200000);
    const auto list = read_file(transfer(server.post("a.bin", content)).source);
    HttpServer web([&](const Request& request) {
        return request.target.starts_with("/api") ? Response{200, list, {{"Content-Disposition", "attachment; filename=\"From the web.nzb\""}}}
                                                  : Response{200, "<html>Daily limit reached</html>"};
    });
    auto item = transfer("");
    item.source = web.url("/api?t=get&id=1&apikey=2");
    UsenetEngine engine(bus, server.options());
    engine.start(item);
    ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Completed) << engine.error("u");
    EXPECT_TRUE(read_file(directory.path / "From the web/a.bin") == content);
    EXPECT_EQ(directory.files().size(), 1u);
    engine.forget(item);
    item.source = web.url("/x.nzb");
    engine.start(item);
    ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Failed);
    EXPECT_NE(engine.error("u").find("not an NZB"), std::string::npos) << engine.error("u");
}

TEST_F(UsenetEngineTest, RepairsWithRecoveryDataOnlyWhenNeeded)
{
    if (!have("par2")) GTEST_SKIP() << "needs par2";
    const auto content = random_bytes(2000000);
    std::ofstream(work.path / "a.bin", std::ios::binary) << content;
    make(work.path, "par2 create -s100000 -c5 -n1 a.par2 a.bin");
    for (const bool damaged : {false, true})
    {
        NewsServer server;
        std::string entries;
        std::string volume;
        // The posted name of the file is scrambled; the recovery data knows the real one.
        for (const auto& name : work.files())
        {
            if (name.find(".vol") != std::string::npos) volume = name;
            entries += server.post(name == "a.bin" ? "x9f3" : name, read_file(work.path / name));
        }
        if (damaged) { server.lose("x9f3", 4); server.corrupt("x9f3", 9); }
        UsenetEngine engine(bus, server.options());
        const auto item = transfer(entries);
        engine.start(item);
        ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Completed) << engine.error("u");
        const std::filesystem::path result = *engine.output_path("u");
        EXPECT_TRUE(read_file(result / "a.bin") == content);
        EXPECT_EQ(std::distance(std::filesystem::directory_iterator(result), {}), 1) << "recovery files are removed";
        EXPECT_EQ(server.asked(volume) > 0, damaged);
    }
}

TEST_F(UsenetEngineTest, SaysWhenTheRecoveryDataIsNotEnough)
{
    if (!have("par2")) GTEST_SKIP() << "needs par2";
    std::ofstream(work.path / "a.bin", std::ios::binary) << random_bytes(1000000);
    make(work.path, "par2 create -s100000 -c1 -n1 a.par2 a.bin");
    NewsServer server;
    std::string entries;
    for (const auto& name : work.files()) entries += server.post(name, read_file(work.path / name));
    for (const int piece : {2, 5, 8}) server.lose("a.bin", piece);
    UsenetEngine engine(bus, server.options());
    engine.start(transfer(entries));
    ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Failed);
    EXPECT_NE(engine.error("u").find("3 of"), std::string::npos) << engine.error("u");
}

TEST_F(UsenetEngineTest, UnpacksArchives)
{
    if (!have("unar") || !have("python3")) GTEST_SKIP() << "needs unar and python3";
    const auto content = random_bytes(700000);
    std::ofstream(work.path / "film.mkv", std::ios::binary) << content;
    make(work.path, "python3 -m zipfile -c film.zip film.mkv");
    NewsServer server;
    UsenetEngine engine(bus, server.options());
    const auto item = transfer(server.post("film.zip", read_file(work.path / "film.zip")));
    engine.start(item);
    ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Completed) << engine.error("u");
    EXPECT_TRUE(read_file(directory.path / "My show/film.mkv") == content);
    EXPECT_FALSE(std::filesystem::exists(directory.path / "My show/film.zip"));

    auto keep = server.options();
    keep.unpack = false;
    engine.forget(item);
    engine.configure(keep);
    engine.start(item);
    ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Completed) << engine.error("u");
    EXPECT_TRUE(std::filesystem::exists(directory.path / "My show (1)/film.zip"));
}

TEST_F(UsenetEngineTest, NeverUnpacksOutsideItsFolder)
{
    if (!have("unar") || !have("python3")) GTEST_SKIP() << "needs unar and python3";
    make(work.path, "python3 -c \"import zipfile,stat\n"
        "z=zipfile.ZipFile('up.zip','w'); z.writestr('../../escaped.txt','x'); z.close()\n"
        "z=zipfile.ZipFile('link.zip','w'); i=zipfile.ZipInfo('l'); i.create_system=3; i.external_attr=(stat.S_IFLNK|0o777)<<16; z.writestr(i,'/etc'); z.close()\"");
    NewsServer server;
    std::string entries;
    for (const auto& name : work.files()) entries += server.post(name, read_file(work.path / name));
    UsenetEngine engine(bus, server.options());
    engine.start(transfer(entries));
    ASSERT_EQ(wait_for_end(engine, "u"), TransferStatus::Completed) << engine.error("u");
    EXPECT_FALSE(std::filesystem::exists(directory.path / "escaped.txt"));
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::symlink_status(directory.path / "My show/l")));
    EXPECT_TRUE(std::filesystem::exists(directory.path / "My show/up.zip")) << "the archive is kept";
    EXPECT_NE(read_file(directory.path / "My show/Not unpacked.txt").find("up.zip"), std::string::npos);
}
