#include <gtest/gtest.h>

#include "../src/infrastructure/engines/ed2k_engine.hpp"
#include "../src/infrastructure/events/in_memory_event_bus.hpp"
#include "engine_test_support.hpp"

using namespace tf::domain;
using namespace tf::infrastructure::engines;
using namespace tf::infrastructure::events;
using namespace tf::test;

namespace
{
constexpr std::size_t kPart = 9728000;

std::string hex(const ed2k::Hash& hash)
{
    std::string text;
    for (const auto byte : hash) { char digits[3]; std::snprintf(digits, sizeof digits, "%02X", byte); text += digits; }
    return text;
}

std::vector<ed2k::Hash> part_hashes(const std::string& content)
{
    std::vector<ed2k::Hash> hashes;
    for (std::size_t start = 0; start <= content.size(); start += kPart)
        hashes.push_back(ed2k::Md4::of(content.data() + start, std::min(kPart, content.size() - start)));
    return hashes;
}

ed2k::Hash file_hash(const std::string& content)
{
    const auto hashes = part_hashes(content);
    return hashes.size() == 1 ? hashes[0] : ed2k::Md4::of(hashes.data(), hashes.size() * 16);
}

// A client sharing one file. It can also make callers queue, and then connect
// to them when it is their turn, as busy eD2k clients do.
class Peer
{
public:
    explicit Peer(std::string content, bool corrupt = false, bool queue = false)
        : content_(std::move(content)), hash_(file_hash(content_)), corrupt_(corrupt), queue_(queue), socket_(listen_on_loopback(port))
    {
        thread_ = std::thread([this] {
            while (!stop_)
            {
                pollfd entry{socket_, POLLIN, 0};
                if (::poll(&entry, 1, 50) <= 0) continue;
                const int client = ::accept4(socket_, nullptr, nullptr, SOCK_NONBLOCK);
                workers_.emplace_back([this, client] {
                    try { ed2k::Connection connection(client, stop_); serve(connection, queue_); }
                    catch (const std::exception&) {}
                });
            }
        });
    }
    ~Peer()
    {
        stop_ = true;
        thread_.join();
        for (auto& worker : workers_) worker.join();
        ::close(socket_);
    }
    std::string link(bool with_source = true) const
    {
        return "ed2k://|file|My%20file.bin|" + std::to_string(content_.size()) + "|" + hex(hash_) + "|/" +
            (with_source ? "|sources,127.0.0.1:" + std::to_string(port) + "|/" : "");
    }
    ed2k::Hash hash() const { return hash_; }

    std::uint16_t port{0};
    std::atomic<int> parts_served{0};

private:
    void serve(ed2k::Connection& connection, bool queue)
    {
        std::uint16_t caller = 0;
        while (true)
        {
            const auto packet = connection.receive(std::chrono::seconds(10));
            if (!packet) return;
            ed2k::Reader reader(packet->payload);
            ed2k::Writer hash;
            hash.hash(hash_);
            switch (packet->opcode)
            {
                case 0x01:
                    reader.u8(); reader.hash(); reader.u32();
                    caller = reader.u16();
                    connection.send(ed2k::kEdonkey, 0x4C, ed2k::Writer().hash({}).u32(1).u16(port).u32(0).u32(0).u16(0).data);
                    break;
                case 0x4F: connection.send(ed2k::kEdonkey, 0x50, hash.u16(0).data); break;
                case 0x51:
                {
                    const auto hashes = part_hashes(content_);
                    hash.u16(static_cast<std::uint16_t>(hashes.size()));
                    for (const auto& part : hashes) hash.hash(part);
                    connection.send(ed2k::kEdonkey, 0x52, hash.data);
                    break;
                }
                case 0x54:
                    if (queue) { call_back(caller); return; }
                    connection.send(ed2k::kEdonkey, 0x55);
                    break;
                case 0x47:
                {
                    reader.hash();
                    std::array<std::uint32_t, 3> from, to;
                    for (auto& value : from) value = reader.u32();
                    for (auto& value : to) value = reader.u32();
                    for (int i = 0; i < 3; ++i)
                        for (auto position = from[i]; position < to[i];)
                        {
                            const auto end = std::min(position + 10240, to[i]);
                            auto data = content_.substr(position, end - position);
                            if (corrupt_) data[0] ^= 1;
                            connection.send(ed2k::kEdonkey, 0x46, ed2k::Writer().hash(hash_).u32(position).u32(end).raw(data.data(), data.size()).data);
                            position = end;
                        }
                    ++parts_served;
                    break;
                }
                default: break;
            }
        }
    }

    void call_back(std::uint16_t caller)
    {
        in_addr loopback;
        loopback.s_addr = htonl(INADDR_LOOPBACK);
        auto connection = ed2k::Connection::open({loopback.s_addr, caller}, stop_, std::chrono::seconds(5));
        connection.send(ed2k::kEdonkey, 0x01, ed2k::Writer().u8(16).hash({}).u32(1).u16(port).u32(0).u32(0).u16(0).data);
        connection.send(ed2k::kEdonkey, 0x55);
        serve(connection, false);
    }

    std::string content_;
    ed2k::Hash hash_;
    bool corrupt_, queue_;
    std::atomic<bool> stop_{false};
    int socket_;
    std::vector<std::thread> workers_;
    std::thread thread_;
};

class Ed2kEngineTest : public ::testing::Test
{
protected:
    Transfer transfer(const std::string& source)
    {
        Transfer result;
        result.id = "e";
        result.source = source;
        result.destination = directory.path.string() + "/";
        return result;
    }
    TemporaryDirectory directory;
    InMemoryEventBus bus;
};
} // namespace

TEST(Ed2kProtocol, Md4MatchesPublishedVectors)
{
    // RFC 1320, appendix A.5
    const std::pair<std::string, std::string> vectors[] = {
        {"", "31D6CFE0D16AE931B73C59D7E0C089C0"}, {"abc", "A448017AAF21D8525FC10AE87AA6729D"},
        {"12345678901234567890123456789012345678901234567890123456789012345678901234567890", "E33B4DDC9C38F2199C3E7B164FCC0536"}};
    for (const auto& [text, expected] : vectors) EXPECT_EQ(hex(ed2k::Md4::of(text.data(), text.size())), expected);
}

TEST(Ed2kProtocol, ParsesLinks)
{
    const auto link = ed2k::parse_link("ed2k://|file|A%20b.iso|1234|31D6CFE0D16AE931B73C59D7E0C089C0|h=ABC|/|sources,1.2.3.4:4662,5.6.7.8:80|/");
    ASSERT_TRUE(link);
    EXPECT_EQ(link->name, "A b.iso");
    EXPECT_EQ(link->size, 1234u);
    EXPECT_EQ(hex(link->hash), "31D6CFE0D16AE931B73C59D7E0C089C0");
    EXPECT_EQ(link->sources, (std::vector<std::string>{"1.2.3.4:4662", "5.6.7.8:80"}));
    for (const auto* bad : {"", "ed2k://", "ed2k://|server|1.2.3.4|4661|/", "ed2k://|file|x|0|31D6CFE0D16AE931B73C59D7E0C089C0|/",
                            "ed2k://|file|x|10|abc|/", "ed2k://|file|x|-1|31D6CFE0D16AE931B73C59D7E0C089C0|/"})
        EXPECT_FALSE(ed2k::parse_link(bad)) << bad;
}

TEST_F(Ed2kEngineTest, DownloadsSmallFile)
{
    const auto content = random_bytes(700000);
    Peer peer(content);
    Ed2kEngine engine(bus, {.port = 0, .servers = {}});
    engine.start(transfer(peer.link()));
    ASSERT_EQ(wait_for_end(engine, "e"), TransferStatus::Completed) << engine.error("e");
    EXPECT_TRUE(read_file(directory.path / "My file.bin") == content);
    EXPECT_EQ(directory.files().size(), 1u);
}

TEST_F(Ed2kEngineTest, DownloadsFileOfSeveralParts)
{
    const auto content = random_bytes(kPart + 500000);
    Peer peer(content);
    Ed2kEngine engine(bus, {.port = 0, .servers = {}});
    engine.start(transfer(peer.link()));
    ASSERT_EQ(wait_for_end(engine, "e"), TransferStatus::Completed) << engine.error("e");
    EXPECT_TRUE(read_file(directory.path / "My file.bin") == content);
}

TEST_F(Ed2kEngineTest, HandlesFileOfExactlyOnePart)
{
    const auto content = random_bytes(kPart);
    Peer peer(content);
    Ed2kEngine engine(bus, {.port = 0, .servers = {}});
    engine.start(transfer(peer.link()));
    ASSERT_EQ(wait_for_end(engine, "e"), TransferStatus::Completed) << engine.error("e");
    EXPECT_TRUE(read_file(directory.path / "My file.bin") == content);
}

TEST_F(Ed2kEngineTest, WaitsInQueueUntilCalledBack)
{
    const auto content = random_bytes(300000);
    Peer peer(content, false, true);
    Ed2kEngine engine(bus, {.port = 0, .servers = {}});
    engine.start(transfer(peer.link()));
    ASSERT_EQ(wait_for_end(engine, "e"), TransferStatus::Completed) << engine.error("e");
    EXPECT_TRUE(read_file(directory.path / "My file.bin") == content);
}

TEST_F(Ed2kEngineTest, NeverAcceptsCorruptData)
{
    Peer peer(random_bytes(300000), true);
    Ed2kEngine engine(bus, {.port = 0, .servers = {}});
    engine.start(transfer(peer.link()));
    ASSERT_TRUE(poll_until(engine, [&] { return peer.parts_served >= 2; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    engine.poll();
    EXPECT_EQ(engine.status("e"), TransferStatus::Running);
    EXPECT_EQ(engine.stats("e")->downloaded_bytes, 0);
    EXPECT_FALSE(std::filesystem::exists(directory.path / "My file.bin"));
}

TEST_F(Ed2kEngineTest, KeepsVerifiedPartsAcrossPauseAndRestart)
{
    const auto content = random_bytes(kPart + 4000000);  // The rest leaves time to pause
    Peer peer(content);
    const auto item = transfer(peer.link());
    std::int64_t kept = 0;
    {
        Ed2kEngine engine(bus, {.port = 0, .servers = {}});
        engine.set_limits("e", {.max_download_rate = 12000000});
        engine.start(item);
        ASSERT_TRUE(poll_until(engine, [&] { return std::filesystem::exists(directory.path / ".tf-e.parts"); }));
        engine.pause("e");
        ASSERT_EQ(engine.status("e"), TransferStatus::Paused);
    }
    Ed2kEngine engine(bus, {.port = 0, .servers = {}});
    const int served = peer.parts_served;
    engine.start(item);
    ASSERT_EQ(wait_for_end(engine, "e"), TransferStatus::Completed) << engine.error("e");
    kept = peer.parts_served - served;
    EXPECT_LT(kept, served);  // Only the last, smaller part was requested again
    EXPECT_TRUE(read_file(directory.path / "My file.bin") == content);
}

TEST_F(Ed2kEngineTest, FindsSourcesThroughAServer)
{
    const auto content = random_bytes(300000);
    Peer peer(content);
    std::uint16_t port = 0;
    const int socket = listen_on_loopback(port);
    std::atomic<bool> stop{false};
    std::thread server([&] {
        try
        {
            ed2k::Connection connection(::accept4(socket, nullptr, nullptr, SOCK_NONBLOCK), stop);
            while (const auto packet = connection.receive(std::chrono::seconds(15)))
            {
                in_addr loopback;
                loopback.s_addr = htonl(INADDR_LOOPBACK);
                if (packet->opcode == 0x01) connection.send(ed2k::kEdonkey, 0x40, ed2k::Writer().u32(0x0100007F).data);
                if (packet->opcode == 0x19)
                    connection.send(ed2k::kEdonkey, 0x42, ed2k::Writer().hash(peer.hash()).u8(1).address(loopback.s_addr).u16(peer.port).data);
            }
        }
        catch (const std::exception&) {}
    });
    Ed2kEngine engine(bus, {.port = 0, .servers = {"127.0.0.1:" + std::to_string(port)}});
    engine.start(transfer(peer.link(false)));
    EXPECT_EQ(wait_for_end(engine, "e"), TransferStatus::Completed) << engine.error("e");
    stop = true;
    server.join();
    ::close(socket);
    EXPECT_TRUE(read_file(directory.path / "My file.bin") == content);
}

TEST_F(Ed2kEngineTest, ExplainsWhenAFileCannotBeFound)
{
    Ed2kEngine engine(bus, {.port = 0, .servers = {}});
    engine.start(transfer("ed2k://|file|x|10|31D6CFE0D16AE931B73C59D7E0C089C0|/"));
    ASSERT_EQ(wait_for_end(engine, "e"), TransferStatus::Failed);
    EXPECT_NE(engine.error("e").find("no eD2k servers"), std::string::npos);
    engine.forget(transfer("x"));
    engine.start(transfer("ed2k://nonsense"));
    ASSERT_EQ(wait_for_end(engine, "e"), TransferStatus::Failed);
    EXPECT_NE(engine.error("e").find("not a valid"), std::string::npos);
}
