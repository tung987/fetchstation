#pragma once

#include "../../application/event_bus.hpp"
#include "../http_client.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace tf::infrastructure::engines
{

// Implements an engine whose transfers each run on their own thread. A derived
// engine supplies run(); pausing stops the thread and keeps partial files, and
// resuming runs it again. Events and status changes happen only in poll() and
// the control methods, so they always come from the scheduler's thread of
// control. Derived destructors must call stop_all().
template <typename Interface>
class WorkerEngine : public Interface
{
public:
    void start(const tf::domain::Transfer& transfer) override
    {
        if (const auto it = jobs_.find(transfer.id);
            it != jobs_.end() && (it->second->status == Status::Running || it->second->status == Status::Paused)) return;
        auto job = std::make_unique<Job>();
        job->transfer = transfer;
        if (const auto it = limits_.find(transfer.id); it != limits_.end())
            job->control.rate_limit = it->second;
        auto& stored = *(jobs_[transfer.id] = std::move(job));
        launch(stored);
        publish(transfer.id, Event::Started);
    }

    void pause(const std::string& id) override
    {
        auto* job = find(id);
        if (!job || job->status != Status::Running) return;
        halt(*job);
        // It may have ended just before being asked to stop; poll() reports that.
        if (job->outcome != Outcome::Pending) return;
        job->status = Status::Paused;
        job->rate = 0;
        publish(id, Event::Paused);
    }

    void resume(const std::string& id) override
    {
        auto* job = find(id);
        if (!job || job->status != Status::Paused) return;
        launch(*job);
        publish(id, Event::Resumed);
    }

    void cancel(const std::string& id) override
    {
        auto* job = find(id);
        if (!job) return;
        halt(*job);
        remove_partial_files(job->transfer);
        job->status = Status::Failed;
        job->rate = 0;
        publish(id, Event::Removed);
    }

    void forget(const tf::domain::Transfer& transfer) override
    {
        if (auto* job = find(transfer.id)) halt(*job);
        jobs_.erase(transfer.id);
        limits_.erase(transfer.id);
        remove_partial_files(transfer);
    }

    std::optional<tf::domain::TransferStatus> status(const std::string& id) override
    {
        const auto* job = find(id);
        return job ? std::optional(job->status) : std::nullopt;
    }

    std::optional<tf::domain::TransferStats> stats(const std::string& id) override
    {
        auto* job = find(id);
        if (!job) return std::nullopt;
        tf::domain::TransferStats result;
        result.total_bytes = job->control.total;
        result.downloaded_bytes = job->control.downloaded;
        if (result.total_bytes > 0)
            result.progress = std::min(1.0, static_cast<double>(result.downloaded_bytes) / result.total_bytes);
        result.download_rate = job->rate;
        result.num_peers = job->peers;
        if (job->rate > 0 && result.total_bytes > 0)
            result.eta_seconds = (result.total_bytes - result.downloaded_bytes) / job->rate;
        std::lock_guard lock(job->mutex);
        result.state = job->status == Status::Paused ? "paused" : job->status == Status::Completed ? "completed"
                     : job->status == Status::Failed ? "failed" : job->state;
        return result;
    }

    std::string error(const std::string& id) override
    {
        auto* job = find(id);
        if (!job) return {};
        std::lock_guard lock(job->mutex);
        return job->error;
    }

    std::optional<std::string> output_path(const std::string& id) override
    {
        auto* job = find(id);
        if (!job) return std::nullopt;
        std::lock_guard lock(job->mutex);
        return job->output.empty() ? std::nullopt : std::optional(job->output);
    }

    void set_limits(const std::string& id, const tf::domain::TransferLimits& limits) override
    {
        limits_[id] = limits.max_download_rate;
        if (auto* job = find(id)) job->control.rate_limit = limits.max_download_rate;
    }

    void poll() override
    {
        const auto now = std::chrono::steady_clock::now();
        for (auto& [id, job] : jobs_)
        {
            if (job->status != Status::Running) continue;
            if (job->outcome != Outcome::Pending)
            {
                if (job->thread.joinable()) job->thread.join();
                const bool succeeded = job->outcome == Outcome::Succeeded;
                job->status = succeeded ? Status::Completed : Status::Failed;
                job->rate = 0;
                if (!succeeded) remove_empty_partial_files(job->transfer);
                publish(id, succeeded ? Event::Completed : Event::Failed);
                continue;
            }
            const std::int64_t bytes = job->control.downloaded;
            const std::chrono::duration<double> elapsed = now - job->measured_at;
            if (elapsed.count() < 0.5) continue;
            // Smoothed so that the display does not jump with every poll.
            const double current = std::max<std::int64_t>(0, bytes - job->measured_bytes) / elapsed.count();
            job->rate = job->rate > 0 ? job->rate * 0.6 + current * 0.4 : current;
            if (bytes != job->measured_bytes) publish(id, Event::ProgressUpdated);
            job->measured_bytes = bytes;
            job->measured_at = now;
        }
    }

protected:
    using Status = tf::domain::TransferStatus;
    using Event = tf::domain::TransferEventType;
    enum class Outcome { Pending, Succeeded, Failed };

    struct Job
    {
        tf::domain::Transfer transfer;
        DownloadControl control;
        std::atomic<Outcome> outcome{Outcome::Pending};
        std::atomic<int> peers{0};
        std::mutex mutex;  // Guards the strings below
        std::string state{"downloading"}, error, output;

        // Used only by the scheduler side
        std::thread thread;
        Status status{Status::Running};
        double rate{0};
        std::int64_t measured_bytes{0};
        std::chrono::steady_clock::time_point measured_at{};

        void set_state(std::string text) { std::lock_guard lock(mutex); state = std::move(text); }
    };

    explicit WorkerEngine(tf::application::EventBus& event_bus) : event_bus_(event_bus) {}
    ~WorkerEngine() override = default;

    // Perform the transfer and call finish() with the result. Runs on the
    // job's thread. Throw to fail; the message is shown to the user.
    virtual void run(Job& job) = 0;

    void stop_all()
    {
        for (auto& [id, job] : jobs_) job->control.stop = true;
        for (auto& [id, job] : jobs_) if (job->thread.joinable()) job->thread.join();
    }

    static std::filesystem::path partial_path(const tf::domain::Transfer& transfer, const std::string& suffix = "part")
    {
        return directory_of(transfer) / (partial_prefix(transfer) + suffix);
    }

    // A destination names a directory unless its last component has an
    // extension and is not an existing directory.
    static bool names_a_file(const std::string& destination)
    {
        const std::filesystem::path path(destination);
        std::error_code ignored;
        return path.has_filename() && path.has_extension() && !std::filesystem::is_directory(path, ignored);
    }

    static std::filesystem::path directory_of(const tf::domain::Transfer& transfer)
    {
        const std::filesystem::path path(transfer.destination);
        return names_a_file(transfer.destination) ? path.parent_path() : path;
    }

    static void create_directory_for(const tf::domain::Transfer& transfer)
    {
        std::error_code error;
        std::filesystem::create_directories(directory_of(transfer), error);
        if (error) throw std::runtime_error("Cannot create " + directory_of(transfer).string() + ": " + error.message());
    }

    // Move a finished file into place without replacing anyone else's file.
    static void finish(Job& job, const std::filesystem::path& part, const std::string& name)
    {
        namespace fs = std::filesystem;
        const auto target = names_a_file(job.transfer.destination)
            ? fs::path(job.transfer.destination) : directory_of(job.transfer) / safe_filename(name);
        // Restarting a transfer replaces the file it produced last time.
        std::error_code ignored;
        if (!job.transfer.output_path.empty() && fs::path(job.transfer.output_path) == target &&
            fs::is_regular_file(fs::symlink_status(target, ignored)))
            fs::remove(target, ignored);
        for (int number = 0; number < 10000; ++number)
        {
            const auto candidate = number == 0 ? target
                : target.parent_path() / (target.stem().string() + " (" + std::to_string(number) + ")" + target.extension().string());
            if (::link(part.c_str(), candidate.c_str()) == 0) ::unlink(part.c_str());
            else if (errno == EEXIST) continue;
            else
            {
                // Some filesystems have no hard links.
                if (fs::exists(fs::symlink_status(candidate, ignored))) continue;
                std::error_code error;
                fs::rename(part, candidate, error);
                if (error) throw std::runtime_error("Cannot save " + candidate.string() + ": " + error.message());
            }
            std::lock_guard lock(job.mutex);
            job.output = candidate.string();
            return;
        }
        throw std::runtime_error("Too many files named " + target.filename().string());
    }

    Job* find(const std::string& id)
    {
        const auto it = jobs_.find(id);
        return it == jobs_.end() ? nullptr : it->second.get();
    }

private:
    static std::string partial_prefix(const tf::domain::Transfer& transfer) { return ".tf-" + transfer.id + "."; }

    static std::vector<std::filesystem::path> partial_files(const tf::domain::Transfer& transfer)
    {
        std::vector<std::filesystem::path> partial;
        if (transfer.id.empty()) return partial;
        std::error_code error;
        for (std::filesystem::directory_iterator it(directory_of(transfer), error), end; !error && it != end; it.increment(error))
            if (it->path().filename().string().starts_with(partial_prefix(transfer))) partial.push_back(it->path());
        return partial;
    }

    static void remove_partial_files(const tf::domain::Transfer& transfer)
    {
        std::error_code error;
        for (const auto& path : partial_files(transfer)) std::filesystem::remove_all(path, error);
    }

    // A failed transfer keeps its data so that a retry can continue, but
    // there is nothing to continue from when no data ever arrived.
    static void remove_empty_partial_files(const tf::domain::Transfer& transfer)
    {
        for (const auto& path : partial_files(transfer))
        {
            const auto extension = path.extension();
            if (extension == ".meta" || extension == ".parts") continue;  // Notes about the data
            std::error_code error;
            if (std::filesystem::is_directory(path, error)) return;
            if (std::filesystem::file_size(path, error) > 0 || error) return;
        }
        remove_partial_files(transfer);
    }

    void launch(Job& job)
    {
        job.control.stop = false;
        job.outcome = Outcome::Pending;
        job.status = Status::Running;
        job.measured_bytes = job.control.downloaded;
        job.measured_at = std::chrono::steady_clock::now();
        job.thread = std::thread([this, &job] {
            try
            {
                create_directory_for(job.transfer);
                run(job);
                job.outcome = Outcome::Succeeded;
            }
            catch (const DownloadStopped&) { /* Paused, cancelled or shutting down */ }
            catch (const std::exception& error)
            {
                {
                    std::lock_guard lock(job.mutex);
                    job.error = error.what();
                }
                job.outcome = Outcome::Failed;
            }
        });
    }

    static void halt(Job& job)
    {
        job.control.stop = true;
        if (job.thread.joinable()) job.thread.join();
    }

    void publish(const std::string& id, Event type)
    {
        event_bus_.publish({id, type, std::chrono::system_clock::now()});
    }

    tf::application::EventBus& event_bus_;
    std::map<std::string, std::unique_ptr<Job>> jobs_;
    std::map<std::string, std::int64_t> limits_;
};

} // namespace tf::infrastructure::engines
