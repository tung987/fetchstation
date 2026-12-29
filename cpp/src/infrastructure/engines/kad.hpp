#pragma once

#include "ed2k_protocol.hpp"

#include <zlib.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <set>

// Kad, the serverless directory of the eD2k network (Kademlia 2, as in eMule
// and aMule).
namespace tf::infrastructure::engines::kad
{

// A 128-bit number, most significant word first. On the wire each word is
// written with its lowest byte first, unlike a file hash.
using Id = std::array<std::uint32_t, 4>;

inline Id id_of(const ed2k::Hash& hash)
{
    Id id;
    for (int i = 0; i < 4; ++i)
        id[i] = static_cast<std::uint32_t>(hash[i * 4]) << 24 | hash[i * 4 + 1] << 16 | hash[i * 4 + 2] << 8 | hash[i * 4 + 3];
    return id;
}
inline Id distance(const Id& a, const Id& b) { return {a[0] ^ b[0], a[1] ^ b[1], a[2] ^ b[2], a[3] ^ b[3]}; }
inline ed2k::Writer& write_id(ed2k::Writer& writer, const Id& id) { for (const auto word : id) writer.u32(word); return writer; }
inline Id read_id(ed2k::Reader& reader) { Id id; for (auto& word : id) word = reader.u32(); return id; }

struct Contact
{
    Id id{};
    ed2k::Endpoint endpoint;  // UDP
    std::uint8_t version{0};
};

// Only the kinds of source this program can use
struct Source
{
    ed2k::Endpoint endpoint;               // TCP
    bool behind_firewall{false};           // It must be asked to call us, through its buddy
    ed2k::Endpoint buddy;
    Id buddy_id{};
};

struct Options
{
    std::filesystem::path contacts_file;   // Remembers contacts between runs
    std::string nodes_url;                 // A nodes.dat with first contacts
    bool allow_private_addresses{false};   // For tests in one network
};

// Looks things up as a guest: like a node behind a firewall, it does not enter
// the contact lists of others and stores nothing for them. So it needs no open
// port. Every lookup has its own socket and runs in the thread of the caller.
class Client
{
public:
    explicit Client(Options options) : options_(std::move(options)) {}

    // Reports sources of a file as they are found.
    void find_sources(const ed2k::Hash& file, std::uint64_t size, std::atomic<bool>& stop, const std::function<void(const Source&)>& found)
    {
        const auto target = id_of(file);
        Socket socket;
        const auto nodes = closest(socket, target, stop);
        ed2k::Writer request;
        write_id(request, target).u16(0).u64(size);
        std::set<ed2k::Endpoint> asked;
        for (const auto& node : nodes) { socket.send(node.endpoint, kSearchSource, request.data); asked.insert(node.endpoint); }
        const auto deadline = Clock::now() + std::chrono::seconds(asked.empty() ? 0 : 10);
        while (Clock::now() < deadline)
        {
            const auto packet = socket.receive(std::chrono::milliseconds(200), stop);
            if (!packet || packet->opcode != kSearchResult || !asked.contains(packet->from)) continue;
            try
            {
                ed2k::Reader reader(packet->payload);
                read_id(reader);
                if (read_id(reader) != target) continue;
                for (int left = reader.u16(); left > 0; --left)
                {
                    read_id(reader);
                    if (const auto source = read_source(reader)) found(*source);
                }
            }
            catch (const std::runtime_error&) {}  // Cut off or malformed
        }
    }

    // Tell the nodes responsible for a file that we have it. Returns how many
    // took note. They use the address that they see us at.
    int publish(const ed2k::Hash& file, std::uint64_t size, const ed2k::Hash& user, std::uint16_t tcp_port, std::atomic<bool>& stop)
    {
        const auto target = id_of(file);
        Socket socket;
        const auto nodes = closest(socket, target, stop);
        ed2k::Writer request;
        write_id(write_id(request, target), id_of(user)).u8(4);
        tag8(request, kSourceType, size > kOldMaxSize ? 4 : 1);
        tag16(request, kSourcePort, tcp_port);
        if (size > 0xFFFFFFFFull) request.u8(0x0B).u16(1).u8(kFileSize).u64(size); else request.tag(kFileSize, static_cast<std::uint32_t>(size));
        tag8(request, kEncryption, 0);
        std::set<ed2k::Endpoint> asked;
        for (const auto& node : nodes) { socket.send(node.endpoint, kPublishSource, request.data); asked.insert(node.endpoint); }
        int stored = 0;
        for (const auto deadline = Clock::now() + std::chrono::seconds(5); !asked.empty() && Clock::now() < deadline;)
        {
            const auto packet = socket.receive(std::chrono::milliseconds(200), stop);
            if (packet && packet->opcode == kPublishResult && asked.erase(packet->from)) ++stored;
        }
        return stored;
    }

    // Ask a source behind a firewall to connect to our TCP port.
    void request_callback(const Source& source, const ed2k::Hash& file, std::uint16_t tcp_port)
    {
        ed2k::Writer request;
        write_id(write_id(request, source.buddy_id), id_of(file)).u16(tcp_port);
        Socket().send(source.buddy, kCallback, request.data);
    }

    // Read a nodes.dat file, as written by eMule and aMule.
    static std::vector<Contact> parse_nodes(std::string_view data)
    {
        std::vector<Contact> contacts;
        try
        {
            ed2k::Reader reader(data);
            // Files too old to give versions start with their count.
            if (reader.u32() != 0) return contacts;
            const auto format = reader.u32();
            if (format < 1 || format > 3) return contacts;
            const bool bootstrap = format == 3 && reader.u32() == 1;
            for (auto left = reader.u32(); left > 0 && contacts.size() < 5000; --left)
            {
                contacts.push_back(read_contact(reader));
                if (format >= 2 && !bootstrap) reader.raw(9);  // Key and whether it is verified
            }
        }
        catch (const std::runtime_error&) { if (!contacts.empty()) contacts.pop_back(); }
        return contacts;
    }

    static std::string write_nodes(const std::vector<Contact>& contacts)
    {
        ed2k::Writer file;
        file.u32(0).u32(1).u32(static_cast<std::uint32_t>(contacts.size()));
        for (const auto& contact : contacts) write_contact(file, contact);
        return file.data;
    }

    static void write_contact(ed2k::Writer& writer, const Contact& contact)
    {
        write_id(writer, contact.id).u32(ntohl(contact.endpoint.address)).u16(contact.endpoint.port).u16(0).u8(contact.version);
    }

    std::size_t contact_count() { std::lock_guard lock(mutex_); return contacts_.size(); }

private:
    using Clock = std::chrono::steady_clock;
    enum Opcode : std::uint8_t
    {
        kBootstrap = 0x01, kBootstrapResult = 0x09, kRequest = 0x21, kResult = 0x29, kSearchSource = 0x34, kSearchResult = 0x3B,
        kPublishSource = 0x44, kPublishResult = 0x4B, kCallback = 0x52
    };
    enum Tag : std::uint8_t
    {
        kFileSize = 0x02, kEncryption = 0xF3, kBuddyHash = 0xF8, kServerPort = 0xFA, kServerAddress = 0xFB,
        kSourcePort = 0xFD, kSourceAddress = 0xFE, kSourceType = 0xFF
    };
    static constexpr std::uint8_t kKad = 0xE4, kKadPacked = 0xE5;
    static constexpr std::uint8_t kFindNode = 0x0B;           // Asks for up to 11 contacts
    static constexpr std::uint32_t kTolerance = 0x1000000;    // Nodes further away refuse to store
    static constexpr std::uint64_t kOldMaxSize = 4290048000ull;
    static constexpr std::size_t kMaxContacts = 1000, kParallel = 5, kWanted = 10;

    struct Packet { ed2k::Endpoint from; std::uint8_t opcode; std::string payload; };

    class Socket
    {
    public:
        Socket() : descriptor_(::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0))
        {
            if (descriptor_ < 0) throw std::runtime_error("Cannot create a socket");
        }
        ~Socket() { ::close(descriptor_); }
        Socket(const Socket&) = delete;
        Socket& operator=(const Socket&) = delete;

        void send(const ed2k::Endpoint& to, std::uint8_t opcode, std::string_view payload)
        {
            std::string data{static_cast<char>(kKad), static_cast<char>(opcode)};
            data += payload;
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = to.address;
            address.sin_port = htons(to.port);
            (void)::sendto(descriptor_, data.data(), data.size(), MSG_NOSIGNAL, reinterpret_cast<sockaddr*>(&address), sizeof address);
        }

        std::optional<Packet> receive(std::chrono::milliseconds timeout, std::atomic<bool>& stop)
        {
            if (stop) throw DownloadStopped();
            pollfd entry{descriptor_, POLLIN, 0};
            if (::poll(&entry, 1, static_cast<int>(timeout.count())) <= 0) return std::nullopt;
            char data[8192];
            sockaddr_in address{};
            socklen_t size = sizeof address;
            const auto count = ::recvfrom(descriptor_, data, sizeof data, 0, reinterpret_cast<sockaddr*>(&address), &size);
            if (count < 2) return std::nullopt;
            Packet packet{{address.sin_addr.s_addr, ntohs(address.sin_port)}, static_cast<std::uint8_t>(data[1]), {}};
            const auto protocol = static_cast<std::uint8_t>(data[0]);
            if (protocol == kKad) packet.payload.assign(data + 2, static_cast<std::size_t>(count) - 2);
            else if (protocol == kKadPacked)
            {
                packet.payload.resize(65536);
                auto length = static_cast<uLongf>(packet.payload.size());
                if (::uncompress(reinterpret_cast<Bytef*>(packet.payload.data()), &length, reinterpret_cast<const Bytef*>(data + 2),
                                 static_cast<uLong>(count) - 2) != Z_OK) return std::nullopt;
                packet.payload.resize(length);
            }
            else return std::nullopt;
            return packet;
        }

    private:
        int descriptor_;
    };

    static void tag8(ed2k::Writer& writer, std::uint8_t name, std::uint8_t value) { writer.u8(0x09).u16(1).u8(name).u8(value); }
    static void tag16(ed2k::Writer& writer, std::uint8_t name, std::uint16_t value) { writer.u8(0x08).u16(1).u8(name).u16(value); }

    static Contact read_contact(ed2k::Reader& reader)
    {
        Contact contact;
        contact.id = read_id(reader);
        contact.endpoint.address = htonl(reader.u32());
        contact.endpoint.port = reader.u16();
        reader.u16();  // TCP port
        contact.version = reader.u8();
        return contact;
    }

    std::optional<Source> read_source(ed2k::Reader& reader) const
    {
        Source source;
        std::uint64_t type = 0;
        std::string buddy;
        for (int tags = reader.u8(); tags > 0; --tags)
        {
            const auto kind = reader.u8();
            const std::string name(reader.raw(reader.u16()));
            std::uint64_t number = 0;
            std::string text;
            if (kind == 0x01) reader.raw(16);
            else if (kind == 0x02) text = reader.raw(reader.u16());
            else if (kind == 0x03 || kind == 0x04) number = reader.u32();
            else if (kind == 0x08) number = reader.u16();
            else if (kind == 0x09) number = reader.u8();
            else if (kind == 0x0A) reader.raw(reader.u8());
            else if (kind == 0x0B) number = reader.u64();
            else if (kind >= 0x11 && kind <= 0x20) text = reader.raw(kind - 0x10u);
            else throw std::runtime_error("Unknown tag");
            if (name.size() != 1) continue;
            switch (static_cast<std::uint8_t>(name[0]))
            {
                case kSourceType: type = number; break;
                case kSourceAddress: source.endpoint.address = htonl(static_cast<std::uint32_t>(number)); break;
                case kSourcePort: source.endpoint.port = static_cast<std::uint16_t>(number); break;
                case kServerAddress: source.buddy.address = static_cast<std::uint32_t>(number); break;  // Already in network order
                case kServerPort: source.buddy.port = static_cast<std::uint16_t>(number); break;
                case kBuddyHash: buddy = text; break;
                default: break;
            }
        }
        if (!usable(source.endpoint.address) || source.endpoint.port == 0) return std::nullopt;
        if (type == 1 || type == 4) return source;
        if ((type != 3 && type != 5) || buddy.size() != 32 || buddy.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos ||
            !usable(source.buddy.address) || source.buddy.port == 0) return std::nullopt;
        ed2k::Hash hash;
        for (std::size_t i = 0; i < 16; ++i) hash[i] = static_cast<std::uint8_t>(std::stoi(buddy.substr(i * 2, 2), nullptr, 16));
        source.buddy_id = id_of(hash);
        source.behind_firewall = true;
        return source;
    }

    // Strangers must not make us send packets into our own network.
    bool usable(std::uint32_t network_order) const
    {
        const auto address = ntohl(network_order);
        const auto a = address >> 24, b = address >> 16 & 255;
        if (address == 0 || a >= 224) return false;
        if (options_.allow_private_addresses) return true;
        return a != 0 && a != 10 && a != 127 && !(a == 192 && b == 168) && !(a == 172 && b >= 16 && b < 32) && !(a == 169 && b == 254) &&
               !(a == 100 && b >= 64 && b < 128);
    }
    bool usable(const Contact& contact) const
    {
        // Version 1 is the older Kad; port 53 would hit name servers.
        return contact.version >= 2 && contact.endpoint.port != 0 && contact.endpoint.port != 53 && usable(contact.endpoint.address);
    }

    void remember(const Contact& contact)
    {
        std::lock_guard lock(mutex_);
        contacts_[contact.endpoint] = {contact, 0};
        while (contacts_.size() > kMaxContacts)
        {
            static thread_local std::minstd_rand random{std::random_device{}()};
            contacts_.erase(std::next(contacts_.begin(), static_cast<std::ptrdiff_t>(random() % contacts_.size())));
        }
    }
    void forget_silent(const ed2k::Endpoint& endpoint)
    {
        std::lock_guard lock(mutex_);
        if (const auto it = contacts_.find(endpoint); it != contacts_.end() && ++it->second.failures >= 2) contacts_.erase(it);
    }

    // Contacts from the last run, or from the address in the settings.
    void load(std::atomic<bool>& stop)
    {
        std::lock_guard loading(load_mutex_);
        if (contact_count() > 0) return;
        const auto add = [&](std::string_view data) {
            for (const auto& contact : parse_nodes(data)) if (usable(contact)) remember(contact);
        };
        if (!tried_file_)
        {
            tried_file_ = true;
            std::ifstream file(options_.contacts_file, std::ios::binary);
            add(std::string{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()});
            if (contact_count() > 0) return;
        }
        if (options_.nodes_url.empty() || Clock::now() < next_download_) return;
        next_download_ = Clock::now() + std::chrono::minutes(5);
        HttpRequest request;
        request.url = options_.nodes_url;
        try { add(HttpClient::fetch(request, stop, 1024 * 1024)); }
        catch (const std::runtime_error&) {}
        if (!stop) return;
        // Cut short, because this download ended. The next one can try at once.
        if (contact_count() == 0) next_download_ = {};
        throw DownloadStopped();
    }

    void save()
    {
        if (options_.contacts_file.empty()) return;
        std::vector<Contact> known;
        {
            std::lock_guard lock(mutex_);
            for (const auto& [endpoint, item] : contacts_) known.push_back(item.contact);
        }
        if (known.empty()) return;
        std::lock_guard saving(load_mutex_);
        const auto part = std::filesystem::path(options_.contacts_file.string() + ".part");
        std::error_code ignored;
        std::filesystem::create_directories(part.parent_path(), ignored);
        { std::ofstream(part, std::ios::binary | std::ios::trunc) << write_nodes(known); }
        std::filesystem::rename(part, options_.contacts_file, ignored);
    }

    // The nodes nearest to a target that answered, by asking ever closer ones.
    std::vector<Contact> closest(Socket& socket, const Id& target, std::atomic<bool>& stop)
    {
        load(stop);
        enum class State { New, Asked, Answered, Silent };
        struct Node { Contact contact; State state{State::New}; Clock::time_point asked{}; };
        std::map<Id, Node> nodes;  // By distance
        std::set<std::uint32_t> addresses;  // One node for each address, against floods of false ones
        const auto consider = [&](const Contact& contact) {
            if (usable(contact) && (options_.allow_private_addresses || addresses.insert(contact.endpoint.address).second))
                nodes.try_emplace(distance(contact.id, target), Node{contact});
        };
        {
            std::map<Id, Contact> known;
            std::lock_guard lock(mutex_);
            for (const auto& [endpoint, item] : contacts_) known.emplace(distance(item.contact.id, target), item.contact);
            for (const auto& [far, contact] : known) { if (nodes.size() >= 50) break; consider(contact); }
        }
        const auto deadline = Clock::now() + std::chrono::seconds(40);
        while (Clock::now() < deadline)
        {
            // Done when the nearest nodes that are alive have all answered.
            std::size_t waiting = 0, alive = 0;
            bool open = false;
            for (auto& [far, node] : nodes)
            {
                if (node.state == State::Asked && Clock::now() - node.asked > std::chrono::seconds(3))
                {
                    node.state = State::Silent;
                    forget_silent(node.contact.endpoint);
                }
                if (node.state == State::Asked) ++waiting;
            }
            for (auto& [far, node] : nodes)
            {
                if (node.state == State::Silent) continue;
                if (alive++ == kWanted) break;
                if (node.state == State::Answered) continue;
                open = true;
                if (node.state != State::New || waiting >= kParallel) continue;
                ed2k::Writer request;
                request.u8(kFindNode);
                write_id(write_id(request, target), node.contact.id);
                socket.send(node.contact.endpoint, kRequest, request.data);
                node.state = State::Asked;
                node.asked = Clock::now();
                ++waiting;
            }
            if (!open) break;
            const auto packet = socket.receive(std::chrono::milliseconds(200), stop);
            if (!packet || packet->opcode != kResult) continue;
            const auto sender = std::find_if(nodes.begin(), nodes.end(), [&](const auto& item) {
                return item.second.contact.endpoint == packet->from && item.second.state != State::New;
            });
            if (sender == nodes.end()) continue;
            try
            {
                ed2k::Reader reader(packet->payload);
                if (read_id(reader) != target) continue;
                sender->second.state = State::Answered;
                remember(sender->second.contact);
                for (int left = reader.u8(); left > 0; --left) consider(read_contact(reader));
            }
            catch (const std::runtime_error&) {}
        }
        save();
        std::vector<Contact> result;
        for (const auto& [far, node] : nodes)
            if (node.state == State::Answered && result.size() < kWanted && (far[0] <= kTolerance || options_.allow_private_addresses))
                result.push_back(node.contact);
        return result;
    }

    struct Known { Contact contact; int failures{0}; };
    const Options options_;
    std::mutex mutex_, load_mutex_;
    std::map<ed2k::Endpoint, Known> contacts_;
    bool tried_file_{false};
    Clock::time_point next_download_{};
};

} // namespace tf::infrastructure::engines::kad
