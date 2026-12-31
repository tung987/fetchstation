#pragma once
#include "../infrastructure/persistence/sqlite_file_checksum_repository.hpp"
#include <openssl/evp.h>
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace tf::application {
namespace fs = std::filesystem;
using tf::infrastructure::persistence::FileChecksum;

class FileChecksumService {
public:
    explicit FileChecksumService(tf::infrastructure::persistence::SqliteFileChecksumRepository& cache)
        : cache_(cache), worker_([this] { work(); }) {}

    ~FileChecksumService() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        worker_.join();
    }
    FileChecksumService(const FileChecksumService&) = delete;
    FileChecksumService& operator=(const FileChecksumService&) = delete;

    // What is known about one file. Large files take minutes, so they are read
    // in the background, one after the other.
    struct State {
        std::string state;  // done, working, waiting, missing, failed or none
        FileChecksum checksum;  // Its name and size, and the sums once done
        std::int64_t read{0};   // Bytes so far, while working
    };

    State state(const std::string& transfer_id, const fs::path& path, const std::string& name) {
        State result{"none", {}, 0};
        result.checksum.name = name;
        std::error_code error;
        if (!fs::is_regular_file(fs::symlink_status(path, error))) { result.state = "missing"; return result; }
        result.checksum.size = static_cast<std::int64_t>(fs::file_size(path, error));
        if (error) { result.state = "missing"; return result; }
        const Key key{transfer_id, name};
        std::lock_guard lock(mutex_);
        if (current_ == key) { result.state = "working"; result.read = read_; }
        else if (waiting(key)) result.state = "waiting";
        else if (auto cached = cache_.get(transfer_id, name, result.checksum.size)) { result.state = "done"; result.checksum = *cached; }
        else if (failed_.contains(key)) result.state = "failed";
        return result;
    }

    // Calculate the sums of a file later, unless they are known.
    void request(const std::string& transfer_id, const fs::path& path, const std::string& name) {
        const auto known = state(transfer_id, path, name).state;
        if (known != "none" && known != "failed") return;
        std::lock_guard lock(mutex_);
        const Key key{transfer_id, name};
        if (current_ == key || waiting(key)) return;
        failed_.erase(key);
        queue_.push_back({key, path});
        wake_.notify_one();
    }

    static FileChecksum hash_file(const fs::path& path, const std::string& name,
                                  std::atomic<std::int64_t>* progress = nullptr,
                                  const std::atomic<bool>* stop = nullptr) {
        if (!fs::is_regular_file(path) || fs::is_symlink(path))
            throw std::runtime_error("File unavailable");
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("Cannot open file");
        std::array<const EVP_MD*, 3> algorithms{EVP_md5(), EVP_sha1(), EVP_sha256()};
        using Context = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
        std::array<Context, 3> contexts{
            Context(EVP_MD_CTX_new(), EVP_MD_CTX_free),
            Context(EVP_MD_CTX_new(), EVP_MD_CTX_free),
            Context(EVP_MD_CTX_new(), EVP_MD_CTX_free)};
        for (unsigned i = 0; i < 3; ++i)
            if (!contexts[i] || EVP_DigestInit_ex(contexts[i].get(), algorithms[i], nullptr) != 1)
                throw std::runtime_error("Digest initialization failed");
        std::vector<char> buffer(1024 * 1024);
        std::int64_t count = 0;
        while (input.read(buffer.data(), buffer.size()) || input.gcount()) {
            if (stop && *stop) throw std::runtime_error("Stopped");
            const auto size = static_cast<std::size_t>(input.gcount());
            count += static_cast<std::int64_t>(size);
            for (auto& context : contexts)
                if (EVP_DigestUpdate(context.get(), buffer.data(), size) != 1)
                    throw std::runtime_error("Digest update failed");
            if (progress) *progress = count;
        }
        if (input.bad()) throw std::runtime_error("File read failed");
        std::array<std::string, 3> digests;
        constexpr char hex[] = "0123456789abcdef";
        for (unsigned i = 0; i < 3; ++i) {
            unsigned char result[EVP_MAX_MD_SIZE];
            unsigned length = 0;
            if (EVP_DigestFinal_ex(contexts[i].get(), result, &length) != 1)
                throw std::runtime_error("Digest finalization failed");
            for (unsigned j = 0; j < length; ++j) {
                digests[i] += hex[result[j] >> 4];
                digests[i] += hex[result[j] & 15];
            }
        }
        return {name, digests[0], digests[1], digests[2], count};
    }

    // At once, however long it takes
    FileChecksum get(const std::string& transfer_id, const fs::path& path,
                     const std::string& name) {
        if (!fs::is_regular_file(path) || fs::is_symlink(path))
            throw std::runtime_error("File unavailable");
        const auto size = static_cast<std::int64_t>(fs::file_size(path));
        if (auto cached = cache_.get(transfer_id, name, size)) return *cached;
        auto checksum = hash_file(path, name);
        cache_.put(transfer_id, checksum);
        return checksum;
    }
private:
    using Key = std::pair<std::string, std::string>;  // Transfer, and name of the file
    struct Job { Key key; fs::path path; };

    bool waiting(const Key& key) const {
        for (const auto& job : queue_) if (job.key == key) return true;
        return false;
    }

    void work() {
        std::unique_lock lock(mutex_);
        while (true) {
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) return;
            const auto job = std::move(queue_.front());
            queue_.pop_front();
            current_ = job.key;
            read_ = 0;
            lock.unlock();
            bool done = false;
            try {
                cache_.put(job.key.first, hash_file(job.path, job.key.second, &read_, &stopping_));
                done = true;
            } catch (const std::exception&) {}
            lock.lock();
            current_.reset();
            if (!done) failed_.insert(job.key);
        }
    }

    tf::infrastructure::persistence::SqliteFileChecksumRepository& cache_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Job> queue_;
    std::optional<Key> current_;
    std::set<Key> failed_;
    std::atomic<std::int64_t> read_{0};
    std::atomic<bool> stopping_{false};
    std::thread worker_;  // Last, so that it starts when all others exist
};
} // namespace tf::application
