#pragma once

#include "activity_logger.hpp"
#include "bittorrent_engine.hpp"
#include "ed2k_engine.hpp"
#include "event_bus.hpp"
#include "fetcher_engine.hpp"
#include "file_mover.hpp"
#include "queue_manager.hpp"
#include "speed_schedule.hpp"
#include "stats_repository.hpp"
#include "transfer_logger.hpp"
#include "transfer_manager.hpp"
#include "transfer_settings_repository.hpp"
#include "transfer_source.hpp"
#include "usenet_engine.hpp"
#include "youtube_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace tf::application
{

// Server-wide rules for running transfers, taken from the admin settings.
struct TransferPolicy
{
    bool queue_enabled{true};  // When false, transfers start without waiting for a slot
    int max_concurrent{0};     // Zero is unlimited
    tf::domain::TransferLimits default_limits;
    std::string completion_action{"none"};
    std::int64_t min_free_bytes{0};  // Downloads wait below this much free space; zero is off
    SpeedSchedule schedule;
};

enum class TransferNotice { Completed, Failed, Waiting };

// Runs queued transfers on the engine for their source and tracks them until
// they finish. Every public method is safe to call from any thread; engines
// are only ever used while holding the scheduler's lock.
class TransferScheduler
{
public:
    TransferScheduler(
        QueueManager& queue_manager,
        TransferManager& transfer_manager,
        EventBus& event_bus,
        BitTorrentEngine* bittorrent_engine,
        FetcherEngine* fetcher_engine,
        YouTubeEngine* youtube_engine,
        Ed2kEngine* ed2k_engine,
        UsenetEngine* usenet_engine = nullptr)
        : queue_manager_(queue_manager),
          transfer_manager_(transfer_manager),
          event_bus_(event_bus),
          bittorrent_engine_(bittorrent_engine),
          fetcher_engine_(fetcher_engine),
          youtube_engine_(youtube_engine),
          ed2k_engine_(ed2k_engine),
          usenet_engine_(usenet_engine)
    {
    }

    // Free bytes on the disk that holds a path, or nullopt if unknown.
    using FreeSpace = std::function<std::optional<std::uint64_t>(const std::filesystem::path&)>;
    static std::optional<std::uint64_t> disk_free_space(const std::filesystem::path& path)
    {
        // The folder of a new transfer may not exist yet.
        std::error_code error;
        for (auto folder = std::filesystem::absolute(path, error); !error; folder = folder.parent_path())
        {
            if (std::filesystem::exists(folder, error) && !error)
            {
                const auto space = std::filesystem::space(folder, error);
                return error ? std::nullopt : std::optional<std::uint64_t>(space.available);
            }
            if (folder == folder.parent_path()) break;
        }
        return std::nullopt;
    }

    void configure_free_space(FreeSpace probe) { free_space_ = std::move(probe); }

    // How many bytes a user may store, or zero for no limit, and how many the
    // user's finished downloads take.
    using UserBytes = std::function<std::int64_t(const std::string& user_id)>;
    void configure_storage(UserBytes limit, UserBytes stored)
    {
        std::lock_guard lock(mutex_);
        storage_limit_ = std::move(limit);
        storage_used_ = std::move(stored);
    }

    // Called with the lock held, so it must return quickly. `path` is what a
    // completed transfer wrote. Not called for each of many waiting transfers.
    using NoticeHandler = std::function<void(TransferNotice, const tf::domain::Transfer&, const std::string& path)>;
    void configure_notices(NoticeHandler handler) { on_notice_ = std::move(handler); }

    void configure_clock(std::function<std::tm()> clock) { clock_ = std::move(clock); }

    // The file or folder a transfer wrote, as far as it is known.
    std::string stored_path(const tf::domain::Transfer& transfer)
    {
        std::lock_guard lock(mutex_);
        if (engine_for(transfer.source) != bittorrent_engine_ || !bittorrent_engine_ || !transfer.output_path.empty())
            return transfer.output_path;  // A torrent has one if its files were renamed
        const auto files = bittorrent_engine_->files(transfer.id);
        if (files.empty()) return {};
        return (std::filesystem::path(transfer.destination) / *std::filesystem::path(files.front().name).begin()).string();
    }

    struct StoredFile
    {
        std::string name;  // As the file list of the transfer shows it
        std::filesystem::path path;
    };

    // The files that a user's completed transfers, or one of them, left on
    // disk. Only what a transfer surely wrote counts: anyone can make a torrent
    // that lists the files of others, or free a name that others use later.
    std::vector<StoredFile> stored_files(const std::string& user_id, const std::string& transfer_id = "")
    {
        namespace fs = std::filesystem;
        std::lock_guard lock(mutex_);
        const auto real = [](const fs::path& path) {
            std::error_code error;
            const auto result = fs::weakly_canonical(path, error);
            return error ? path.lexically_normal() : result.has_filename() ? result : result.parent_path();
        };
        const auto regular = [](const fs::path& path) {
            std::error_code error;
            return fs::is_regular_file(fs::symlink_status(path, error)) && !error;
        };
        const auto is_torrent = [&](const tf::domain::Transfer& transfer) {
            return bittorrent_engine_ && engine_for(transfer.source) == bittorrent_engine_;
        };
        const auto all = transfer_manager_.list();
        std::vector<StoredFile> result, unverified;
        for (const auto& transfer : all)
        {
            if (transfer.owner_user_id != user_id || transfer.status != Status::Completed ||
                (!transfer_id.empty() && transfer.id != transfer_id)) continue;
            if (is_torrent(transfer))
            {
                for (const auto& file : bittorrent_engine_->files(transfer.id))
                {
                    if (file.priority == 0 || (file.size > 0 && file.progress < 1.0)) continue;
                    fs::path path = fs::path(transfer.destination) / file.name;
                    if (!transfer.output_path.empty())  // Renamed
                    {
                        const fs::path name(file.name);
                        path = transfer.output_path;
                        for (auto part = std::next(name.begin()); part != name.end(); ++part) path /= *part;
                    }
                    path = real(path);
                    std::error_code error;
                    if (regular(path) && fs::file_size(path, error) == static_cast<std::uintmax_t>(file.size) && !error)
                        result.push_back({file.name, path});
                }
                continue;
            }
            if (transfer.output_path.empty()) continue;
            const auto output = real(transfer.output_path);
            if (regular(output)) unverified.push_back({output.filename().string(), output});
            // The Usenet engine always makes a new folder, so all of it is this transfer's.
            else if (usenet_engine_ && engine_for(transfer.source) == usenet_engine_ && output != real(transfer.destination))
            {
                std::error_code error;
                for (fs::recursive_directory_iterator it(output, fs::directory_options::skip_permission_denied, error), end;
                     !error && it != end; it.increment(error))
                    if (regular(it->path())) unverified.push_back({it->path().lexically_relative(output.parent_path()).string(), it->path()});
            }
        }
        if (unverified.empty()) return result;
        std::vector<fs::path> others;
        for (const auto& transfer : all)
        {
            if (transfer.owner_user_id == user_id) continue;
            const auto stored = is_torrent(transfer) ? stored_path(transfer) : output_of(transfer);
            if (!stored.empty()) others.push_back(real(stored));
        }
        for (auto& file : unverified)
            if (std::none_of(others.begin(), others.end(), [&](const auto& other) { return FileMover::within(file.path, other); }))
                result.push_back(std::move(file));
        return result;
    }

    void configure_moves(std::function<void(const std::string& source, const std::string& target)> handler) { on_move_ = std::move(handler); }

    // Move or rename a file or folder that no transfer is using, and let finished
    // transfers know where their files are now. Answers why it did not work, if so.
    std::string move_files(const std::filesystem::path& source, const std::filesystem::path& target)
    {
        std::lock_guard lock(mutex_);
        const auto within = FileMover::within;
        const auto clean = [](const std::string& text) {
            std::error_code error;
            const auto path = text.empty() ? std::filesystem::path() : std::filesystem::weakly_canonical(text, error);
            return error ? std::filesystem::path(text).lexically_normal() : path.has_filename() ? path : path.parent_path();
        };
        const auto moved = [&](const std::filesystem::path& path) {
            return (path == source ? target : target / path.lexically_relative(source)).string();
        };
        std::vector<tf::domain::Transfer> changed;
        std::vector<std::string> torrents;
        for (auto transfer : transfer_manager_.list())
        {
            const bool torrent = bittorrent_engine_ && engine_for(transfer.source) == bittorrent_engine_;
            const bool shared = is_seeding(transfer.id);
            const auto files = clean(torrent ? stored_path(transfer) : output_of(transfer));
            const auto destination = clean(transfer.destination);
            if (shared || active_transfers_.contains(transfer.id) ||
                (transfer.status != Status::Completed && transfer.status != Status::Failed))
            {
                const bool used = !files.empty() && (within(files, source) || within(source, files));
                if (used && shared) return "“" + files.filename().string() + "” is still seeding. Stop seeding it first, on the Transfers page.";
                if (used) return "“" + files.filename().string() + "” is still downloading. Wait until it is complete.";
                if (!shared && !destination.empty() && within(destination, source))
                    return "A transfer that is not complete saves its files in this folder.";
                continue;
            }
            const bool own = !files.empty() && files == source;
            if (!own && !(!files.empty() && within(files, source)) && !(!destination.empty() && within(destination, source))) continue;
            if (torrent) torrents.push_back(transfer.id);
            if (!transfer.output_path.empty() && within(files, source)) transfer.output_path = moved(files);
            if (!destination.empty() && within(destination, source)) transfer.destination = moved(destination);
            else if (own)
            {
                transfer.destination = target.parent_path().string();
                // Its files are found by their own name, unless that was changed.
                if (torrent) transfer.output_path = target.filename() == first_name(transfer.id) ? "" : target.string();
            }
            changed.push_back(std::move(transfer));
        }
        if (const auto error = FileMover::rename(source, target)) return FileMover::explain(error);
        for (const auto& id : torrents) bittorrent_engine_->release(id);
        for (const auto& transfer : changed) transfer_manager_.save_transfer(transfer);
        if (on_move_) on_move_(source.string(), target.string());
        return {};
    }

    // Why a file or folder is not complete yet, or nothing. One that is seeding is.
    std::string incomplete(const std::filesystem::path& path)
    {
        std::lock_guard lock(mutex_);
        for (const auto& transfer : transfer_manager_.list())
        {
            if (is_seeding(transfer.id) || (!active_transfers_.contains(transfer.id) &&
                (transfer.status == Status::Completed || transfer.status == Status::Failed))) continue;
            const bool torrent = bittorrent_engine_ && engine_for(transfer.source) == bittorrent_engine_;
            const auto stored = torrent ? stored_path(transfer) : output_of(transfer);
            if (stored.empty()) continue;
            std::error_code error;
            auto files = std::filesystem::weakly_canonical(stored, error);
            if (error) files = std::filesystem::path(stored).lexically_normal();
            if (FileMover::within(files, path) || FileMover::within(path, files))
                return "“" + files.filename().string() + "” is still downloading. Wait until it is complete.";
        }
        return {};
    }

    // The unfinished or still seeding transfer of the same torrent, which cannot be loaded twice.
    std::optional<tf::domain::Transfer> same_torrent(const std::string& source)
    {
        std::lock_guard lock(mutex_);
        if (!bittorrent_engine_ || engine_for(source) != bittorrent_engine_) return std::nullopt;
        tf::domain::Transfer wanted;
        wanted.source = source;
        const auto id = bittorrent_engine_->torrent_id(wanted);
        if (id.empty()) return std::nullopt;
        for (const auto& transfer : transfer_manager_.list())
        {
            const bool ended = transfer.status == Status::Completed || transfer.status == Status::Failed;
            if ((!ended || active_transfers_.contains(transfer.id)) && engine_for(transfer.source) == bittorrent_engine_ &&
                bittorrent_engine_->torrent_id(transfer) == id)
                return transfer;
        }
        return std::nullopt;
    }

    bool seeding(const std::string& id)
    {
        std::lock_guard lock(mutex_);
        return is_seeding(id);
    }

    // Finished and unfinished downloads of a user, in bytes.
    std::int64_t storage_used(const std::string& user_id)
    {
        std::lock_guard lock(mutex_);
        std::int64_t used = storage_used_ ? storage_used_(user_id) : 0;
        for (const auto& [id, engine] : active_transfers_)
        {
            const auto transfer = transfer_manager_.find_by_id(id);
            if (!transfer || transfer->owner_user_id != user_id || transfer->status == Status::Completed) continue;
            if (const auto stats = engine->stats(id)) used += stats->downloaded_bytes;
        }
        return used;
    }

    // Whether a stored transfer waits for disk space or room, not for its user.
    static bool waits_for_space(const tf::domain::Transfer& transfer)
    {
        return transfer.status == Status::Paused &&
               (transfer.error_message.starts_with(kNoSpace) || transfer.error_message.starts_with(kNoStorage));
    }

    void configure_logger(TransferLogger& logger) { transfer_logger_ = &logger; }

    void configure_stats(StatsRepository& repository, int interval_seconds = 300,
                         int retention_days = 90)
    {
        std::lock_guard lock(mutex_);
        stats_repository_ = &repository;
        stats_interval_ = std::max(1, interval_seconds);
        stats_retention_days_ = std::max(1, retention_days);
    }

    void disable_stats()
    {
        std::lock_guard lock(mutex_);
        stats_repository_ = nullptr;
    }

    void configure_activity(ActivityLogger& logger, int retention_days = 90)
    {
        std::lock_guard lock(mutex_);
        activity_logger_ = &logger;
        activity_retention_days_ = std::max(1, retention_days);
    }

    void configure_settings(TransferSettingsRepository& repository) { settings_repository_ = &repository; }

    // May be called again at any time to apply changed settings.
    void configure_policy(const TransferPolicy& policy)
    {
        std::lock_guard lock(mutex_);
        policy_ = policy;
        for (const auto& [id, engine] : active_transfers_) engine->set_limits(id, limits_for(id));
    }

    TransferSettings get_settings(const std::string& id)
    {
        std::lock_guard lock(mutex_);
        return settings_for(id);
    }

    void save_settings(const std::string& id, const TransferSettings& settings)
    {
        std::lock_guard lock(mutex_);
        if (settings_repository_) settings_repository_->save(id, settings);
        if (const auto it = active_transfers_.find(id); it != active_transfers_.end())
            it->second->set_limits(id, limits_for(id));
    }

    // Continue what was in progress when the server last stopped. Call once,
    // before poll().
    void restore()
    {
        std::lock_guard lock(mutex_);
        auto transfers = transfer_manager_.list();
        // Those already running keep their place ahead of those still waiting.
        std::stable_partition(transfers.begin(), transfers.end(), [](const auto& transfer) {
            return transfer.status == Status::Running;
        });
        for (auto& transfer : transfers)
        {
            if (transfer.status == Status::Running || transfer.status == Status::Queued || waits_for_space(transfer))
            {
                if (waits_for_space(transfer)) transfer.error_message.clear();
                transfer.status = Status::Queued;
                transfer_manager_.save_transfer(transfer);
                queue_manager_.remove(transfer.id);
                queue_manager_.enqueue(transfer);
            }
            else if (transfer.status == Status::Completed && bittorrent_engine_ &&
                     bittorrent_engine_->should_resume_seeding(transfer.id))
            {
                bittorrent_engine_->set_limits(transfer.id, limits_for(transfer.id));
                bittorrent_engine_->start(transfer);
                active_transfers_[transfer.id] = bittorrent_engine_;
            }
        }
    }

    // Start the next queued transfer. Returns false if the queue is empty,
    // every slot is taken, or the transfer could not be started.
    bool dispatch_next()
    {
        std::lock_guard lock(mutex_);
        if (!has_free_slot()) return false;
        const auto queued = queue_manager_.dequeue();
        if (!queued) return false;
        // The queued copy may be out of date.
        const auto stored = transfer_manager_.find_by_id(queued->id);
        const auto transfer = stored.value_or(*queued);
        if (const auto reason = reason_to_wait(transfer); !reason.empty())
        {
            hold(transfer.id, reason);
            return false;
        }

        auto* engine = engine_for(transfer.source);
        if (!engine)
        {
            record_failure(transfer.id, "No engine available for transfer source: " +
                std::string(source_name(classify_source(transfer.source))) + " is disabled on this server");
            event_bus_.publish({transfer.id, tf::domain::TransferEventType::Failed, std::chrono::system_clock::now()});
            return false;
        }
        engine->set_limits(transfer.id, limits_for(transfer.id));
        active_transfers_[transfer.id] = engine;
        logged_milestones_.erase(transfer.id);
        transfer_manager_.update_status(transfer.id, Status::Running);
        engine->start(transfer);
        log_transfer(transfer.id, "transfer.started");
        return true;
    }

    // How many transfers run at once, or 0 for any number
    int slots() const
    {
        std::lock_guard lock(mutex_);
        return policy_.queue_enabled ? std::max(0, policy_.max_concurrent) : 0;
    }

    // Start queued transfers until the queue is empty or the slots are full.
    // Returns the number started.
    int dispatch_all()
    {
        std::lock_guard lock(mutex_);
        int count = 0;
        // A transfer that cannot start must not hold up the ones behind it.
        while (queue_manager_.size() > 0 && has_free_slot())
            if (dispatch_next()) ++count;
        return count;
    }

    bool pause(const std::string& id)
    {
        std::lock_guard lock(mutex_);
        if (unhold(id)) return true;  // Already stopped; now it stays that way
        const auto it = active_transfers_.find(id);
        if (it == active_transfers_.end())
        {
            const auto transfer = transfer_manager_.find_by_id(id);
            if (!transfer || transfer->status != Status::Queued) return false;
            queue_manager_.remove(id);
            transfer_manager_.update_status(id, Status::Paused);
            return true;
        }
        if (is_seeding(id)) return false;
        it->second->pause(id);
        // It may have finished at that moment; poll() then records the result.
        if (it->second->status(id) != Status::Paused) return false;
        transfer_manager_.update_status(id, Status::Paused);
        return true;
    }

    // Resume a paused transfer, or put one that is not running in the queue.
    bool resume(const std::string& id)
    {
        std::lock_guard lock(mutex_);
        if (is_held(id))
        {
            const auto held = transfer_manager_.find_by_id(id);
            if (held && !reason_to_wait(*held).empty()) return true;  // Continues by itself later
            unhold(id);
        }
        const auto it = active_transfers_.find(id);
        if (it != active_transfers_.end())
        {
            if (it->second->status(id) != Status::Paused) return false;
            it->second->resume(id);
            transfer_manager_.update_status(id, Status::Running);
            return true;
        }
        auto transfer = transfer_manager_.find_by_id(id);
        if (!transfer || (transfer->status != Status::Paused && transfer->status != Status::Queued)) return false;
        transfer->status = Status::Queued;
        transfer_manager_.save_transfer(*transfer);
        queue_manager_.remove(id);
        queue_manager_.enqueue(*transfer);
        dispatch_all();
        return true;
    }

    bool cancel(const std::string& id)
    {
        std::lock_guard lock(mutex_);
        const auto it = active_transfers_.find(id);
        if (it == active_transfers_.end()) return false;
        auto* engine = it->second;
        if (is_seeding(id))
        {
            // The download itself succeeded, so only seeding ends.
            bittorrent_engine_->stop_seeding(id);
            active_transfers_.erase(it);
            return true;
        }
        if (const auto stats = engine->stats(id)) persist_total_bytes(id, stats->total_bytes);
        engine->cancel(id);
        active_transfers_.erase(it);
        std::erase(held_, id);
        record_failure(id, kCancelled);
        return true;
    }

    // Take a transfer out of the queue, or stop it, so it waits to be resumed.
    bool dequeue(const std::string& id)
    {
        std::lock_guard lock(mutex_);
        if (active_transfers_.contains(id) || is_held(id)) return pause(id);
        if (!queue_manager_.remove(id)) return false;
        transfer_manager_.update_status(id, Status::Paused);
        return true;
    }

    bool force_stop(const std::string& id) { return cancel(id); }

    // Discard recorded progress and queue the transfer again.
    bool restart(const std::string& id)
    {
        std::lock_guard lock(mutex_);
        auto transfer = transfer_manager_.find_by_id(id);
        if (!transfer) return false;
        std::erase(held_, id);
        active_transfers_.erase(id);
        if (auto* engine = engine_for(transfer->source)) engine->forget(*transfer);
        queue_manager_.remove(id);
        if (engine_for(transfer->source) == bittorrent_engine_) transfer->output_path.clear();
        transfer->status = Status::Queued;
        transfer->completed_at = {};
        transfer->total_bytes = 0;
        transfer->error_message.clear();
        transfer_manager_.save_transfer(*transfer);
        queue_manager_.enqueue(*transfer);
        return true;
    }

    bool set_file_priority(const std::string& id, int file_index, int priority)
    {
        std::lock_guard lock(mutex_);
        return is_active_torrent(id) && bittorrent_engine_->set_file_priority(id, file_index, priority);
    }

    // Delete what a transfer downloaded: a torrent's own files, the folder made for
    // a Usenet download, or the single file another engine reported. Never removes the destination directory,
    // which may be shared.
    bool remove_data(const std::string& id)
    {
        std::lock_guard lock(mutex_);
        const auto transfer = transfer_manager_.find_by_id(id);
        auto* engine = transfer ? engine_for(transfer->source) : nullptr;
        if (!engine) return false;
        if (engine == bittorrent_engine_)
        {
            if (!transfer->output_path.empty()) return false;  // Renamed: it may hold other files now
            if (!bittorrent_engine_->remove_data(*transfer)) return false;
            active_transfers_.erase(id);
            return true;
        }

        const auto output = output_of(*transfer);
        if (output.empty())
        {
            // A completed file whose location was never recorded cannot be
            // identified safely. Otherwise there are only partial files.
            if (transfer->status == Status::Completed) return false;
            if (active_transfers_.contains(id)) cancel(id);
            engine->forget(*transfer);
            return true;
        }
        for (const auto& other : transfer_manager_.list())
            if (other.id != id && output_of(other) == output) return false;
        if (active_transfers_.contains(id) && !cancel(id)) return false;
        std::error_code error;
        const auto kind = std::filesystem::symlink_status(output, error);
        // The Usenet engine always makes a new folder, so all of it is this transfer's.
        if (!error && engine == usenet_engine_ && std::filesystem::is_directory(kind) &&
            std::filesystem::path(output).lexically_normal() != std::filesystem::path(transfer->destination + "/").lexically_normal().parent_path())
            return std::filesystem::remove_all(output, error) > 0 && !error;
        if (!std::filesystem::is_regular_file(kind) || error) return false;
        return std::filesystem::remove(output, error) && !error;
    }

    // Stop tracking a transfer whose record is about to be deleted.
    void remove_transfer(const std::string& id)
    {
        std::lock_guard lock(mutex_);
        queue_manager_.remove(id);
        std::erase(held_, id);
        active_transfers_.erase(id);
        logged_milestones_.erase(id);
        const auto transfer = transfer_manager_.find_by_id(id);
        if (transfer)
            if (auto* engine = engine_for(transfer->source)) engine->forget(*transfer);
        if (settings_repository_) settings_repository_->remove(id);
        event_bus_.publish({id, tf::domain::TransferEventType::Removed, std::chrono::system_clock::now()});
    }

    // Advance the engines, record results, and start queued transfers.
    void poll()
    {
        std::lock_guard lock(mutex_);
        for (TransferEngine* engine : {static_cast<TransferEngine*>(fetcher_engine_), static_cast<TransferEngine*>(bittorrent_engine_),
                                       static_cast<TransferEngine*>(youtube_engine_), static_cast<TransferEngine*>(ed2k_engine_),
                                       static_cast<TransferEngine*>(usenet_engine_)})
            if (engine) engine->poll();
        log_milestones();
        if (activity_logger_)
        {
            const auto now = std::chrono::steady_clock::now();
            if (last_activity_prune_.time_since_epoch().count() == 0 ||
                now - last_activity_prune_ >= std::chrono::hours(24))
            {
                activity_logger_->prune(activity_retention_days_);
                last_activity_prune_ = now;
            }
        }
        if (stats_repository_)
        {
            const auto now = std::chrono::system_clock::now();
            if (last_stats_snapshot_.time_since_epoch().count() == 0 ||
                now - last_stats_snapshot_ >= std::chrono::seconds(stats_interval_))
            {
                const auto timestamp = std::chrono::duration_cast<std::chrono::seconds>(
                    now.time_since_epoch()).count();
                for (const auto& [id, engine] : active_transfers_) record_statistics(id, *engine, timestamp);
                stats_repository_->prune_before(timestamp - int64_t(stats_retention_days_) * 86400);
                last_stats_snapshot_ = now;
            }
        }

        collect_results();
        watch_free_space();
        share_speed();
        dispatch_all();
    }

    std::optional<tf::domain::TransferStats> get_stats(const std::string& id)
    {
        std::lock_guard lock(mutex_);
        const auto it = active_transfers_.find(id);
        return it == active_transfers_.end() ? std::nullopt : it->second->stats(id);
    }

    std::unordered_map<std::string, tf::domain::TransferStats> get_all_stats()
    {
        std::lock_guard lock(mutex_);
        std::unordered_map<std::string, tf::domain::TransferStats> result;
        for (const auto& [id, engine] : active_transfers_)
            if (const auto stats = engine->stats(id)) result[id] = *stats;
        return result;
    }

    std::vector<TorrentPeer> get_hosts(const std::string& id)
    {
        std::lock_guard lock(mutex_);
        return is_active_torrent(id) ? bittorrent_engine_->hosts(id) : std::vector<TorrentPeer>{};
    }

    TorrentScrape get_scrape(const std::string& id)
    {
        std::lock_guard lock(mutex_);
        return is_active_torrent(id) ? bittorrent_engine_->scrape(id) : TorrentScrape{};
    }

    std::vector<TorrentFileEntry> get_files(const std::string& id)
    {
        std::lock_guard lock(mutex_);
        const auto transfer = transfer_manager_.find_by_id(id);
        const bool torrent = bittorrent_engine_ && (is_active_torrent(id) ||
            (transfer && classify_source(transfer->source) == SourceType::BitTorrent));
        return torrent ? bittorrent_engine_->files(id) : std::vector<TorrentFileEntry>{};
    }

    // Number of transfers held by an engine, including paused and seeding ones.
    std::size_t active_count() const
    {
        std::lock_guard lock(mutex_);
        return active_transfers_.size();
    }

private:
    using Status = tf::domain::TransferStatus;

    // Starts the reason of every waiting transfer. It is stored with the
    // transfer, so that it also continues after a restart of the server.
    static constexpr const char* kNoSpace = "Not enough free disk space";
    static constexpr const char* kCancelled = "Cancelled";
    static constexpr const char* kNoStorage = "Storage limit";

    // To continue takes a little more space than to stop, so that transfers do
    // not stop and start all the time.
    bool low_on_space(const std::string& destination, bool to_continue = false) const
    {
        if (policy_.min_free_bytes <= 0) return false;
        const auto wanted = static_cast<std::uint64_t>(policy_.min_free_bytes);
        const auto available = free_space_(destination);
        return available && *available < wanted + (to_continue ? wanted / 10 : 0);
    }

    static std::string gigabytes(std::int64_t bytes)
    {
        char text[32];
        std::snprintf(text, sizeof text, "%.1f GB", static_cast<double>(std::max<std::int64_t>(bytes, 0)) / (1024.0 * 1024 * 1024));
        return text;
    }

    // Why a transfer may not download now, or an empty text if it may.
    std::string reason_to_wait(const tf::domain::Transfer& transfer, bool to_continue = false)
    {
        if (low_on_space(transfer.destination, to_continue))
        {
            constexpr std::int64_t gigabyte = 1024 * 1024 * 1024;
            return std::string(kNoSpace) + ": less than " +
                (policy_.min_free_bytes >= gigabyte ? std::to_string(policy_.min_free_bytes / gigabyte) + " GB"
                                                    : std::to_string(policy_.min_free_bytes) + " bytes") +
                " left. Continues by itself when there is more.";
        }
        const std::int64_t limit = storage_limit_ ? storage_limit_(transfer.owner_user_id) : 0;
        if (limit <= 0) return {};
        const auto used = storage_used(transfer.owner_user_id);
        if (used >= limit)
            return std::string(kNoStorage) + " reached: " + gigabytes(used) + " of " + gigabytes(limit) +
                " used. Continues by itself when there is room.";
        // What this transfer has already is part of its size.
        const auto active = active_transfers_.find(transfer.id);
        const auto stats = active == active_transfers_.end() ? std::nullopt : active->second->stats(transfer.id);
        const auto size = stats && stats->total_bytes > 0 ? stats->total_bytes : transfer.total_bytes;
        const auto rest = size - (stats ? stats->downloaded_bytes : 0);
        if (size > 0 && rest > limit - used)
            return std::string(kNoStorage) + ": this needs " + gigabytes(rest) + " more, but only " + gigabytes(limit - used) +
                " of " + gigabytes(limit) + " are left. Continues by itself when there is room.";
        return {};
    }

    // During the scheduled hours, all running transfers get an equal part of
    // the total. Their own limits still apply if they are lower.
    void share_speed()
    {
        std::int64_t download = 0, upload = 0;
        if (policy_.schedule.enabled && policy_.schedule.active(clock_()))
        {
            std::int64_t downloading = 0, uploading = 0;
            for (const auto& [id, engine] : active_transfers_)
            {
                const bool seeding = is_seeding(id), running = engine->status(id) == Status::Running;
                downloading += running && !seeding;
                uploading += engine == bittorrent_engine_ && (running || seeding);
            }
            const auto part = [](std::int64_t total, std::int64_t count) {
                return total > 0 ? std::max<std::int64_t>(total / std::max<std::int64_t>(count, 1), 1024) : 0;
            };
            download = part(policy_.schedule.max_download_rate, downloading);
            upload = part(policy_.schedule.max_upload_rate, uploading);
        }
        if (download == download_share_ && upload == upload_share_) return;
        download_share_ = download;
        upload_share_ = upload;
        for (const auto& [id, engine] : active_transfers_) engine->set_limits(id, limits_for(id));
    }

    static std::tm local_time()
    {
        const auto now = std::time(nullptr);
        std::tm result{};
        ::localtime_r(&now, &result);
        return result;
    }

    void notify(TransferNotice notice, const tf::domain::Transfer& transfer, const std::string& path = {})
    {
        if (on_notice_) on_notice_(notice, transfer, path);
    }

    bool is_held(const std::string& id) const { return std::find(held_.begin(), held_.end(), id) != held_.end(); }

    void hold(const std::string& id, const std::string& reason)
    {
        if (const auto active = active_transfers_.find(id); active != active_transfers_.end())
            if (const auto stats = active->second->stats(id)) persist_total_bytes(id, stats->total_bytes);
        auto transfer = transfer_manager_.find_by_id(id);
        if (!transfer) return;
        transfer->status = Status::Paused;
        transfer->error_message = reason;
        transfer_manager_.save_transfer(*transfer);
        if (held_.empty()) notify(TransferNotice::Waiting, *transfer);
        if (!is_held(id)) held_.push_back(id);
        if (transfer_logger_) transfer_logger_->append(id, "Paused: " + transfer->error_message);
        event_bus_.publish({id, tf::domain::TransferEventType::Paused, std::chrono::system_clock::now()});
    }

    // Forget that a transfer waits for space. It is paused like any other then.
    bool unhold(const std::string& id)
    {
        if (!std::erase(held_, id)) return false;
        auto transfer = transfer_manager_.find_by_id(id);
        if (!transfer || !waits_for_space(*transfer)) return false;
        transfer->error_message.clear();
        transfer_manager_.save_transfer(*transfer);
        return true;
    }

    // Stop downloads before the disk is full, and continue them once there is
    // space again. Seeding writes nothing and goes on.
    void watch_free_space()
    {
        for (const auto& [id, engine] : active_transfers_)
        {
            if (engine->status(id) != Status::Running || is_seeding(id)) continue;
            const auto transfer = transfer_manager_.find_by_id(id);
            if (!transfer) continue;
            const auto reason = reason_to_wait(*transfer);
            if (reason.empty()) continue;
            engine->pause(id);
            if (engine->status(id) == Status::Paused) hold(id, reason);
        }

        for (const auto& id : std::vector<std::string>(held_))
        {
            auto transfer = transfer_manager_.find_by_id(id);
            if (!transfer || !waits_for_space(*transfer)) { std::erase(held_, id); continue; }
            if (!reason_to_wait(*transfer, true).empty()) continue;
            const auto active = active_transfers_.find(id);
            if (active != active_transfers_.end() && !has_free_slot()) continue;
            unhold(id);
            if (transfer_logger_) transfer_logger_->append(id, "Enough space again");
            if (active != active_transfers_.end())
            {
                active->second->resume(id);
                transfer_manager_.update_status(id, Status::Running);
                continue;
            }
            transfer->error_message.clear();
            transfer->status = Status::Queued;
            transfer_manager_.save_transfer(*transfer);
            queue_manager_.enqueue(*transfer);
            event_bus_.publish({id, tf::domain::TransferEventType::Queued, std::chrono::system_clock::now()});
        }
    }

    TransferEngine* engine_for(const std::string& source) const
    {
        switch (classify_source(source))
        {
            case SourceType::BitTorrent: return bittorrent_engine_;
            case SourceType::YouTube: return youtube_engine_;
            case SourceType::Ed2k: return ed2k_engine_;
            case SourceType::Usenet: return usenet_engine_;
            case SourceType::Fetch: return fetcher_engine_;
        }
        return nullptr;
    }

    static const char* source_name(SourceType type)
    {
        switch (type)
        {
            case SourceType::BitTorrent: return "BitTorrent";
            case SourceType::YouTube: return "YouTube";
            case SourceType::Ed2k: return "eD2k";
            case SourceType::Usenet: return "Usenet";
            case SourceType::Fetch: return "HTTP/FTP";
        }
        return "";
    }

    bool is_seeding(const std::string& id) const { return is_active_torrent(id) && bittorrent_engine_->seeding(id); }

    bool is_active_torrent(const std::string& id) const
    {
        const auto it = active_transfers_.find(id);
        return bittorrent_engine_ && it != active_transfers_.end() && it->second == bittorrent_engine_;
    }

    // Paused and seeding transfers do not take a slot.
    bool has_free_slot() const
    {
        if (!policy_.queue_enabled || policy_.max_concurrent <= 0) return true;
        const auto running = std::count_if(active_transfers_.begin(), active_transfers_.end(), [](const auto& entry) {
            return entry.second->status(entry.first) == Status::Running;
        });
        return running < policy_.max_concurrent;
    }

    TransferSettings settings_for(const std::string& id)
    {
        return settings_repository_ ? settings_repository_->find(id).value_or(TransferSettings{}) : TransferSettings{};
    }

    std::string completion_for(const std::string& id)
    {
        const auto own = settings_for(id).completion_activity;
        return own == "none" ? policy_.completion_action : own;
    }

    tf::domain::TransferLimits limits_for(const std::string& id)
    {
        const auto own = settings_for(id);
        auto limits = policy_.default_limits;
        if (own.max_download_rate > 0) limits.max_download_rate = own.max_download_rate;
        if (own.max_upload_rate > 0) limits.max_upload_rate = own.max_upload_rate;
        if (own.max_connections > 0) limits.max_connections = own.max_connections;
        if (own.seed_ratio_limit > 0) limits.seed_ratio_limit = own.seed_ratio_limit;
        if (completion_for(id) != "none") limits.seed_on_complete = false;
        const auto lower = [](std::int64_t own_limit, std::int64_t share) {
            return share > 0 && (own_limit <= 0 || share < own_limit) ? share : own_limit;
        };
        limits.max_download_rate = lower(limits.max_download_rate, download_share_);
        limits.max_upload_rate = lower(limits.max_upload_rate, upload_share_);
        return limits;
    }

    std::string first_name(const std::string& torrent_id)
    {
        const auto files = bittorrent_engine_->files(torrent_id);
        return files.empty() ? std::string() : std::filesystem::path(files.front().name).begin()->string();
    }

    std::string output_of(const tf::domain::Transfer& transfer)
    {
        // The engine does not know of files that were moved since.
        if (transfer.status == Status::Completed && !active_transfers_.contains(transfer.id) && !transfer.output_path.empty())
            return std::filesystem::path(transfer.output_path).lexically_normal().string();
        auto* engine = engine_for(transfer.source);
        const auto reported = engine ? engine->output_path(transfer.id) : std::nullopt;
        const std::filesystem::path path(reported.value_or(transfer.output_path));
        return path.lexically_normal().string();
    }

    void collect_results()
    {
        std::vector<std::string> removed;
        for (auto it = active_transfers_.begin(); it != active_transfers_.end();)
        {
            const auto [id, engine] = *it;
            const auto status = engine->status(id);
            if (status != Status::Completed && status != Status::Failed) { ++it; continue; }

            // Most transfers end between two periodic samples.
            const auto known = transfer_manager_.find_by_id(id);
            if (!is_seeding(id) || (known && known->status != Status::Completed)) record_statistics(id, *engine);
            if (const auto stats = engine->stats(id)) persist_total_bytes(id, stats->total_bytes);
            if (status == Status::Failed)
            {
                const auto reason = engine->error(id);
                record_failure(id, reason.empty() ? "Transfer engine reported failure" : reason);
                it = active_transfers_.erase(it);
                continue;
            }

            auto transfer = transfer_manager_.find_by_id(id);
            if (transfer && transfer->status != Status::Completed)
            {
                transfer->output_path = engine->output_path(id).value_or("");
                transfer->error_message.clear();
                transfer_manager_.save_transfer(*transfer);
                transfer_manager_.update_status(id, Status::Completed);
                log_transfer(id, "transfer.completed");
                notify(TransferNotice::Completed, *transfer, stored_path(*transfer));
                if (completion_for(id) == "remove") removed.push_back(id);
            }
            if (is_seeding(id)) ++it;  // Stays active so it can be observed and stopped
            else it = active_transfers_.erase(it);
        }
        for (const auto& id : removed)
        {
            remove_transfer(id);
            transfer_manager_.delete_transfer(id);
        }
    }

    void record_statistics(const std::string& id, TransferEngine& engine, std::int64_t timestamp = 0)
    {
        if (!stats_repository_) return;
        const auto transfer = transfer_manager_.find_by_id(id);
        const auto stats = engine.stats(id);
        if (!transfer || !stats || (transfer->status != Status::Running &&
                                    !stats->downloaded_bytes && !stats->uploaded_bytes)) return;
        if (!timestamp) timestamp = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        stats_repository_->record_snapshot(id, transfer->owner_user_id, timestamp, *stats);
    }

    void record_failure(const std::string& id, const std::string& reason)
    {
        auto transfer = transfer_manager_.find_by_id(id);
        if (transfer)
        {
            transfer->status = Status::Failed;
            transfer->completed_at = std::chrono::system_clock::now();
            transfer->error_message = reason;
            transfer_manager_.save_transfer(*transfer);
            if (reason != kCancelled) notify(TransferNotice::Failed, *transfer);
        }
        if (transfer_logger_) transfer_logger_->append(id, "Failed: " + reason);
        if (activity_logger_ && transfer) activity_logger_->log(transfer->owner_user_id, "transfer.failed", id);
    }

    // Log each ten percent of progress once.
    void log_milestones()
    {
        if (!transfer_logger_) return;
        for (const auto& [id, engine] : active_transfers_)
        {
            const auto stats = engine->stats(id);
            if (!stats) continue;
            const int milestone = std::clamp(static_cast<int>(stats->progress * 10), 0, 10);
            auto& last = logged_milestones_[id];
            while (last < milestone)
            {
                ++last;
                transfer_logger_->append(id, "Progress: " + std::to_string(last * 10) + "%");
            }
        }
    }

    void log_transfer(const std::string& id, const std::string& action)
    {
        if (transfer_logger_) transfer_logger_->append(id, action);
        if (!activity_logger_) return;
        if (const auto transfer = transfer_manager_.find_by_id(id))
            activity_logger_->log(transfer->owner_user_id, action, id);
    }

    void persist_total_bytes(const std::string& id, std::int64_t bytes)
    {
        if (bytes <= 0) return;
        auto transfer = transfer_manager_.find_by_id(id);
        if (!transfer || transfer->total_bytes == bytes) return;
        transfer->total_bytes = bytes;
        transfer_manager_.save_transfer(*transfer);
    }

    // Recursive because event handlers may ask for statistics while an engine
    // publishes from inside a scheduler call.
    mutable std::recursive_mutex mutex_;
    QueueManager& queue_manager_;
    TransferManager& transfer_manager_;
    EventBus& event_bus_;
    BitTorrentEngine* bittorrent_engine_;
    FetcherEngine* fetcher_engine_;
    YouTubeEngine* youtube_engine_;
    Ed2kEngine* ed2k_engine_;
    UsenetEngine* usenet_engine_;
    TransferLogger* transfer_logger_{};
    ActivityLogger* activity_logger_{};
    StatsRepository* stats_repository_{};
    TransferSettingsRepository* settings_repository_{};
    TransferPolicy policy_;
    FreeSpace free_space_{disk_free_space};
    UserBytes storage_limit_, storage_used_;
    NoticeHandler on_notice_;
    std::function<void(const std::string&, const std::string&)> on_move_;
    std::function<std::tm()> clock_{local_time};
    std::int64_t download_share_{0}, upload_share_{0};  // Of each transfer in the scheduled hours
    std::vector<std::string> held_;  // Waiting for disk space or room, in the order they stopped
    int activity_retention_days_{90};
    int stats_interval_{300};
    int stats_retention_days_{90};
    std::chrono::steady_clock::time_point last_activity_prune_{};
    std::chrono::system_clock::time_point last_stats_snapshot_{};
    std::unordered_map<std::string, int> logged_milestones_;
    std::unordered_map<std::string, TransferEngine*> active_transfers_;
};

} // namespace tf::application
