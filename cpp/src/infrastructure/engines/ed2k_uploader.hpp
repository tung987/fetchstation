#pragma once

#include "ed2k_protocol.hpp"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

namespace tf::infrastructure::engines::ed2k
{

inline constexpr std::uint64_t kPartSize = 9728000;

// Threads that end by themselves. Ended ones are collected when another starts.
class ThreadGroup
{
public:
    ~ThreadGroup() { join(); }
    // False if there are already that many.
    bool start(std::size_t limit, std::function<void()> work)
    {
        std::lock_guard lock(mutex_);
        for (auto it = threads_.begin(); it != threads_.end();)
            if (it->done) { it->thread.join(); it = threads_.erase(it); } else ++it;
        if (threads_.size() >= limit) return false;
        auto& item = threads_.emplace_back();
        item.thread = std::thread([&item, work = std::move(work)] {
            try { work(); } catch (const std::exception&) {}
            item.done = true;
        });
        return true;
    }
    void join()
    {
        std::lock_guard lock(mutex_);
        for (auto& item : threads_) if (item.thread.joinable()) item.thread.join();
        threads_.clear();
    }

private:
    struct Item { std::thread thread; std::atomic<bool> done{false}; };
    std::mutex mutex_;
    std::list<Item> threads_;
};

// A file that others may download, or what we have of it so far
struct SharedFile
{
    Hash hash{};
    std::uint64_t size{0};
    std::string name;
    std::vector<Hash> part_hashes;     // Empty for files smaller than one part
    std::vector<bool> parts;           // What we have; empty means all
    std::shared_ptr<const int> file;   // An open descriptor
};

// Opens a file so that it closes with its last user.
inline std::shared_ptr<const int> open_shared(const std::string& path)
{
    const int descriptor = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (descriptor < 0) return nullptr;
    return {new int(descriptor), [](const int* value) { ::close(*value); delete value; }};
}

struct UploadSettings
{
    bool enabled{false};
    int slots{3};
    std::int64_t rate{0};  // Bytes per second for all together; 0 is unlimited
};

// Serves files to other clients. When all slots are taken, clients wait in a
// queue, in which they keep their place after they hang up: we then call them.
class Uploader
{
public:
    using Find = std::function<std::optional<SharedFile>(const Hash&)>;
    using Call = std::function<std::optional<Connection>(const Endpoint&, std::atomic<bool>&)>;  // Connect and introduce ourselves

    Uploader(Find find, Call call) : find_(std::move(find)), call_(std::move(call)), caller_([this] { call_waiting(); }) {}
    ~Uploader()
    {
        stop_ = true;
        caller_.join();
        calls_.join();
    }

    void configure(UploadSettings settings) { std::lock_guard lock(mutex_); settings_ = settings; }
    bool enabled() { std::lock_guard lock(mutex_); return settings_.enabled; }
    std::uint64_t uploaded() const { return uploaded_; }

    // Whether a packet asks for a file, and not for our own download to go on
    static bool is_request(const Packet& packet)
    {
        return packet.protocol == kEdonkey && (packet.opcode == kRequestName || packet.opcode == kSetFile ||
                                               packet.opcode == kHashSetRequest || packet.opcode == kStartUpload);
    }

    // Serve a client until it hangs up. `client.port` is 0 if it cannot be called.
    void serve(Connection& connection, const Endpoint& client) { serve(connection, client, nullptr); }

private:
    using Clock = std::chrono::steady_clock;
    enum Opcode : std::uint8_t
    {
        kRequestParts = 0x47, kNoSuchFile = 0x48, kEndOfDownload = 0x49, kSendingPart = 0x46, kSetFile = 0x4F, kFileStatus = 0x50,
        kHashSetRequest = 0x51, kHashSetAnswer = 0x52, kStartUpload = 0x54, kAcceptUpload = 0x55, kCancelTransfer = 0x56,
        kOutOfParts = 0x57, kRequestName = 0x58, kNameAnswer = 0x59,
        kQueueRank = 0x60, kSendingPart64 = 0xA2, kRequestParts64 = 0xA3  // eMule extensions
    };
    static constexpr std::uint64_t kPiece = 10240, kMaxRange = 3 * 184320;
    static constexpr std::size_t kMaxQueue = 200;

    struct Ticket { Endpoint client; Hash file{}; bool connected{true}; Clock::time_point expires{}; };
    using Range = std::pair<std::uint64_t, std::uint64_t>;

    struct Slot
    {
        Uploader& owner;
        explicit Slot(Uploader& uploader) : owner(uploader) {}  // Counted by take_slot()
        ~Slot() { std::lock_guard lock(owner.mutex_); --owner.used_; }
        Slot(const Slot&) = delete;
        Slot& operator=(const Slot&) = delete;
    };

    std::shared_ptr<Ticket> enqueue(const Endpoint& client, const Hash& file)
    {
        std::lock_guard lock(mutex_);
        for (const auto& ticket : queue_)
            if (client.port != 0 && ticket->client == client) { ticket->file = file; ticket->connected = true; return ticket; }
        if (queue_.size() >= kMaxQueue) return nullptr;
        return queue_.emplace_back(std::make_shared<Ticket>(Ticket{client, file}));
    }

    std::size_t rank(const std::shared_ptr<Ticket>& ticket)
    {
        std::lock_guard lock(mutex_);
        return static_cast<std::size_t>(std::find(queue_.begin(), queue_.end(), ticket) - queue_.begin()) + 1;
    }

    // A slot, if one is free and nobody waits longer.
    std::unique_ptr<Slot> take_slot(const std::shared_ptr<Ticket>& ticket)
    {
        std::lock_guard lock(mutex_);
        if (used_ >= settings_.slots || queue_.empty() || queue_.front() != ticket) return nullptr;
        queue_.pop_front();
        ++used_;
        return std::make_unique<Slot>(*this);
    }

    void hang_up(const std::shared_ptr<Ticket>& ticket)
    {
        if (!ticket) return;
        std::lock_guard lock(mutex_);
        ticket->connected = false;
        ticket->expires = Clock::now() + std::chrono::hours(1);
        if (ticket->client.port == 0) std::erase(queue_, ticket);
    }

    void call_waiting()
    {
        while (!stop_)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            std::shared_ptr<Ticket> ticket;
            {
                std::lock_guard lock(mutex_);
                std::erase_if(queue_, [&](const auto& item) { return !item->connected && (Clock::now() > item->expires || !settings_.enabled); });
                if (!queue_.empty() && !queue_.front()->connected) ticket = queue_.front();
            }
            if (!ticket) continue;
            std::shared_ptr<Slot> slot = take_slot(ticket);
            if (!slot) continue;
            calls_.start(20, [this, ticket, slot]() mutable {
                auto connection = call_(ticket->client, stop_);
                if (connection) serve(*connection, ticket->client, std::move(slot));
            });
        }
    }

    void serve(Connection& connection, const Endpoint& client, std::shared_ptr<Slot> slot)
    {
        std::optional<SharedFile> file;
        std::shared_ptr<Ticket> ticket;
        struct HangUp { Uploader& owner; std::shared_ptr<Ticket>& ticket; ~HangUp() { owner.hang_up(ticket); } } at_end{*this, ticket};
        std::deque<Range> wanted;
        std::set<Range> asked;  // Clients repeat what they still wait for in each request
        std::uint64_t sent = 0;
        auto active = Clock::now();
        const auto select = [&](const Hash& hash) {
            if (!file || file->hash != hash) { file = find_(hash); wanted.clear(); asked.clear(); }
            if (!file) connection.send(kEdonkey, kNoSuchFile, Writer().hash(hash).data);
            return file.has_value();
        };
        if (slot) connection.send(kEdonkey, kAcceptUpload);
        while (enabled())
        {
            const auto packet = connection.receive(slot && !wanted.empty() ? std::chrono::milliseconds(0) : std::chrono::milliseconds(200));
            if (packet)
            {
                Reader reader(packet->payload);
                const bool known = packet->protocol == kEdonkey || packet->opcode == kRequestParts64;
                if (known) active = Clock::now();
                if (!known) {}  // Extensions we do not use
                else if (packet->opcode == kRequestName)
                {
                    if (select(reader.hash()))
                        connection.send(kEdonkey, kNameAnswer, Writer().hash(file->hash).u16(static_cast<std::uint16_t>(file->name.size())).raw(file->name.data(), file->name.size()).data);
                }
                else if (packet->opcode == kSetFile)
                {
                    if (select(reader.hash())) connection.send(kEdonkey, kFileStatus, Writer().hash(file->hash).raw_text(part_map(*file)).data);
                }
                else if (packet->opcode == kHashSetRequest)
                {
                    if (select(reader.hash()) && !file->part_hashes.empty())
                    {
                        Writer answer;
                        answer.hash(file->hash).u16(static_cast<std::uint16_t>(file->part_hashes.size()));
                        for (const auto& hash : file->part_hashes) answer.hash(hash);
                        connection.send(kEdonkey, kHashSetAnswer, answer.data);
                    }
                }
                else if (packet->opcode == kStartUpload)
                {
                    if (reader.remaining() >= 16 && !select(reader.hash())) continue;
                    if (!file) continue;
                    if (slot) connection.send(kEdonkey, kAcceptUpload);
                    else if (!ticket && (ticket = enqueue(client, file->hash)) && !(slot = take_slot(ticket)))
                        connection.send(kEmule, kQueueRank, Writer().u16(static_cast<std::uint16_t>(rank(ticket))).u64(0).u16(0).data);
                    else if (slot) { ticket = nullptr; connection.send(kEdonkey, kAcceptUpload); }
                }
                else if (packet->opcode == kRequestParts || packet->opcode == kRequestParts64)
                {
                    if (!slot || !select(reader.hash())) continue;
                    const bool wide = packet->opcode == kRequestParts64;
                    std::array<Range, 3> ranges;
                    for (auto& range : ranges) range.first = wide ? reader.u64() : reader.u32();
                    for (auto& range : ranges) range.second = wide ? reader.u64() : reader.u32();
                    for (const auto& range : ranges)
                        if (range.first < range.second && range.second - range.first <= kMaxRange && have(*file, range) && asked.insert(range).second)
                            wanted.push_back(range);
                }
                else if (packet->opcode == kCancelTransfer || packet->opcode == kEndOfDownload)
                {
                    slot.reset();
                    wanted.clear();
                    asked.clear();
                }
            }
            if (ticket && !slot && (slot = take_slot(ticket)))
            {
                ticket = nullptr;
                active = Clock::now();
                connection.send(kEdonkey, kAcceptUpload);
            }
            if (slot && !wanted.empty())
            {
                auto& range = wanted.front();
                const auto end = std::min(range.first + kPiece, range.second);
                std::string data(end - range.first, '\0');
                if (::pread(*file->file, data.data(), data.size(), static_cast<off_t>(range.first)) != static_cast<ssize_t>(data.size())) return;
                throttle(data.size());
                const bool wide = end > 0xFFFFFFFFull;
                Writer piece;
                piece.hash(file->hash);
                if (wide) piece.u64(range.first).u64(end); else piece.u32(static_cast<std::uint32_t>(range.first)).u32(static_cast<std::uint32_t>(end));
                connection.send(wide ? kEmule : kEdonkey, wide ? kSendingPart64 : kSendingPart, piece.raw(data.data(), data.size()).data);
                uploaded_ += data.size();
                sent += data.size();
                active = Clock::now();
                range.first = end;
                if (range.first == range.second) wanted.pop_front();
                if (sent >= kPartSize && wanted.empty() && others_wait())
                {
                    connection.send(kEdonkey, kOutOfParts);
                    slot.reset();
                    asked.clear();
                    sent = 0;
                    ticket = enqueue(client, file->hash);
                }
            }
            // A slot is not for keeping. Clients in the queue may stay connected.
            if (Clock::now() - active > (ticket ? std::chrono::seconds(600) : std::chrono::seconds(40))) return;
        }
    }

    bool others_wait() { std::lock_guard lock(mutex_); return !queue_.empty(); }

    // The parts as bits. An exact multiple of the part size ends with an empty part.
    static std::string part_map(const SharedFile& file)
    {
        if (file.parts.empty()) return Writer().u16(0).data;
        Writer map;
        const auto count = file.size / kPartSize + 1;
        map.u16(static_cast<std::uint16_t>(count));
        for (std::uint64_t i = 0; i < count; i += 8)
        {
            std::uint8_t bits = 0;
            for (std::uint64_t bit = 0; bit < 8 && i + bit < count; ++bit)
                if (i + bit >= file.parts.size() || file.parts[i + bit]) bits |= static_cast<std::uint8_t>(1u << bit);
            map.u8(bits);
        }
        return map.data;
    }

    static bool have(const SharedFile& file, const Range& range)
    {
        if (range.second > file.size) return false;
        for (auto part = range.first / kPartSize; !file.parts.empty() && part <= (range.second - 1) / kPartSize; ++part)
            if (part >= file.parts.size() || !file.parts[part]) return false;
        return true;
    }

    void throttle(std::size_t bytes)
    {
        Clock::time_point start;
        {
            std::lock_guard lock(mutex_);
            if (settings_.rate <= 0) return;
            start = std::max(next_free_, Clock::now());
            next_free_ = start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(static_cast<double>(bytes) / static_cast<double>(settings_.rate)));
        }
        while (Clock::now() < start)
        {
            if (stop_) throw DownloadStopped();
            std::this_thread::sleep_for(std::min<Clock::duration>(start - Clock::now(), std::chrono::milliseconds(50)));
        }
    }

    const Find find_;
    const Call call_;
    std::mutex mutex_;
    UploadSettings settings_;
    std::deque<std::shared_ptr<Ticket>> queue_;
    int used_{0};
    Clock::time_point next_free_{};
    std::atomic<std::uint64_t> uploaded_{0};
    std::atomic<bool> stop_{false};
    ThreadGroup calls_;
    std::thread caller_;
};

} // namespace tf::infrastructure::engines::ed2k
