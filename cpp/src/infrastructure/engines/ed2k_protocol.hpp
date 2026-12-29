#pragma once

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../http_client.hpp"

// The eD2k wire format: hashes, links, packets and sockets.
namespace tf::infrastructure::engines::ed2k
{

using Hash = std::array<std::uint8_t, 16>;

// MD4 (RFC 1320). OpenSSL 3 only offers it through its legacy provider.
class Md4
{
public:
    void update(const void* data, std::size_t size)
    {
        auto* bytes = static_cast<const std::uint8_t*>(data);
        length_ += size;
        while (size > 0)
        {
            const auto count = std::min(size, buffer_.size() - used_);
            std::memcpy(buffer_.data() + used_, bytes, count);
            used_ += count;
            bytes += count;
            size -= count;
            if (used_ == buffer_.size()) { transform(); used_ = 0; }
        }
    }

    Hash finish()
    {
        const std::uint64_t bits = length_ * 8;
        const std::uint8_t start = 0x80, zero = 0;
        update(&start, 1);
        while (used_ != 56) update(&zero, 1);
        std::array<std::uint8_t, 8> size;
        for (int i = 0; i < 8; ++i) size[i] = static_cast<std::uint8_t>(bits >> (8 * i));
        update(size.data(), size.size());
        Hash hash;
        for (int i = 0; i < 16; ++i) hash[i] = static_cast<std::uint8_t>(state_[i / 4] >> (8 * (i % 4)));
        return hash;
    }

    static Hash of(const void* data, std::size_t size)
    {
        Md4 md4;
        md4.update(data, size);
        return md4.finish();
    }

private:
    void transform()
    {
        std::array<std::uint32_t, 16> x;
        for (int i = 0; i < 16; ++i)
            x[i] = buffer_[i * 4] | buffer_[i * 4 + 1] << 8 | buffer_[i * 4 + 2] << 16 | static_cast<std::uint32_t>(buffer_[i * 4 + 3]) << 24;
        auto [a, b, c, d] = state_;
        static constexpr int shifts[3][4] = {{3, 7, 11, 19}, {3, 5, 9, 13}, {3, 9, 11, 15}};
        static constexpr int third[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
        for (int step = 0; step < 48; ++step)
        {
            const int round = step / 16, i = step % 16;
            const int index = round == 0 ? i : round == 1 ? (i % 4) * 4 + i / 4 : third[i];
            const std::uint32_t mix = round == 0 ? (b & c) | (~b & d) : round == 1 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
            const std::uint32_t constant = round == 0 ? 0 : round == 1 ? 0x5a827999 : 0x6ed9eba1;
            const auto value = std::rotl(a + mix + x[index] + constant, shifts[round][i % 4]);
            a = d; d = c; c = b; b = value;
        }
        state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
    }

    std::array<std::uint32_t, 4> state_{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t used_{0};
    std::uint64_t length_{0};
};

struct Endpoint
{
    std::uint32_t address{0};  // Network byte order, as eD2k writes it
    std::uint16_t port{0};
    auto operator<=>(const Endpoint&) const = default;
};

inline std::optional<Endpoint> parse_endpoint(const std::string& text)
{
    const auto colon = text.rfind(':');
    if (colon == std::string::npos) return std::nullopt;
    Endpoint endpoint;
    const auto port = std::strtoul(text.c_str() + colon + 1, nullptr, 10);
    if (port == 0 || port > 65535) return std::nullopt;
    endpoint.port = static_cast<std::uint16_t>(port);
    const auto host = text.substr(0, colon);
    if (::inet_pton(AF_INET, host.c_str(), &endpoint.address) == 1) return endpoint;
    addrinfo hints{}, *found = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (::getaddrinfo(host.c_str(), nullptr, &hints, &found) != 0 || !found) return std::nullopt;
    endpoint.address = reinterpret_cast<sockaddr_in*>(found->ai_addr)->sin_addr.s_addr;
    ::freeaddrinfo(found);
    return endpoint;
}

struct Link
{
    std::string name;
    std::uint64_t size{0};
    Hash hash{};
    std::vector<std::string> sources;  // host:port
};

// ed2k://|file|NAME|SIZE|HASH|.../|sources,HOST:PORT,...|/
inline std::optional<Link> parse_link(const std::string& text)
{
    std::vector<std::string> fields;
    for (std::size_t start = 0; start <= text.size();)
    {
        const auto end = std::min(text.find('|', start), text.size());
        fields.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    if (fields.size() < 5 || fields[0] != "ed2k://" || fields[1] != "file") return std::nullopt;
    Link link;
    link.name = percent_decode(fields[2]);
    if (link.name.empty() || fields[3].empty() || fields[3].size() > 13 ||
        fields[3].find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
    link.size = std::stoull(fields[3]);
    if (link.size == 0 || fields[4].size() != 32 ||
        fields[4].find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return std::nullopt;
    for (std::size_t i = 0; i < 16; ++i)
        link.hash[i] = static_cast<std::uint8_t>(std::stoi(fields[4].substr(i * 2, 2), nullptr, 16));
    for (std::size_t i = 5; i < fields.size(); ++i)
    {
        if (!fields[i].starts_with("sources,")) continue;
        for (std::size_t start = 8; start < fields[i].size();)
        {
            const auto end = std::min(fields[i].find(',', start), fields[i].size());
            link.sources.push_back(fields[i].substr(start, end - start));
            start = end + 1;
        }
    }
    return link;
}

class Writer
{
public:
    Writer& u8(std::uint8_t value) { data += static_cast<char>(value); return *this; }
    Writer& u16(std::uint16_t value) { return integer(value, 2); }
    Writer& u32(std::uint32_t value) { return integer(value, 4); }
    Writer& u64(std::uint64_t value) { return integer(value, 8); }
    Writer& raw(const void* bytes, std::size_t size) { data.append(static_cast<const char*>(bytes), size); return *this; }
    Writer& hash(const Hash& value) { return raw(value.data(), value.size()); }
    Writer& raw_text(std::string_view text) { return raw(text.data(), text.size()); }
    Writer& address(std::uint32_t value) { return raw(&value, 4); }
    Writer& tag(std::uint8_t name, std::uint32_t value) { return u8(0x03).u16(1).u8(name).u32(value); }
    Writer& tag(std::uint8_t name, std::string_view value)
    {
        return u8(0x02).u16(1).u8(name).u16(static_cast<std::uint16_t>(value.size())).raw(value.data(), value.size());
    }
    std::string data;

private:
    Writer& integer(std::uint64_t value, int size)
    {
        for (int i = 0; i < size; ++i) data += static_cast<char>(value >> (8 * i));
        return *this;
    }
};

class Reader
{
public:
    explicit Reader(std::string_view data) : data_(data) {}
    std::uint8_t u8() { return static_cast<std::uint8_t>(integer(1)); }
    std::uint16_t u16() { return static_cast<std::uint16_t>(integer(2)); }
    std::uint32_t u32() { return static_cast<std::uint32_t>(integer(4)); }
    std::uint64_t u64() { return integer(8); }
    Hash hash() { Hash value; const auto bytes = raw(16); std::memcpy(value.data(), bytes.data(), 16); return value; }
    std::uint32_t address() { std::uint32_t value; std::memcpy(&value, raw(4).data(), 4); return value; }
    std::string_view raw(std::size_t size)
    {
        if (size > data_.size()) throw std::runtime_error("Malformed eD2k packet");
        const auto result = data_.substr(0, size);
        data_.remove_prefix(size);
        return result;
    }
    std::size_t remaining() const { return data_.size(); }

private:
    std::uint64_t integer(int size)
    {
        std::uint64_t value = 0;
        const auto bytes = raw(static_cast<std::size_t>(size));
        for (int i = 0; i < size; ++i) value |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(bytes[i])) << (8 * i);
        return value;
    }
    std::string_view data_;
};

inline constexpr std::uint8_t kEdonkey = 0xE3, kEmule = 0xC5;

struct Packet
{
    std::uint8_t protocol{0}, opcode{0};
    std::string payload;
};

struct ConnectionClosed : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

// A TCP connection carrying eD2k packets. Every wait ends promptly when the
// stop flag is set.
class Connection
{
public:
    Connection(int descriptor, std::atomic<bool>& stop) : descriptor_(descriptor), stop_(&stop) {}
    Connection(Connection&& other) noexcept
        : descriptor_(std::exchange(other.descriptor_, -1)), stop_(other.stop_), buffer_(std::move(other.buffer_)), front_(std::move(other.front_)) {}
    ~Connection() { if (descriptor_ >= 0) ::close(descriptor_); }

    static Connection open(const Endpoint& endpoint, std::atomic<bool>& stop, std::chrono::milliseconds timeout)
    {
        Connection connection(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), stop);
        if (connection.descriptor_ < 0) throw ConnectionClosed("Cannot create a socket");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = endpoint.address;
        address.sin_port = htons(endpoint.port);
        if (::connect(connection.descriptor_, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0)
        {
            if (errno != EINPROGRESS || !connection.wait(POLLOUT, std::chrono::steady_clock::now() + timeout))
                throw ConnectionClosed("Cannot connect");
            int error = 0;
            socklen_t size = sizeof error;
            ::getsockopt(connection.descriptor_, SOL_SOCKET, SO_ERROR, &error, &size);
            if (error != 0) throw ConnectionClosed("Cannot connect");
        }
        return connection;
    }

    // Hand an accepted connection to the transfer that will use it.
    void set_stop(std::atomic<bool>& stop) { stop_ = &stop; }

    std::uint32_t remote_address() const
    {
        sockaddr_in address{};
        socklen_t size = sizeof address;
        return ::getpeername(descriptor_, reinterpret_cast<sockaddr*>(&address), &size) == 0 ? address.sin_addr.s_addr : 0;
    }

    void send(std::uint8_t protocol, std::uint8_t opcode, std::string_view payload = {})
    {
        Writer packet;
        packet.u8(protocol).u32(static_cast<std::uint32_t>(payload.size() + 1)).u8(opcode).raw(payload.data(), payload.size());
        std::string_view rest = packet.data;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!rest.empty())
        {
            const auto sent = ::send(descriptor_, rest.data(), rest.size(), MSG_NOSIGNAL);
            if (sent > 0) rest.remove_prefix(static_cast<std::size_t>(sent));
            else if (errno != EAGAIN && errno != EINTR) throw ConnectionClosed("Connection lost");
            else if (!wait(POLLOUT, deadline)) throw ConnectionClosed("Connection timed out");
        }
    }

    // Give a packet back, to be received again.
    void unread(Packet packet) { front_ = std::move(packet); }

    // The next packet, or nothing if none arrives in time.
    std::optional<Packet> receive(std::chrono::milliseconds timeout)
    {
        if (front_) return std::exchange(front_, std::nullopt);
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (true)
        {
            if (buffer_.size() >= 6)
            {
                Reader header(buffer_);
                Packet packet;
                packet.protocol = header.u8();
                const auto size = header.u32();
                if (size == 0 || size > kMaxPacket || (packet.protocol != kEdonkey && packet.protocol != kEmule))
                    throw ConnectionClosed("Unsupported eD2k packet");
                if (buffer_.size() >= 5 + static_cast<std::size_t>(size))
                {
                    packet.opcode = header.u8();
                    packet.payload = buffer_.substr(6, size - 1);
                    buffer_.erase(0, 5 + static_cast<std::size_t>(size));
                    return packet;
                }
            }
            char chunk[65536];
            const auto count = ::recv(descriptor_, chunk, sizeof chunk, 0);
            if (count > 0) buffer_.append(chunk, static_cast<std::size_t>(count));
            else if (count == 0 || (errno != EAGAIN && errno != EINTR)) throw ConnectionClosed("Connection closed");
            else if (!wait(POLLIN, deadline)) return std::nullopt;
        }
    }

private:
    static constexpr std::uint32_t kMaxPacket = 4 * 1024 * 1024;

    bool wait(short events, std::chrono::steady_clock::time_point deadline)
    {
        while (true)
        {
            if (*stop_) throw DownloadStopped();
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
            if (left <= 0) return false;
            pollfd entry{descriptor_, events, 0};
            if (::poll(&entry, 1, static_cast<int>(std::min<long long>(left, 100))) > 0) return true;
        }
    }

    int descriptor_;
    std::atomic<bool>* stop_;
    std::string buffer_;
    std::optional<Packet> front_;
};

} // namespace tf::infrastructure::engines::ed2k
