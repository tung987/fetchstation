#pragma once

#include "file_mover.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <fcntl.h>
#include <filesystem>
#include <functional>
#include <linux/fs.h>
#include <memory>
#include <mutex>
#include <string>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <vector>

namespace tf::application
{

// Copies files and folders in the background, one job after another. A copy gets its
// name once it is complete, and never replaces anything.
class FileCopier
{
public:
    enum class State { Waiting, Copying, Done, Cancelled };

    struct Job
    {
        std::uint64_t id{0};
        std::string name;    // Of the first item
        std::string folder;  // Where the copies go
        std::size_t items{0}, copied{0};
        std::int64_t total{0}, done{0};
        double rate{0};  // Bytes per second
        State state{State::Waiting};
        std::vector<std::string> problems;
    };

    // `refuse` tells why an item cannot be copied, or nothing.
    explicit FileCopier(std::filesystem::path root, std::function<std::string(const std::filesystem::path&)> refuse = {})
        : work_(std::filesystem::absolute(std::move(root)) / ".tf-copies"), refuse_(std::move(refuse)), thread_([this] { run(); }) {}

    ~FileCopier()
    {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }

    FileCopier(const FileCopier&) = delete;
    FileCopier& operator=(const FileCopier&) = delete;

    std::uint64_t add(std::vector<std::filesystem::path> sources, const std::filesystem::path& folder)
    {
        std::lock_guard lock(mutex_);
        auto entry = std::make_shared<Entry>();
        entry->job.id = ++last_id_;
        entry->job.name = sources.empty() ? "" : sources.front().filename().string();
        entry->job.folder = folder.string();
        entry->job.items = sources.size();
        entry->sources = std::move(sources);
        entries_.push_back(entry);
        // Results that nobody dismissed do not pile up.
        for (auto it = entries_.begin(); entries_.size() > 50 && it != entries_.end();)
            it = ended((*it)->job.state) ? entries_.erase(it) : it + 1;
        wake_.notify_all();
        return entry->job.id;
    }

    std::vector<Job> list() const
    {
        std::lock_guard lock(mutex_);
        std::vector<Job> result;
        for (const auto& entry : entries_)
        {
            auto job = entry->job;
            job.done = entry->done;
            if (job.state == State::Copying)
            {
                const std::chrono::duration<double> passed = std::chrono::steady_clock::now() - entry->started;
                if (passed.count() > 0.5) job.rate = static_cast<double>(job.done) / passed.count();
            }
            result.push_back(std::move(job));
        }
        return result;
    }

    // Stops a job, or forgets one that has ended. What it already copied stays.
    bool cancel(std::uint64_t id)
    {
        std::lock_guard lock(mutex_);
        const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const auto& entry) { return entry->job.id == id; });
        if (it == entries_.end()) return false;
        if (ended((*it)->job.state)) entries_.erase(it);
        else if ((*it)->job.state == State::Waiting) (*it)->job.state = State::Cancelled;
        else (*it)->cancelled = true;
        return true;
    }

    // "Film (2).mkv" for "Film.mkv"
    static std::string numbered(const std::string& name, int number, bool folder)
    {
        const auto dot = folder ? std::string::npos : name.rfind('.');
        const auto ending = dot == std::string::npos || dot == 0 ? name.size() : dot;
        return name.substr(0, ending) + " (" + std::to_string(number) + ")" + name.substr(ending);
    }

private:
    struct Entry
    {
        Job job;
        std::vector<std::filesystem::path> sources;
        std::atomic<std::int64_t> done{0};
        std::atomic<bool> cancelled{false};
        std::chrono::steady_clock::time_point started;
    };
    struct Stopped {};
    struct Problem { std::string text; };

    static bool ended(State state) { return state == State::Done || state == State::Cancelled; }

    static void check(const std::error_code& error)
    {
        if (error == std::errc::no_space_on_device || error == std::errc::file_too_large) throw Problem{"There is not enough space on the disk."};
        if (error) throw Problem{FileMover::explain(error)};
    }
    static void check_errno() { check({errno, std::generic_category()}); }

    void run()
    {
        std::error_code ignored;
        std::filesystem::remove_all(work_, ignored);  // What a server that was stopped left behind
        std::unique_lock lock(mutex_);
        while (true)
        {
            std::shared_ptr<Entry> entry;
            wake_.wait(lock, [&] {
                for (const auto& other : entries_)
                    if (!entry && other->job.state == State::Waiting) entry = other;
                return stop_ || entry;
            });
            if (stop_) return;
            entry->job.state = State::Copying;
            entry->started = std::chrono::steady_clock::now();
            lock.unlock();
            work(*entry);
            std::filesystem::remove(work_, ignored);
            lock.lock();
            entry->job.state = entry->cancelled ? State::Cancelled : State::Done;
        }
    }

    void work(Entry& entry)
    {
        std::vector<std::int64_t> sizes;
        std::int64_t total = 0;
        for (const auto& source : entry.sources) total += sizes.emplace_back(size_of(source));
        {
            std::lock_guard lock(mutex_);
            entry.job.total = total;
        }
        std::int64_t before = 0;
        for (std::size_t i = 0; i < entry.sources.size(); before += sizes[i++])
        {
            const auto& source = entry.sources[i];
            const auto partial = work_ / std::to_string(entry.job.id);
            try
            {
                copy_item(entry, source, partial, before + sizes[i]);
                std::lock_guard lock(mutex_);
                ++entry.job.copied;
            }
            catch (const Stopped&)
            {
                std::error_code ignored;
                std::filesystem::remove_all(partial, ignored);
                entry.cancelled = true;
                return;
            }
            catch (const Problem& problem) { fail(entry, source, partial, problem.text); }
            catch (const std::filesystem::filesystem_error& error) { fail(entry, source, partial, FileMover::explain(error.code())); }
            catch (const std::exception& error) { fail(entry, source, partial, error.what()); }
            entry.done = before + sizes[i];
        }
    }

    void fail(Entry& entry, const std::filesystem::path& source, const std::filesystem::path& partial, const std::string& text)
    {
        std::error_code ignored;
        std::filesystem::remove_all(partial, ignored);
        std::lock_guard lock(mutex_);
        entry.job.problems.push_back(entry.sources.size() > 1 ? source.filename().string() + ": " + text : text);
    }

    static std::int64_t size_of(const std::filesystem::path& source)
    {
        std::error_code error;
        if (!std::filesystem::is_directory(source, error))
        {
            const auto size = std::filesystem::file_size(source, error);
            return error ? 0 : static_cast<std::int64_t>(size);
        }
        std::int64_t total = 0;
        for (std::filesystem::recursive_directory_iterator it(source, std::filesystem::directory_options::skip_permission_denied, error), end;
             !error && it != end; it.increment(error))
        {
            std::error_code unreadable;
            if (it->is_symlink(unreadable) || !it->is_regular_file(unreadable) || partial_file(it->path())) continue;
            const auto size = it->file_size(unreadable);
            if (!unreadable) total += static_cast<std::int64_t>(size);
        }
        return total;
    }

    static bool partial_file(const std::filesystem::path& path) { return path.filename().string().starts_with(".tf-"); }

    // `end` is what `done` will be after this item.
    void copy_item(Entry& entry, const std::filesystem::path& source, const std::filesystem::path& partial, std::int64_t end)
    {
        const std::filesystem::path folder = entry.job.folder;
        const bool directory = std::filesystem::is_directory(source);
        auto target = folder / source.filename();
        const bool beside = target == source;  // A second one in the same folder gets a number
        if (directory && !beside && FileMover::within(target, source)) throw Problem{"A folder cannot be copied into itself."};
        if (!beside && std::filesystem::exists(std::filesystem::symlink_status(target))) throw Problem{"There is already something with that name."};
        if (refuse_)
            if (const auto reason = refuse_(source); !reason.empty()) throw Problem{reason};
        std::filesystem::create_directories(work_);
        if (directory) copy_folder(entry, source, partial, end);
        else copy_file(entry, source, partial, end);

        for (int number = 2;; ++number)
        {
            if (beside) target = folder / numbered(source.filename().string(), number, directory);
            const auto error = FileMover::rename(partial, target);
            if (!error) return;
            if (!beside || error != std::errc::file_exists || number > 9999) check(error);
        }
    }

    void copy_folder(Entry& entry, const std::filesystem::path& source, const std::filesystem::path& target, std::int64_t end)
    {
        std::filesystem::create_directory(target);
        for (const auto& item : std::filesystem::directory_iterator(source))
        {
            if (partial_file(item.path())) continue;
            const auto to = target / item.path().filename();
            if (item.is_symlink()) std::filesystem::create_symlink(std::filesystem::read_symlink(item.path()), to);
            else if (item.is_directory()) copy_folder(entry, item.path(), to, end);
            else if (item.is_regular_file()) copy_file(entry, item.path(), to, end);
        }
        keep_time(source, target);
    }

    void copy_file(Entry& entry, const std::filesystem::path& source, const std::filesystem::path& target, std::int64_t end)
    {
        if (entry.cancelled || stop_) throw Stopped{};
        const File from(::open(source.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
        struct stat info{};
        if (::fstat(from.id, &info) != 0) check_errno();
        const File to(::open(target.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666));
        // File systems such as Btrfs can share the content: at once, and without using more space.
        if (info.st_size > 0 && ::ioctl(to.id, FICLONE, from.id) == 0) entry.done += info.st_size;
        else copy_content(entry, from.id, to.id, target, end);
        keep_time(source, target);
    }

    void copy_content(Entry& entry, int from, int to, const std::filesystem::path& target, std::int64_t end)
    {
        std::error_code unknown;
        const auto space = std::filesystem::space(target.parent_path(), unknown);
        struct stat info{};
        if (::fstat(from, &info) != 0) check_errno();
        if (!unknown && info.st_size > 0 && space.available < static_cast<std::uintmax_t>(std::max<std::int64_t>(end - entry.done, info.st_size)))
            throw Problem{"There is not enough space on the disk."};

        constexpr std::size_t kPart = 8 * 1024 * 1024;
        bool direct = true;  // The system copies by itself where it can
        std::vector<char> buffer;
        while (true)
        {
            if (entry.cancelled || stop_) throw Stopped{};
            ssize_t count = direct ? ::copy_file_range(from, nullptr, to, nullptr, kPart, 0) : 0;
            // Some file systems say that there is nothing instead of refusing.
            if (direct && count <= 0)
            {
                if (count < 0 && errno == EINTR) continue;
                if (count < 0 && errno != EXDEV && errno != EINVAL && errno != ENOSYS && errno != EOPNOTSUPP && errno != EPERM) check_errno();
                direct = false;
                buffer.resize(1024 * 1024);
            }
            if (!direct)
            {
                count = ::read(from, buffer.data(), buffer.size());
                if (count < 0) { if (errno == EINTR) continue; check_errno(); }
                if (count == 0) return;
                for (ssize_t written = 0; written < count;)
                {
                    const auto part = ::write(to, buffer.data() + written, static_cast<std::size_t>(count - written));
                    if (part < 0) { if (errno == EINTR) continue; check_errno(); }
                    else written += part;
                }
            }
            entry.done += count;
        }
    }

    static void keep_time(const std::filesystem::path& source, const std::filesystem::path& target)
    {
        std::error_code ignored;
        const auto time = std::filesystem::last_write_time(source, ignored);
        if (!ignored) std::filesystem::last_write_time(target, time, ignored);
    }

    struct File
    {
        explicit File(int file) : id(file) { if (id < 0) check_errno(); }
        ~File() { ::close(id); }
        File(const File&) = delete;
        File& operator=(const File&) = delete;
        const int id;
    };

    const std::filesystem::path work_;
    const std::function<std::string(const std::filesystem::path&)> refuse_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::shared_ptr<Entry>> entries_;
    std::uint64_t last_id_{0};
    std::atomic<bool> stop_{false};
    std::thread thread_;  // Last, as it uses the others
};

} // namespace tf::application
