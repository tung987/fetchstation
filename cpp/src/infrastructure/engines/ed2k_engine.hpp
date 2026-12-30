#pragma once

#include "../../application/ed2k_engine.hpp"
#include "ed2k_protocol.hpp"
#include "ed2k_uploader.hpp"
#include "kad.hpp"
#include "worker_engine.hpp"

#include <deque>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <sys/stat.h>

namespace tf::infrastructure::engines
{

struct Ed2kOptions
{
    std::uint16_t port{4662};          // Incoming connections; 0 picks a free port
    std::vector<std::string> servers;  // host:port
    std::filesystem::path state_directory;  // Identity, Kad contacts and shared files; empty keeps nothing
    bool private_network{false};       // Kad with private addresses, for tests
};

// Can be changed while running
struct Ed2kSettings
{
    bool kad{false};
    std::string nodes_url;
    ed2k::UploadSettings upload;
    bool operator==(const Ed2kSettings& other) const
    {
        return kad == other.kad && nodes_url == other.nodes_url && upload.enabled == other.upload.enabled &&
               upload.slots == other.upload.slots && upload.rate == other.upload.rate;
    }
};

// Downloads files from the eD2k network. Sources come from the link itself and
// from eD2k servers and Kad. Data is accepted only in whole parts that match the hashes
// covered by the link, so a bad source cannot corrupt the result.
//
// If sharing is on, others can download the files that were started meanwhile,
// from their first complete part on. They find them through Kad.
class Ed2kEngine final : public WorkerEngine<tf::application::Ed2kEngine>
{
public:
    explicit Ed2kEngine(tf::application::EventBus& event_bus, Ed2kOptions options = {}, Ed2kSettings settings = {})
        : WorkerEngine(event_bus), options_(std::move(options)),
          uploader_([this](const ed2k::Hash& hash) { return find_shared(hash); },
                    [this](const ed2k::Endpoint& client, std::atomic<bool>& stop) { return call(client, stop); })
    {
        load_shared();
        std::random_device random;
        for (auto& byte : user_hash_) byte = static_cast<std::uint8_t>(random());
        user_hash_[5] = 14;  // How eMule-compatible clients mark their identity
        user_hash_[14] = 111;
        load_identity();
        configure(std::move(settings));
        publisher_ = std::thread([this] { publish_shared(); });
    }

    void configure(Ed2kSettings settings)
    {
        {
            std::lock_guard lock(settings_mutex_);
            if (!kad_ || settings.nodes_url != settings_.nodes_url)
                kad_ = std::make_shared<kad::Client>(kad::Options{
                    options_.state_directory.empty() ? std::filesystem::path() : options_.state_directory / "kad-nodes.dat",
                    settings.nodes_url, options_.private_network});
            settings_ = settings;
        }
        uploader_.configure(settings.upload);
        // Others may call at any time, not only while we download.
        if (settings.upload.enabled) start_listening();
    }

    std::uint64_t uploaded_bytes() const { return uploader_.uploaded(); }
    std::uint16_t listen_port() const { return listen_port_; }
    // Opens the port now rather than with the first download. 0 if that fails.
    std::uint16_t open_port() { start_listening(); return listen_port_; }

    ~Ed2kEngine() override
    {
        stop_all();
        stop_listening_ = true;
        if (listener_.joinable()) listener_.join();
        if (publisher_.joinable()) publisher_.join();
        callers_.join();
        if (listen_socket_ >= 0) ::close(listen_socket_);
    }

protected:
    void run(Job& job) override
    {
        const auto link = ed2k::parse_link(job.transfer.source);
        if (!link) throw std::runtime_error("This is not a valid eD2k file link");
        const bool sharing = uploader_.enabled();
        if (link->sources.empty() && options_.servers.empty() && !kad())
            throw std::runtime_error("No way to find this file: the link names no sources, no eD2k servers are configured and Kad is off");
        start_listening();
        Download download(job, *link, sharing);
        const Registration registration(*this, download);
        for (const auto& source : link->sources)
            if (const auto endpoint = ed2k::parse_endpoint(source)) download.add_source(*endpoint);

        std::vector<std::thread> workers;
        std::exception_ptr failure;
        try
        {
            if (!options_.servers.empty()) workers.emplace_back([&] { ask_servers(download); });
            workers.emplace_back([&] { ask_kad(download); });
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
        if (sharing) share(*link, download.hashes(), job.output);
    }

private:
    static constexpr std::uint64_t kPartSize = ed2k::kPartSize;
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

        const bool shareable;

        Download(Job& owner, const ed2k::Link& file, bool share)
            : job(owner), link(file), path(partial_path(owner.transfer)), map_path(partial_path(owner.transfer, "parts")), shareable(share),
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
            const bool known = callbacks_.contains(client_id) || callers_.contains(address) || std::any_of(sources_.begin(), sources_.end(), [&](const auto& source) {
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

        bool knows(std::uint32_t address, std::uint32_t client_id)
        {
            std::lock_guard lock(mutex_);
            return callbacks_.contains(client_id) || callers_.contains(address) ||
                   std::any_of(sources_.begin(), sources_.end(), [&](const auto& source) { return source.endpoint.address == address; });
        }

        // False if this address was already asked to call.
        bool expect_caller(std::uint32_t address)
        {
            std::lock_guard lock(mutex_);
            return callers_.insert(address).second;
        }

        std::vector<ed2k::Hash> hashes() { std::lock_guard lock(mutex_); return hashes_; }

        // What others can already have of a file of several parts
        std::optional<ed2k::SharedFile> shared()
        {
            std::lock_guard lock(mutex_);
            if (!shareable || hashes_.empty() || std::find(parts_.begin(), parts_.end(), Part::Done) == parts_.end()) return std::nullopt;
            ed2k::SharedFile file{link.hash, link.size, link.name, hashes_, {}, ed2k::open_shared(path.string())};
            for (const auto part : parts_) file.parts.push_back(part == Part::Done);
            return file.file ? std::optional(std::move(file)) : std::nullopt;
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

        // Reserve time for received data. Returns how far we are ahead of the limit.
        Clock::duration spend(Clock::duration cost)
        {
            std::lock_guard lock(mutex_);
            next_free_ = std::max(next_free_, Clock::now()) + cost;
            return next_free_ - Clock::now();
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
        std::set<std::uint32_t> callbacks_, callers_;
        std::string failure_;
        Clock::time_point next_free_{};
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
                            reached = packet->protocol == ed2k::kEdonkey && packet->opcode == kHelloAnswer && !is_self(*packet);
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

    // Keep a download within its limit, which all its connections share. Short
    // delays are saved up, because a sleep takes at least 50 ms.
    static void throttle(Download& download, std::uint64_t bytes)
    {
        const auto limit = download.job.control.rate_limit.load();
        if (limit <= 0) return;
        const auto ahead = download.spend(std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>(static_cast<double>(bytes) / static_cast<double>(limit))));
        if (ahead > std::chrono::milliseconds(50))
            HttpClient::wait(std::chrono::duration_cast<std::chrono::milliseconds>(std::min<Clock::duration>(ahead, std::chrono::seconds(30))), download.stop);
    }

    // Kad

    std::shared_ptr<kad::Client> kad()
    {
        std::lock_guard lock(settings_mutex_);
        return settings_.kad ? kad_ : nullptr;
    }

    void ask_kad(Download& download)
    {
        try
        {
            while (true)
            {
                const auto client = kad();
                if (client)
                    try
                    {
                        client->find_sources(download.link.hash, download.link.size, download.stop, [&](const kad::Source& source) {
                            if (!source.behind_firewall) download.add_source(source.endpoint);
                            else if (reachable() && listen_port_ != 0 && download.expect_caller(source.endpoint.address))
                                client->request_callback(source, download.link.hash, listen_port_);
                        });
                    }
                    catch (const DownloadStopped&) { throw; }
                    catch (const std::exception&) {}
                HttpClient::wait(!client ? std::chrono::seconds(5) : client->contact_count() == 0 ? std::chrono::seconds(300) : std::chrono::seconds(1800), download.stop);
            }
        }
        catch (const DownloadStopped&) {}
    }

    // A server gives a high number to clients that it can connect to. Unknown
    // counts as reachable, so that it works without servers.
    bool reachable() const { return client_id_ == 0 || client_id_ >= 0x1000000; }

    // Sharing

    struct Finished
    {
        ed2k::Hash hash{};
        std::uint64_t size{0};
        std::int64_t modified{0};
        std::vector<ed2k::Hash> hashes;
        std::string path;
    };

    static std::string hex(const ed2k::Hash& hash)
    {
        std::string text;
        for (const auto byte : hash) { text += "0123456789abcdef"[byte >> 4]; text += "0123456789abcdef"[byte & 15]; }
        return text;
    }
    static std::optional<ed2k::Hash> unhex(std::string_view text)
    {
        if (text.size() != 32 || text.find_first_not_of("0123456789abcdef") != std::string_view::npos) return std::nullopt;
        ed2k::Hash hash;
        for (std::size_t i = 0; i < 16; ++i) hash[i] = static_cast<std::uint8_t>(std::stoi(std::string(text.substr(i * 2, 2)), nullptr, 16));
        return hash;
    }

    std::filesystem::path shared_path() const { return options_.state_directory / "ed2k-shared"; }

    // Keep the same identity, by which others recognise us in their queues.
    void load_identity()
    {
        if (options_.state_directory.empty()) return;
        std::error_code ignored;
        std::filesystem::create_directories(options_.state_directory, ignored);
        const auto path = options_.state_directory / "ed2k-identity";
        std::string text;
        std::ifstream(path) >> text;
        if (const auto hash = unhex(text)) user_hash_ = *hash;
        else std::ofstream(path) << hex(user_hash_) << '\n';
    }

    bool is_self(const ed2k::Packet& answer) const
    {
        return answer.payload.size() >= 16 && std::memcmp(answer.payload.data(), user_hash_.data(), 16) == 0;
    }

    // Each file takes two lines: hash, size, time and part hashes, then the path.
    void load_shared()
    {
        if (options_.state_directory.empty()) return;
        std::ifstream saved(shared_path());
        for (std::string line, path; std::getline(saved, line) && std::getline(saved, path);)
        {
            std::istringstream fields(line);
            Finished file;
            std::string word;
            fields >> word >> file.size >> file.modified;
            const auto hash = unhex(word);
            if (!hash || !fields) continue;
            file.hash = *hash;
            file.path = path;
            while (fields >> word) if (const auto part = unhex(word)) file.hashes.push_back(*part);
            finished_[file.hash] = std::move(file);
        }
    }

    void share(const ed2k::Link& link, std::vector<ed2k::Hash> hashes, const std::string& path)
    {
        struct stat info{};
        if (path.find('\n') != std::string::npos || ::stat(path.c_str(), &info) != 0) return;
        std::lock_guard lock(shared_mutex_);
        finished_[link.hash] = {link.hash, link.size, modified(info), std::move(hashes), path};
        if (options_.state_directory.empty()) return;
        const auto part = shared_path().string() + ".part";
        {
            std::ofstream saved(part, std::ios::trunc);
            for (const auto& [hash, file] : finished_)
            {
                saved << hex(hash) << ' ' << file.size << ' ' << file.modified;
                for (const auto& piece : file.hashes) saved << ' ' << hex(piece);
                saved << '\n' << file.path << '\n';
            }
        }
        std::error_code ignored;
        std::filesystem::rename(part, shared_path(), ignored);
    }

    static std::int64_t modified(const struct stat& info) { return std::int64_t{info.st_mtim.tv_sec} * 1000000000 + info.st_mtim.tv_nsec; }

    // Only as long as the file is where it was and nobody changed it.
    static std::optional<ed2k::SharedFile> open_finished(const Finished& file)
    {
        ed2k::SharedFile result{file.hash, file.size, std::filesystem::path(file.path).filename().string(), file.hashes, {}, ed2k::open_shared(file.path)};
        struct stat info{};
        if (!result.file || ::fstat(*result.file, &info) != 0 || !S_ISREG(info.st_mode) ||
            static_cast<std::uint64_t>(info.st_size) != file.size || modified(info) != file.modified) return std::nullopt;
        return result;
    }

    std::optional<ed2k::SharedFile> find_shared(const ed2k::Hash& hash)
    {
        {
            std::lock_guard lock(shared_mutex_);
            if (const auto it = finished_.find(hash); it != finished_.end())
                if (auto file = open_finished(it->second)) return file;
        }
        std::lock_guard lock(downloads_mutex_);
        for (auto* download : downloads_) if (download->link.hash == hash) if (auto file = download->shared()) return file;
        return std::nullopt;
    }

    std::vector<ed2k::Hash> all_shared()
    {
        std::vector<ed2k::Hash> hashes;
        {
            std::lock_guard lock(shared_mutex_);
            for (const auto& [hash, file] : finished_) hashes.push_back(hash);
        }
        std::lock_guard lock(downloads_mutex_);
        for (auto* download : downloads_) if (download->shareable) hashes.push_back(download->link.hash);
        return hashes;
    }

    // Nodes keep an entry for five hours.
    void publish_shared()
    {
        std::map<ed2k::Hash, Clock::time_point> next;
        Clock::time_point checked{};
        try
        {
            while (true)
            {
                HttpClient::wait(std::chrono::seconds(1), stop_listening_);
                const auto client = kad();
                if (!client || !uploader_.enabled() || listen_port_ == 0) continue;
                for (const auto& hash : all_shared())
                {
                    if (const auto it = next.find(hash); it != next.end() && Clock::now() < it->second) continue;
                    const auto file = find_shared(hash);
                    if (!file) continue;
                    if (!options_.servers.empty() && (checked == Clock::time_point{} || Clock::now() - checked > std::chrono::minutes(30)))
                    {
                        checked = Clock::now();
                        for (const auto& server : options_.servers)
                        {
                            try { if (const auto endpoint = ed2k::parse_endpoint(server)) if (ask_server(nullptr, *endpoint, stop_listening_)) break; }
                            catch (const DownloadStopped&) { throw; }
                            catch (const std::exception&) {}
                        }
                    }
                    // Nobody could use an entry that leads to a closed port.
                    int stored = 0;
                    if (reachable())
                    {
                        try { stored = client->publish(hash, file->size, user_hash_, listen_port_, stop_listening_); }
                        catch (const DownloadStopped&) { throw; }
                        catch (const std::exception&) {}
                    }
                    next[hash] = Clock::now() + (stored > 0 ? std::chrono::minutes(290) : options_.private_network ? std::chrono::minutes(0) : std::chrono::minutes(30));
                }
            }
        }
        catch (const DownloadStopped&) {}
    }

    // Call a client whose turn it is to download from us.
    std::optional<ed2k::Connection> call(const ed2k::Endpoint& client, std::atomic<bool>& stop)
    {
        auto connection = ed2k::Connection::open(client, stop, std::chrono::seconds(15));
        ed2k::Writer hello;
        hello.u8(16);
        connection.send(ed2k::kEdonkey, kHello, hello.data + hello_body());
        for (const auto deadline = Clock::now() + std::chrono::seconds(20); Clock::now() < deadline;)
            if (const auto packet = connection.receive(std::chrono::seconds(1)))
                if (packet->protocol == ed2k::kEdonkey && packet->opcode == kHelloAnswer) return connection;
        return std::nullopt;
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
                    try { if (const auto endpoint = ed2k::parse_endpoint(server)) ask_server(&download, *endpoint, download.stop); }
                    catch (const DownloadStopped&) { throw; }
                    catch (const std::exception&) {}  // Try the next server
                }
                HttpClient::wait(std::chrono::minutes(20), download.stop);
            }
        }
        catch (const DownloadStopped&) {}
    }

    // Look for sources, or without a download only learn whether our port is
    // open. True if the server answered.
    bool ask_server(Download* download, const ed2k::Endpoint& endpoint, std::atomic<bool>& stop)
    {
        auto connection = ed2k::Connection::open(endpoint, stop, std::chrono::seconds(15));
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
                if (!download) return true;
                ed2k::Writer request;
                request.hash(download->link.hash);
                if (download->link.size > 0xFFFFFFFFull) request.u32(0).u64(download->link.size);
                else request.u32(static_cast<std::uint32_t>(download->link.size));
                connection.send(ed2k::kEdonkey, kGetSources, request.data);
            }
            else if (packet->opcode == kFoundSources && download)
            {
                if (reader.hash() != download->link.hash) continue;
                for (int left = reader.u8(); left > 0; --left)
                {
                    ed2k::Endpoint source;
                    source.address = reader.address();
                    source.port = reader.u16();
                    std::uint32_t id;
                    std::memcpy(&id, &source.address, 4);
                    if (id >= 0x1000000) download->add_source(source);
                    else if (!low_id)
                    {
                        // Behind a firewall: the server asks it to call us.
                        download->expect_callback(id);
                        connection.send(ed2k::kEdonkey, kCallbackRequest, ed2k::Writer().u32(id).data);
                    }
                }
                // Stay connected briefly so that callbacks can be relayed.
                deadline = std::min(deadline, Clock::now() + std::chrono::seconds(10));
            }
        }
        return !low_id;
    }

    // Incoming connections, by which clients tell us our turn has come or ask
    // for a file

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
            // Owned here, so that it closes even if there are too many callers.
            const auto connection = std::make_shared<ed2k::Connection>(descriptor, stop_listening_);
            callers_.start(64, [this, connection] { answer(*connection); });
        }
    }

    void answer(ed2k::Connection& connection)
    {
        const auto packet = connection.receive(std::chrono::seconds(10));
        if (!packet || packet->protocol != ed2k::kEdonkey || packet->opcode != kHello) return;
        ed2k::Reader reader(packet->payload);
        reader.u8();
        reader.hash();
        const auto id = reader.u32();
        const auto port = reader.u16();
        connection.send(ed2k::kEdonkey, kHelloAnswer, hello_body());
        const auto address = connection.remote_address();
        bool known = false;
        {
            std::lock_guard lock(downloads_mutex_);
            for (auto* download : downloads_) known = known || download->knows(address, id);
        }
        bool wants_file = !known;
        // It can be a source of ours and a client at the same time: see what it says.
        for (const auto deadline = Clock::now() + std::chrono::milliseconds(1500); known && uploader_.enabled() && Clock::now() < deadline;)
        {
            auto next = connection.receive(std::chrono::milliseconds(100));
            if (!next || next->protocol != ed2k::kEdonkey) continue;
            wants_file = ed2k::Uploader::is_request(*next);
            connection.unread(std::move(*next));
            break;
        }
        if (wants_file)
        {
            // A low number means that it cannot be called.
            if (uploader_.enabled()) uploader_.serve(connection, {address, id != 0 && id < 0x1000000 ? std::uint16_t{0} : port});
            return;
        }
        std::lock_guard lock(downloads_mutex_);
        for (auto* download : downloads_) if (download->offer(connection, id)) break;
    }

    const Ed2kOptions options_;
    ed2k::Hash user_hash_{};
    std::atomic<std::uint32_t> client_id_{0};
    std::atomic<std::uint16_t> listen_port_{0};
    std::atomic<bool> stop_listening_{false};
    int listen_socket_{-1};
    std::mutex downloads_mutex_;
    std::set<Download*> downloads_;
    std::mutex settings_mutex_;
    Ed2kSettings settings_;
    std::shared_ptr<kad::Client> kad_;
    std::mutex shared_mutex_;
    std::map<ed2k::Hash, Finished> finished_;
    ed2k::ThreadGroup callers_;
    std::thread listener_, publisher_;
    ed2k::Uploader uploader_;
};

} // namespace tf::infrastructure::engines
