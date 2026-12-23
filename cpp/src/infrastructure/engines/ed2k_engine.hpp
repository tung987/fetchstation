#pragma once

#include "../../application/ed2k_engine.hpp"
#include "ed2k_protocol.hpp"
#include "worker_engine.hpp"

#include <deque>
#include <random>
#include <set>

namespace tf::infrastructure::engines
{

struct Ed2kOptions
{
    std::uint16_t port{4662};          // Incoming connections; 0 picks a free port
    std::vector<std::string> servers;  // host:port
};

// Downloads files from the eD2k network. Sources come from the link itself and
// from eD2k servers. Data is accepted only in whole parts that match the hashes
// covered by the link, so a bad source cannot corrupt the result.
//
// Kad, the serverless search network, is not supported, and nothing is uploaded.
class Ed2kEngine final : public WorkerEngine<tf::application::Ed2kEngine>
{
public:
    explicit Ed2kEngine(tf::application::EventBus& event_bus, Ed2kOptions options = {})
        : WorkerEngine(event_bus), options_(std::move(options))
    {
        std::random_device random;
        for (auto& byte : user_hash_) byte = static_cast<std::uint8_t>(random());
        user_hash_[5] = 14;  // How eMule-compatible clients mark their identity
        user_hash_[14] = 111;
    }

    ~Ed2kEngine() override
    {
        stop_all();
        stop_listening_ = true;
        if (listener_.joinable()) listener_.join();
        if (listen_socket_ >= 0) ::close(listen_socket_);
    }

protected:
    void run(Job& job) override
    {
        const auto link = ed2k::parse_link(job.transfer.source);
        if (!link) throw std::runtime_error("This is not a valid eD2k file link");
        if (link->sources.empty() && options_.servers.empty())
            throw std::runtime_error("No way to find this file: the link names no sources and no eD2k servers are configured");
        start_listening();
        Download download(job, *link);
        const Registration registration(*this, download);
        for (const auto& source : link->sources)
            if (const auto endpoint = ed2k::parse_endpoint(source)) download.add_source(*endpoint);

        std::vector<std::thread> workers;
        std::exception_ptr failure;
        try
        {
            if (!options_.servers.empty()) workers.emplace_back([&] { ask_servers(download); });
            for (int i = 0; i < kMaxPeers; ++i) workers.emplace_back([&] { serve_sources(download); });
            while (!download.complete())
            {
                download.check_failure();
                job.peers = download.connected.load();
                job.set_state(download.transferring > 0 ? "downloading" : download.connected > 0 ? "waiting in queue" : "looking for sources");
                HttpClient::wait(std::chrono::milliseconds(100), job.control.stop);
            }
        }
        catch (...) { failure = std::current_exception(); }
        download.stop = true;
        for (auto& worker : workers) worker.join();
        job.peers = 0;
        if (failure) std::rethrow_exception(failure);
        finish(job, download.finish_file(), link->name);
    }

private:
    static constexpr std::uint64_t kPartSize = 9728000;
    static constexpr std::uint64_t kBlockSize = 184320;
    static constexpr int kMaxPeers = 8;
    // Clients treat asking again sooner than this as abuse and ban for it.
    static constexpr auto kAskAgain = std::chrono::minutes(22);

    enum Opcode : std::uint8_t
    {
        kHello = 0x01, kHelloAnswer = 0x4C, kRequestParts = 0x47, kSendingPart = 0x46, kNoSuchFile = 0x48,
        kSetFile = 0x4F, kFileStatus = 0x50, kHashSetRequest = 0x51, kHashSetAnswer = 0x52, kStartUpload = 0x54,
        kAcceptUpload = 0x55, kCancelTransfer = 0x56, kOutOfParts = 0x57, kRequestName = 0x58,
        kSendingPart64 = 0xA2, kRequestParts64 = 0xA3,
        // Server messages
        kLogin = 0x01, kGetSources = 0x19, kCallbackRequest = 0x1C, kIdChange = 0x40, kFoundSources = 0x42
    };

    using Clock = std::chrono::steady_clock;

    // The state of one file, shared by the threads that talk to its sources.
    struct Download
    {
        struct Source { ed2k::Endpoint endpoint; Clock::time_point next{}; bool busy{false}; int failures{0}; };
        enum class Part : std::uint8_t { Missing, Claimed, Done };

        Job& job;
        const ed2k::Link link;
        const std::filesystem::path path, map_path;
        std::atomic<bool> stop{false};
        std::atomic<int> connected{0}, transferring{0};

        Download(Job& owner, const ed2k::Link& file)
            : job(owner), link(file), path(partial_path(owner.transfer)), map_path(partial_path(owner.transfer, "parts")),
              parts_((file.size + kPartSize - 1) / kPartSize, Part::Missing), received_(parts_.size(), 0)
        {
            file_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0644);
            if (file_ < 0 || ::ftruncate(file_, static_cast<off_t>(link.size)) != 0)
            {
                const auto reason = std::string(std::strerror(errno));
                if (file_ >= 0) ::close(file_);
                throw std::runtime_error("Cannot write to " + path.parent_path().string() + ": " + reason);
            }
            // Verified parts from an earlier run
            std::ifstream map(map_path, std::ios::binary);
            const std::string saved{std::istreambuf_iterator<char>(map), std::istreambuf_iterator<char>()};
            if (saved.size() == parts_.size())
                for (std::size_t i = 0; i < saved.size(); ++i)
                    if (saved[i] == '1') { parts_[i] = Part::Done; received_[i] = part_length(i); }
            job.control.total = static_cast<std::int64_t>(link.size);
            report();
        }
        ~Download() { if (file_ >= 0) ::close(file_); }

        std::uint64_t part_length(std::size_t part) const { return std::min(kPartSize, link.size - part * kPartSize); }

        void add_source(const ed2k::Endpoint& endpoint)
        {
            std::lock_guard lock(mutex_);
            if (endpoint.port == 0 || sources_.size() >= 500) return;
            for (const auto& source : sources_) if (source.endpoint == endpoint) return;
            sources_.push_back({endpoint});
        }

        // The index of a source that may be contacted now
        std::optional<std::size_t> take_source(ed2k::Endpoint& endpoint)
        {
            std::lock_guard lock(mutex_);
            for (std::size_t i = 0; i < sources_.size(); ++i)
                if (auto& source = sources_[i]; !source.busy && Clock::now() >= source.next)
                {
                    source.busy = true;
                    endpoint = source.endpoint;
                    return i;
                }
            return std::nullopt;
        }

        void release_source(std::size_t index, bool reached)
        {
            std::lock_guard lock(mutex_);
            auto& source = sources_[index];
            source.busy = false;
            source.failures = reached ? 0 : source.failures + 1;
            source.next = Clock::now() + (reached ? Clock::duration(kAskAgain) : std::chrono::minutes(std::min(1 << std::min(source.failures, 5), 30)));
        }

        // Accept a connection from a client we are queued at or asked to call.
        bool offer(ed2k::Connection& connection, std::uint32_t client_id)
        {
            std::lock_guard lock(mutex_);
            const auto address = connection.remote_address();
            const bool known = callbacks_.contains(client_id) || std::any_of(sources_.begin(), sources_.end(), [&](const auto& source) {
                return source.endpoint.address == address;
            });
            if (!known || stop || incoming_.size() >= 16) return false;
            connection.set_stop(stop);
            incoming_.push_back(std::move(connection));
            return true;
        }

        std::optional<ed2k::Connection> take_incoming()
        {
            std::lock_guard lock(mutex_);
            if (incoming_.empty()) return std::nullopt;
            std::optional<ed2k::Connection> connection(std::move(incoming_.front()));
            incoming_.pop_front();
            return connection;
        }

        void expect_callback(std::uint32_t client_id)
        {
            std::lock_guard lock(mutex_);
            callbacks_.insert(client_id);
        }

        bool needs_hashes()
        {
            std::lock_guard lock(mutex_);
            return hashes_.empty() && link.size >= kPartSize;
        }

        // Files of one part or more carry a list of part hashes, trusted only
        // if it hashes to the value in the link.
        void set_hashes(std::vector<ed2k::Hash> hashes)
        {
            ed2k::Md4 md4;
            for (const auto& hash : hashes) md4.update(hash.data(), hash.size());
            // An exact multiple of the part size ends with an empty part.
            if (hashes.size() != link.size / kPartSize + 1 || md4.finish() != link.hash)
                throw ed2k::ConnectionClosed("Source sent invalid part hashes");
            std::lock_guard lock(mutex_);
            hashes_ = std::move(hashes);
        }

        std::optional<std::size_t> claim_part(const std::vector<bool>& available)
        {
            std::lock_guard lock(mutex_);
            for (std::size_t i = 0; i < parts_.size(); ++i)
                if (parts_[i] == Part::Missing && (available.empty() || available[i]))
                {
                    parts_[i] = Part::Claimed;
                    return i;
                }
            return std::nullopt;
        }

        void abandon_part(std::size_t part)
        {
            std::lock_guard lock(mutex_);
            if (parts_[part] != Part::Claimed) return;
            parts_[part] = Part::Missing;
            received_[part] = 0;
            report();
        }

        void write(std::uint64_t position, std::string_view data)
        {
            {
                std::lock_guard lock(mutex_);
                received_[position / kPartSize] += data.size();
                report();
            }
            while (!data.empty())
            {
                const auto written = ::pwrite(file_, data.data(), data.size(), static_cast<off_t>(position));
                if (written < 0 && errno == EINTR) continue;
                if (written <= 0)
                {
                    fail("Cannot write file: " + std::string(std::strerror(errno)));
                    throw DownloadStopped();
                }
                position += static_cast<std::uint64_t>(written);
                data.remove_prefix(static_cast<std::size_t>(written));
            }
        }

        // Check a downloaded part and record it. False if the data is bad.
        bool verify_part(std::size_t part)
        {
            ed2k::Md4 md4;
            std::vector<char> buffer(1 << 20);
            for (std::uint64_t done = 0; done < part_length(part);)
            {
                const auto count = ::pread(file_, buffer.data(), std::min<std::uint64_t>(buffer.size(), part_length(part) - done),
                                           static_cast<off_t>(part * kPartSize + done));
                if (count <= 0) return false;
                md4.update(buffer.data(), static_cast<std::size_t>(count));
                done += static_cast<std::uint64_t>(count);
            }
            const auto hash = md4.finish();
            std::lock_guard lock(mutex_);
            if (hash != (link.size < kPartSize ? link.hash : hashes_[part])) return false;
            ::fdatasync(file_);
            parts_[part] = Part::Done;
            std::string map;
            for (const auto state : parts_) map += state == Part::Done ? '1' : '0';
            std::ofstream(map_path, std::ios::binary | std::ios::trunc) << map;
            return true;
        }

        bool complete()
        {
            std::lock_guard lock(mutex_);
            return std::all_of(parts_.begin(), parts_.end(), [](Part part) { return part == Part::Done; });
        }

        std::filesystem::path finish_file()
        {
            std::error_code ignored;
            std::filesystem::remove(map_path, ignored);
            return path;
        }

        void fail(std::string reason) { std::lock_guard lock(mutex_); if (failure_.empty()) failure_ = std::move(reason); }
        void check_failure()
        {
            std::lock_guard lock(mutex_);
            if (!failure_.empty()) throw std::runtime_error(failure_);
        }

    private:
        void report()
        {
            std::uint64_t total = 0;
            for (const auto bytes : received_) total += bytes;
            job.control.downloaded = static_cast<std::int64_t>(total);
        }

        int file_{-1};
        std::mutex mutex_;
        std::vector<Part> parts_;
        std::vector<std::uint64_t> received_;
        std::vector<ed2k::Hash> hashes_;
        std::vector<Source> sources_;
        std::deque<ed2k::Connection> incoming_;
        std::set<std::uint32_t> callbacks_;
        std::string failure_;
    };

    // Lets the listener find a download while it runs
    struct Registration
    {
        Ed2kEngine& engine;
        Download& download;
        Registration(Ed2kEngine& owner, Download& item) : engine(owner), download(item)
        {
            std::lock_guard lock(engine.downloads_mutex_);
            engine.downloads_.insert(&download);
        }
        ~Registration()
        {
            std::lock_guard lock(engine.downloads_mutex_);
            engine.downloads_.erase(&download);
        }
    };

    struct Counter
    {
        std::atomic<int>& value;
        explicit Counter(std::atomic<int>& counter) : value(counter) { ++value; }
        ~Counter() { --value; }
        Counter(const Counter&) = delete;
        Counter& operator=(const Counter&) = delete;
    };

    std::string hello_body() const
    {
        ed2k::Writer body;
        body.hash(user_hash_).u32(client_id_).u16(listen_port_).u32(3)
            .tag(0x01, "FetchStation").tag(0x11, 0x3C)
            .tag(0xFE, 1u << 4);  // Supports files over 4 GB
        return body.u32(0).u16(0).data;
    }

    void serve_sources(Download& download)
    {
        try
        {
            while (!download.stop)
            {
                if (auto incoming = download.take_incoming())
                {
                    try { exchange(download, *incoming); }
                    catch (const DownloadStopped&) { throw; }
                    catch (const std::exception&) {}
                    continue;
                }
                ed2k::Endpoint endpoint;
                const auto source = download.take_source(endpoint);
                if (!source) { HttpClient::wait(std::chrono::milliseconds(200), download.stop); continue; }
                bool reached = false;
                try
                {
                    auto connection = ed2k::Connection::open(endpoint, download.stop, std::chrono::seconds(15));
                    ed2k::Writer hello;
                    hello.u8(16);
                    connection.send(ed2k::kEdonkey, kHello, hello.data + hello_body());
                    const auto deadline = Clock::now() + std::chrono::seconds(30);
                    while (!reached && Clock::now() < deadline)
                        if (const auto packet = connection.receive(std::chrono::seconds(1)))
                            reached = packet->protocol == ed2k::kEdonkey && packet->opcode == kHelloAnswer;
                    if (reached) exchange(download, connection);
                }
                catch (const DownloadStopped&) { throw; }
                catch (const std::exception&) {}  // This source is unusable; there may be others
                download.release_source(*source, reached);
            }
        }
        catch (const DownloadStopped&) {}
    }

    // Ask a connected client for the file and download what it offers.
    void exchange(Download& download, ed2k::Connection& connection)
    {
        const Counter counter(download.connected);
        const auto& hash = download.link.hash;
        const std::string file(reinterpret_cast<const char*>(hash.data()), hash.size());
        connection.send(ed2k::kEdonkey, kRequestName, file);
        connection.send(ed2k::kEdonkey, kSetFile, file);

        std::vector<bool> available;
        bool offered = false, asked = false, accepted = false;
        auto idle_since = Clock::now();
        while (true)
        {
            if (accepted && offered && !download.needs_hashes())
            {
                fetch_parts(download, connection, available);
                connection.send(ed2k::kEdonkey, kCancelTransfer);
                return;
            }
            const auto packet = connection.receive(std::chrono::seconds(1));
            if (!packet)
            {
                // In a queue: the client calls us back when it is our turn.
                if (Clock::now() - idle_since > std::chrono::minutes(2)) return;
                continue;
            }
            idle_since = Clock::now();
            if (packet->protocol != ed2k::kEdonkey) continue;  // eMule extensions we do not use
            ed2k::Reader reader(packet->payload);
            switch (packet->opcode)
            {
                case kNoSuchFile: return;
                case kAcceptUpload: accepted = true; break;
                case kFileStatus:
                {
                    if (reader.hash() != hash) break;
                    available = read_part_map(reader, download.link.size);
                    offered = true;
                    if (download.needs_hashes()) connection.send(ed2k::kEdonkey, kHashSetRequest, file);
                    if (!asked) connection.send(ed2k::kEdonkey, kStartUpload, file);
                    asked = true;
                    break;
                }
                case kHashSetAnswer:
                {
                    if (reader.hash() != hash) break;
                    std::vector<ed2k::Hash> hashes(reader.u16());
                    for (auto& part : hashes) part = reader.hash();
                    if (download.needs_hashes()) download.set_hashes(std::move(hashes));
                    break;
                }
                default: break;
            }
        }
    }

    // A client with the whole file sends an empty map.
    static std::vector<bool> read_part_map(ed2k::Reader& reader, std::uint64_t size)
    {
        const std::size_t count = reader.u16();
        if (count == 0) return {};
        if (count != size / kPartSize + 1) throw ed2k::ConnectionClosed("Source has a different file");
        std::vector<bool> parts;
        while (parts.size() < count)
        {
            const auto bits = reader.u8();
            for (int bit = 0; bit < 8 && parts.size() < count; ++bit) parts.push_back(bits >> bit & 1);
        }
        return parts;
    }

    void fetch_parts(Download& download, ed2k::Connection& connection, const std::vector<bool>& available)
    {
        const Counter counter(download.transferring);
        int bad_parts = 0;
        while (const auto part = download.claim_part(available))
        {
            try
            {
                if (!fetch_part(download, connection, *part)) { download.abandon_part(*part); return; }
            }
            catch (...) { download.abandon_part(*part); throw; }
            if (!download.verify_part(*part))
            {
                download.abandon_part(*part);
                if (++bad_parts >= 2) throw ed2k::ConnectionClosed("Source sent corrupt data");
            }
        }
    }

    // False if the source ended our turn.
    bool fetch_part(Download& download, ed2k::Connection& connection, std::size_t part)
    {
        const std::uint64_t start = part * kPartSize, end = start + download.part_length(part);
        for (std::uint64_t position = start; position < end;)
        {
            // Three blocks are requested at a time, the most a request holds.
            std::array<std::uint64_t, 3> from{}, to{};
            for (int i = 0; i < 3 && position < end; ++i)
            {
                from[i] = position;
                to[i] = position = std::min(position + kBlockSize, end);
            }
            const bool large = to[0] > 0xFFFFFFFFull || to[1] > 0xFFFFFFFFull || to[2] > 0xFFFFFFFFull;
            ed2k::Writer request;
            request.hash(download.link.hash);
            for (const auto* edges : {&from, &to})
                for (const auto value : *edges)
                    if (large) request.u64(value); else request.u32(static_cast<std::uint32_t>(value));
            connection.send(large ? ed2k::kEmule : ed2k::kEdonkey, large ? kRequestParts64 : kRequestParts, request.data);

            // Blocks arrive in order, split into smaller pieces.
            std::array<std::uint64_t, 3> next = from;
            auto last_data = Clock::now();
            while (next != to)
            {
                const auto packet = connection.receive(std::chrono::seconds(1));
                if (!packet)
                {
                    if (Clock::now() - last_data > std::chrono::seconds(60)) return false;
                    continue;
                }
                const bool wide = packet->protocol == ed2k::kEmule && packet->opcode == kSendingPart64;
                if (packet->protocol == ed2k::kEdonkey && packet->opcode == kOutOfParts) return false;
                if (!wide && !(packet->protocol == ed2k::kEdonkey && packet->opcode == kSendingPart)) continue;
                ed2k::Reader reader(packet->payload);
                if (reader.hash() != download.link.hash) continue;
                const std::uint64_t data_start = wide ? reader.u64() : reader.u32();
                const std::uint64_t data_end = wide ? reader.u64() : reader.u32();
                int block = 0;
                while (block < 3 && !(data_start == next[block] && data_end > data_start && data_end <= to[block])) ++block;
                if (block == 3) throw ed2k::ConnectionClosed("Source sent data that was not requested");
                download.write(data_start, reader.raw(data_end - data_start));
                next[block] = data_end;
                last_data = Clock::now();
                throttle(download, data_end - data_start);
            }
        }
        return true;
    }

    // Keep a download within its limit by sleeping in proportion to the data.
    // Each connection does this, so the limit is shared between them.
    static void throttle(Download& download, std::uint64_t bytes)
    {
        const auto limit = download.job.control.rate_limit.load();
        if (limit <= 0) return;
        const double seconds = static_cast<double>(bytes) * std::max(1, download.transferring.load()) / static_cast<double>(limit);
        HttpClient::wait(std::chrono::milliseconds(static_cast<int>(std::min(seconds, 30.0) * 1000)), download.stop);
    }

    // Servers

    void ask_servers(Download& download)
    {
        try
        {
            while (true)
            {
                for (const auto& server : options_.servers)
                {
                    try { if (const auto endpoint = ed2k::parse_endpoint(server)) ask_server(download, *endpoint); }
                    catch (const DownloadStopped&) { throw; }
                    catch (const std::exception&) {}  // Try the next server
                }
                HttpClient::wait(std::chrono::minutes(20), download.stop);
            }
        }
        catch (const DownloadStopped&) {}
    }

    void ask_server(Download& download, const ed2k::Endpoint& endpoint)
    {
        auto connection = ed2k::Connection::open(endpoint, download.stop, std::chrono::seconds(15));
        ed2k::Writer login;
        login.hash(user_hash_).u32(0).u16(listen_port_).u32(3)
            .tag(0x01, "FetchStation").tag(0x11, 0x3C)
            .tag(0x20, 0x0100);  // Supports files over 4 GB
        connection.send(ed2k::kEdonkey, kLogin, login.data);

        auto deadline = Clock::now() + std::chrono::seconds(30);
        bool low_id = true;
        while (Clock::now() < deadline)
        {
            const auto packet = connection.receive(std::chrono::seconds(1));
            if (!packet || packet->protocol != ed2k::kEdonkey) continue;
            ed2k::Reader reader(packet->payload);
            if (packet->opcode == kIdChange)
            {
                const auto id = reader.u32();
                client_id_ = id;
                low_id = id < 0x1000000;
                ed2k::Writer request;
                request.hash(download.link.hash);
                if (download.link.size > 0xFFFFFFFFull) request.u32(0).u64(download.link.size);
                else request.u32(static_cast<std::uint32_t>(download.link.size));
                connection.send(ed2k::kEdonkey, kGetSources, request.data);
            }
            else if (packet->opcode == kFoundSources)
            {
                if (reader.hash() != download.link.hash) continue;
                for (int left = reader.u8(); left > 0; --left)
                {
                    ed2k::Endpoint source;
                    source.address = reader.address();
                    source.port = reader.u16();
                    std::uint32_t id;
                    std::memcpy(&id, &source.address, 4);
                    if (id >= 0x1000000) download.add_source(source);
                    else if (!low_id)
                    {
                        // Behind a firewall: the server asks it to call us.
                        download.expect_callback(id);
                        connection.send(ed2k::kEdonkey, kCallbackRequest, ed2k::Writer().u32(id).data);
                    }
                }
                // Stay connected briefly so that callbacks can be relayed.
                deadline = std::min(deadline, Clock::now() + std::chrono::seconds(10));
            }
        }
    }

    // Incoming connections, by which clients tell us our turn has come

    void start_listening()
    {
        std::lock_guard lock(downloads_mutex_);
        if (listen_socket_ >= 0) return;
        const int descriptor = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (descriptor < 0) return;
        const int reuse = 1;
        ::setsockopt(descriptor, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        address.sin_port = htons(options_.port);
        socklen_t size = sizeof address;
        if (::bind(descriptor, reinterpret_cast<sockaddr*>(&address), size) != 0 || ::listen(descriptor, 32) != 0 ||
            ::getsockname(descriptor, reinterpret_cast<sockaddr*>(&address), &size) != 0)
        {
            ::close(descriptor);  // Downloads still work from sources with free slots
            return;
        }
        listen_port_ = ntohs(address.sin_port);
        listen_socket_ = descriptor;
        listener_ = std::thread([this] { listen(); });
    }

    void listen()
    {
        while (!stop_listening_)
        {
            pollfd entry{listen_socket_, POLLIN, 0};
            if (::poll(&entry, 1, 200) <= 0) continue;
            const int descriptor = ::accept4(listen_socket_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (descriptor < 0) continue;
            try
            {
                ed2k::Connection connection(descriptor, stop_listening_);
                // Short, because one slow caller holds up the others.
                const auto packet = connection.receive(std::chrono::seconds(3));
                if (!packet || packet->protocol != ed2k::kEdonkey || packet->opcode != kHello) continue;
                ed2k::Reader reader(packet->payload);
                reader.u8();
                reader.hash();
                const auto id = reader.u32();
                connection.send(ed2k::kEdonkey, kHelloAnswer, hello_body());
                std::lock_guard lock(downloads_mutex_);
                for (auto* download : downloads_) if (download->offer(connection, id)) break;
            }
            catch (const std::exception&) {}
        }
    }

    const Ed2kOptions options_;
    ed2k::Hash user_hash_{};
    std::atomic<std::uint32_t> client_id_{0};
    std::atomic<std::uint16_t> listen_port_{0};
    std::atomic<bool> stop_listening_{false};
    int listen_socket_{-1};
    std::mutex downloads_mutex_;
    std::set<Download*> downloads_;
    std::thread listener_;
};

} // namespace tf::infrastructure::engines
