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

// Sharing

namespace
{
std::string link_to(const std::string& name, const std::string& content, std::uint16_t port = 0)
{
    return "ed2k://|file|" + name + "|" + std::to_string(content.size()) + "|" + hex(file_hash(content)) + "|/" +
        (port ? "|sources,127.0.0.1:" + std::to_string(port) + "|/" : "");
}

// A few Kad nodes that know each other. They store sources as real ones do.
class KadNetwork
{
public:
    explicit KadNetwork(int count = 12)
    {
        std::mt19937 random(7);
        for (int i = 0; i < count; ++i)
        {
            Node node;
            for (auto& word : node.contact.id) word = static_cast<std::uint32_t>(random());
            node.contact.version = 8;
            node.socket = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            socklen_t size = sizeof address;
            ::bind(node.socket, reinterpret_cast<sockaddr*>(&address), size);
            ::getsockname(node.socket, reinterpret_cast<sockaddr*>(&address), &size);
            node.contact.endpoint = {address.sin_addr.s_addr, ntohs(address.sin_port)};
            nodes_.push_back(node);
        }
        thread_ = std::thread([this] { serve(); });
    }
    ~KadNetwork()
    {
        stop_ = true;
        thread_.join();
        for (const auto& node : nodes_) ::close(node.socket);
    }
    std::string nodes_file() const { return kad::Client::write_nodes({nodes_.front().contact}); }

    std::atomic<int> published{0}, searches{0};

private:
    struct Node { kad::Contact contact; int socket{-1}; std::map<kad::Id, std::string> sources; };

    void serve()
    {
        while (!stop_)
        {
            std::vector<pollfd> entries;
            for (const auto& node : nodes_) entries.push_back({node.socket, POLLIN, 0});
            if (::poll(entries.data(), entries.size(), 50) <= 0) continue;
            for (std::size_t i = 0; i < nodes_.size(); ++i) if (entries[i].revents) answer(nodes_[i]);
        }
    }

    void answer(Node& node)
    {
        char data[4096];
        sockaddr_in from{};
        socklen_t size = sizeof from;
        const auto count = ::recvfrom(node.socket, data, sizeof data, 0, reinterpret_cast<sockaddr*>(&from), &size);
        if (count < 2 || static_cast<std::uint8_t>(data[0]) != 0xE4) return;
        ed2k::Reader reader({data + 2, static_cast<std::size_t>(count) - 2});
        const auto reply = [&](std::uint8_t opcode, const std::string& payload) {
            // Long answers are compressed.
            std::string packet;
            if (payload.size() > 200)
            {
                auto length = ::compressBound(payload.size());
                std::string packed(length, '\0');
                ::compress(reinterpret_cast<Bytef*>(packed.data()), &length, reinterpret_cast<const Bytef*>(payload.data()), payload.size());
                packet = "\xE5" + std::string(1, static_cast<char>(opcode)) + packed.substr(0, length);
            }
            else packet = "\xE4" + std::string(1, static_cast<char>(opcode)) + payload;
            ::sendto(node.socket, packet.data(), packet.size(), 0, reinterpret_cast<sockaddr*>(&from), sizeof from);
        };
        const auto opcode = static_cast<std::uint8_t>(data[1]);
        ed2k::Writer out;
        if (opcode == 0x21)
        {
            const auto wanted = reader.u8();
            const auto target = kad::read_id(reader);
            if (kad::read_id(reader) != node.contact.id) return;  // Meant for another node
            std::map<kad::Id, kad::Contact> near;
            for (const auto& other : nodes_) near[kad::distance(other.contact.id, target)] = other.contact;
            kad::write_id(out, target).u8(static_cast<std::uint8_t>(std::min<std::size_t>(wanted, near.size())));
            int left = wanted;
            for (const auto& [far, contact] : near) if (left-- > 0) kad::Client::write_contact(out, contact);
            reply(0x29, out.data);
        }
        else if (opcode == 0x44)
        {
            const auto target = kad::read_id(reader);
            const auto user = kad::read_id(reader);
            const int tags = reader.u8();
            ed2k::Writer entry;
            kad::write_id(entry, user).u8(static_cast<std::uint8_t>(tags + 1));
            entry.u8(0x03).u16(1).u8(0xFE).u32(ntohl(from.sin_addr.s_addr));
            entry.raw_text(reader.raw(reader.remaining()));
            node.sources[target] = entry.data;
            ++published;
            reply(0x4B, kad::write_id(out, target).u8(1).data);
        }
        else if (opcode == 0x34)
        {
            ++searches;
            const auto target = kad::read_id(reader);
            if (!node.sources.contains(target)) return;
            kad::write_id(kad::write_id(out, node.contact.id), target).u16(1).raw_text(node.sources[target]);
            reply(0x3B, out.data);
        }
    }

    std::vector<Node> nodes_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

const Ed2kSettings kSharing{.kad = false, .nodes_url = "", .upload = {.enabled = true}};
}

TEST_F(Ed2kEngineTest, SharesWhatItDownloaded)
{
    TemporaryDirectory state, other;
    const auto content = random_bytes(kPart + 300000);
    std::uint16_t port = 0;
    {
        Peer peer(content);
        Ed2kEngine first(bus, {.port = 0, .servers = {}, .state_directory = state.path}, kSharing);
        first.start(transfer(peer.link()));
        ASSERT_EQ(wait_for_end(first, "e"), TransferStatus::Completed) << first.error("e");
    }
    // Still shared after a restart, and to several clients at once
    Ed2kEngine first(bus, {.port = 0, .servers = {}, .state_directory = state.path}, kSharing);
    port = first.listen_port();
    ASSERT_NE(port, 0);
    Ed2kEngine second(bus, {.port = 0, .servers = {}});
    for (const auto* id : {"a", "b"})
    {
        auto item = transfer(link_to(std::string(id) + ".bin", content, port));
        item.id = id;
        item.destination = other.path.string() + "/";
        second.start(item);
    }
    for (const auto* id : {"a", "b"})
    {
        ASSERT_EQ(wait_for_end(second, id), TransferStatus::Completed) << second.error(id);
        EXPECT_TRUE(read_file(other.path / (std::string(id) + ".bin")) == content);
    }
    EXPECT_GE(first.uploaded_bytes(), 2 * content.size());
}

TEST_F(Ed2kEngineTest, SharesNothingUnlessItIsOn)
{
    TemporaryDirectory state, other;
    const auto content = random_bytes(300000);
    Peer peer(content);
    Ed2kEngine first(bus, {.port = 0, .servers = {}, .state_directory = state.path});
    first.start(transfer(peer.link()));
    ASSERT_EQ(wait_for_end(first, "e"), TransferStatus::Completed) << first.error("e");
    // Files from before it was turned on stay private as well.
    for (const bool on : {false, true})
    {
        if (on) first.configure(kSharing);
        Ed2kEngine second(bus, {.port = 0, .servers = {}});
        auto item = transfer(link_to("x.bin", content, first.listen_port()));
        item.destination = other.path.string() + "/";
        second.start(item);
        EXPECT_FALSE(poll_until(second, [&] { return second.status("e") != TransferStatus::Running; }, std::chrono::seconds(2)));
    }
    EXPECT_EQ(first.uploaded_bytes(), 0u);
}

TEST_F(Ed2kEngineTest, StopsSharingAFileThatWasChanged)
{
    TemporaryDirectory other;
    const auto content = random_bytes(300000);
    Peer peer(content);
    Ed2kEngine first(bus, {.port = 0, .servers = {}}, kSharing);
    first.start(transfer(peer.link()));
    ASSERT_EQ(wait_for_end(first, "e"), TransferStatus::Completed) << first.error("e");
    std::fstream(directory.path / "My file.bin", std::ios::in | std::ios::out) << "changed";
    Ed2kEngine second(bus, {.port = 0, .servers = {}});
    auto item = transfer(link_to("x.bin", content, first.listen_port()));
    item.destination = other.path.string() + "/";
    second.start(item);
    EXPECT_FALSE(poll_until(second, [&] { return second.status("e") != TransferStatus::Running; }, std::chrono::seconds(2)));
    EXPECT_EQ(first.uploaded_bytes(), 0u);
}

TEST_F(Ed2kEngineTest, ClientsTakeTurnsWhenSlotsAreTaken)
{
    const auto content = random_bytes(600000);
    Peer peer(content);
    auto settings = kSharing;
    settings.upload.slots = 1;
    settings.upload.rate = 1000000;
    Ed2kEngine first(bus, {.port = 0, .servers = {}}, settings);
    first.start(transfer(peer.link()));
    ASSERT_EQ(wait_for_end(first, "e"), TransferStatus::Completed) << first.error("e");
    TemporaryDirectory other;
    std::vector<std::unique_ptr<Ed2kEngine>> clients;
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < 3; ++i)
    {
        clients.push_back(std::make_unique<Ed2kEngine>(bus, Ed2kOptions{.port = 0, .servers = {}}));
        auto item = transfer(link_to(std::to_string(i) + ".bin", content, first.listen_port()));
        item.id = std::to_string(i);
        item.destination = other.path.string() + "/";
        clients.back()->start(item);
    }
    for (int i = 0; i < 3; ++i)
        ASSERT_EQ(wait_for_end(*clients[i], std::to_string(i)), TransferStatus::Completed) << clients[i]->error(std::to_string(i));
    for (int i = 0; i < 3; ++i) EXPECT_TRUE(read_file(other.path / (std::to_string(i) + ".bin")) == content);
    EXPECT_GE(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(1700)) << "the limit counts for all together";
}

TEST_F(Ed2kEngineTest, CallsAClientThatHungUpWhenItIsItsTurn)
{
    const auto content = random_bytes(500000);
    Peer peer(content);
    auto settings = kSharing;
    settings.upload.slots = 1;
    settings.upload.rate = 400000;
    Ed2kEngine first(bus, {.port = 0, .servers = {}}, settings);
    first.start(transfer(peer.link()));
    ASSERT_EQ(wait_for_end(first, "e"), TransferStatus::Completed) << first.error("e");

    TemporaryDirectory other;
    Ed2kEngine busy(bus, {.port = 0, .servers = {}});
    auto item = transfer(link_to("busy.bin", content, first.listen_port()));
    item.destination = other.path.string() + "/";
    busy.start(item);
    ASSERT_TRUE(poll_until(busy, [&] { return busy.stats("e")->downloaded_bytes > 0; }));

    std::uint16_t port = 0;
    const int socket = listen_on_loopback(port);
    std::atomic<bool> stop{false};
    in_addr loopback;
    loopback.s_addr = htonl(INADDR_LOOPBACK);
    ed2k::Writer hash;
    hash.hash(file_hash(content));
    {
        auto connection = ed2k::Connection::open({loopback.s_addr, first.listen_port()}, stop, std::chrono::seconds(5));
        connection.send(ed2k::kEdonkey, 0x01, ed2k::Writer().u8(16).hash({}).u32(0x0100007F).u16(port).u32(0).u32(0).u16(0).data);
        ASSERT_EQ(connection.receive(std::chrono::seconds(5))->opcode, 0x4C);
        connection.send(ed2k::kEdonkey, 0x54, hash.data);
        const auto answer = connection.receive(std::chrono::seconds(5));
        ASSERT_TRUE(answer);
        EXPECT_EQ(answer->protocol, ed2k::kEmule);
        EXPECT_EQ(answer->opcode, 0x60);  // Our place in the queue
        EXPECT_EQ(ed2k::Reader(answer->payload).u16(), 1);
    }
    pollfd entry{socket, POLLIN, 0};
    ASSERT_EQ(::poll(&entry, 1, 10000), 1) << "it should call back";
    ed2k::Connection connection(::accept4(socket, nullptr, nullptr, SOCK_NONBLOCK), stop);
    EXPECT_EQ(connection.receive(std::chrono::seconds(5))->opcode, 0x01);
    connection.send(ed2k::kEdonkey, 0x4C, ed2k::Writer().hash({}).u32(1).u16(port).u32(0).u32(0).u16(0).data);
    EXPECT_EQ(connection.receive(std::chrono::seconds(5))->opcode, 0x55);
    // Repeated and impossible blocks are left out.
    hash.u32(0).u32(0).u32(499000).u32(1000).u32(1000).u32(600000);
    connection.send(ed2k::kEdonkey, 0x47, hash.data);
    const auto data = connection.receive(std::chrono::seconds(5));
    ASSERT_TRUE(data);
    EXPECT_EQ(data->opcode, 0x46);
    EXPECT_EQ(data->payload.substr(24), content.substr(0, 1000));
    EXPECT_FALSE(connection.receive(std::chrono::milliseconds(500)));
    ::close(socket);
}

TEST_F(Ed2kEngineTest, KeepsToItsSpeedLimit)
{
    const auto content = random_bytes(6000000);
    Peer peer(content);
    Ed2kEngine engine(bus, {.port = 0, .servers = {}});
    engine.set_limits("e", {.max_download_rate = 3000000});
    const auto started = std::chrono::steady_clock::now();
    engine.start(transfer(peer.link()));
    ASSERT_EQ(wait_for_end(engine, "e"), TransferStatus::Completed) << engine.error("e");
    const auto elapsed = std::chrono::steady_clock::now() - started;
    EXPECT_GE(elapsed, std::chrono::milliseconds(1800));
    EXPECT_LE(elapsed, std::chrono::seconds(5));
}

TEST_F(Ed2kEngineTest, SharesPartsOfAnUnfinishedDownload)
{
    const auto content = random_bytes(3 * kPart);
    Peer peer(content);
    Ed2kEngine first(bus, {.port = 0, .servers = {}}, kSharing);
    first.set_limits("e", {.max_download_rate = 6000000});
    first.start(transfer(peer.link()));
    ASSERT_TRUE(poll_until(first, [&] { return std::filesystem::exists(directory.path / ".tf-e.parts"); }));
    TemporaryDirectory other;
    Ed2kEngine second(bus, {.port = 0, .servers = {}});
    auto item = transfer(link_to("x.bin", content, first.listen_port()));
    item.destination = other.path.string() + "/";
    second.start(item);
    EXPECT_TRUE(poll_until(second, [&] { return second.stats("e")->downloaded_bytes >= static_cast<std::int64_t>(kPart); }));
    EXPECT_EQ(first.status("e"), TransferStatus::Running);
}

TEST_F(Ed2kEngineTest, FindsEachOtherThroughKad)
{
    KadNetwork network;
    HttpServer web([&](const Request&) { return Response{200, network.nodes_file()}; });
    TemporaryDirectory state, second_state, other;
    const auto content = random_bytes(400000);
    Peer peer(content);
    auto settings = kSharing;
    settings.kad = true;
    settings.nodes_url = web.url("/nodes.dat");
    Ed2kEngine first(bus, {.port = 0, .servers = {}, .state_directory = state.path, .private_network = true}, settings);
    first.start(transfer(peer.link()));
    ASSERT_EQ(wait_for_end(first, "e"), TransferStatus::Completed) << first.error("e");
    ASSERT_TRUE(poll_until(first, [&] { return network.published >= 5; }));

    settings.upload.enabled = false;
    Ed2kEngine second(bus, {.port = 0, .servers = {}, .state_directory = second_state.path, .private_network = true}, settings);
    auto item = transfer(link_to("x.bin", content));  // Names no source
    item.destination = other.path.string() + "/";
    second.start(item);
    ASSERT_EQ(wait_for_end(second, "e"), TransferStatus::Completed) << second.error("e");
    EXPECT_TRUE(read_file(other.path / "x.bin") == content);
    EXPECT_GE(network.searches, 1);
    // The contacts it met are kept for the next start.
    EXPECT_GT(kad::Client::parse_nodes(read_file(second_state.path / "kad-nodes.dat")).size(), 5u);
}

TEST(KadTest, ReadsContactFilesAndIgnoresPrivateAddresses)
{
    kad::Contact contact{{1, 2, 3, 4}, {htonl(0x01020304), 4672}, 8};
    const auto file = kad::Client::write_nodes({contact});
    const auto read = kad::Client::parse_nodes(file);
    ASSERT_EQ(read.size(), 1u);
    EXPECT_EQ(read[0].id, contact.id);
    EXPECT_EQ(read[0].endpoint, contact.endpoint);
    EXPECT_EQ(kad::Client::parse_nodes(file.substr(0, 20)).size(), 0u);
    EXPECT_EQ(kad::Client::parse_nodes("<html>").size(), 0u);

    // A stranger's list must not send us into the local network.
    KadNetwork network(1);
    HttpServer web([&](const Request&) { return Response{200, network.nodes_file()}; });
    kad::Client client({.contacts_file = {}, .nodes_url = web.url()});
    std::atomic<bool> stop{false};
    client.find_sources({}, 1, stop, [](const auto&) {});
    EXPECT_EQ(web.requests().size(), 1u);
    EXPECT_EQ(client.contact_count(), 0u);
    EXPECT_EQ(network.searches, 0);
}
