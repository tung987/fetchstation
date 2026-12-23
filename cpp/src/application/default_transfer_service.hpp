#pragma once

#include "transfer_service.hpp"
#include "transfer_manager.hpp"
#include "transfer_repository.hpp"
#include "transfer_scheduler.hpp"
#include "download_path.hpp"

#include <functional>
#include <mutex>
#include <string>
#include <optional>
#include <vector>
#include <random>
#include <algorithm>

namespace tf::application
{

class DefaultTransferService final : public TransferService
{
public:
    DefaultTransferService(
        TransferManager& transfer_manager,
        TransferRepository& transfer_repository,
        TransferScheduler* scheduler = nullptr,
        std::filesystem::path download_root = {})
        : transfer_manager_(transfer_manager),
          transfer_repository_(transfer_repository),
          scheduler_(scheduler),
          download_root_(std::move(download_root))
    {
    }

    struct Defaults
    {
        bool auto_start{true};     // When false, new transfers wait to be resumed
        std::string destination;   // Used when none is given
        // With this set, each user's transfers go to a folder of their own
        // unless they choose another. Returns a folder name for a user id.
        std::function<std::string(const std::string& user_id)> home_directory;
    };

    // May be called again at any time to apply changed settings.
    void configure(Defaults defaults)
    {
        std::lock_guard lock(defaults_mutex_);
        defaults_ = std::move(defaults);
    }

    // Returns nullopt when the destination is outside the download root.
    std::optional<tf::domain::Transfer> create(
        const std::string& owner_user_id,
        const std::string& source,
        const std::string& destination) override
    {
        return add(owner_user_id, source, destination, nullptr);
    }

    std::optional<tf::domain::Transfer> create(
        const std::string& owner_user_id,
        const std::string& source,
        const std::string& destination,
        const TransferSettings& settings) override
    {
        return add(owner_user_id, source, destination, &settings);
    }

    // Continue what was in progress when the server last stopped.
    void restore()
    {
        if (!scheduler_) return;
        for (auto transfer : transfer_repository_.list())
        {
            if (transfer.status != tf::domain::TransferStatus::Running &&
                transfer.status != tf::domain::TransferStatus::Queued &&
                !TransferScheduler::waits_for_space(transfer)) continue;
            if (confine_stored(transfer)) continue;
            transfer.status = tf::domain::TransferStatus::Failed;
            transfer.error_message = "Destination is outside the download folder";
            transfer_manager_.save_transfer(transfer);
        }
        scheduler_->restore();
    }

    std::vector<tf::domain::Transfer> list_for_user(
        const std::string& owner_user_id) override
    {
        auto transfers = transfer_repository_.list();

        // Filter to only transfers owned by this user
        std::vector<tf::domain::Transfer> filtered;
        for (const auto& transfer : transfers)
        {
            if (transfer.owner_user_id == owner_user_id)
            {
                filtered.push_back(transfer);
            }
        }

        return filtered;
    }

    std::optional<tf::domain::Transfer> find_by_id(
        const std::string& id,
        const std::string& owner_user_id) override
    {
        auto transfer = transfer_manager_.find_by_id(id);
        if (!transfer.has_value())
        {
            return std::nullopt;
        }

        // Ownership check: only allow access to own transfers
        if (transfer->owner_user_id != owner_user_id)
        {
            return std::nullopt;
        }

        return transfer;
    }

    bool reorder(const std::string& id, const std::string& after_id,
                 const std::string& owner_user_id) override
    {
        return transfer_repository_.reorder(id, after_id, owner_user_id);
    }

    bool pause(const std::string& id, const std::string& owner_user_id) override
    {
        // Ownership check
        auto transfer = find_by_id(id, owner_user_id);
        if (!transfer.has_value()) return false;

        if (scheduler_)
        {
            return scheduler_->pause(id);
        }

        // Fallback: update status directly
        transfer_manager_.update_status(id, tf::domain::TransferStatus::Paused);
        return true;
    }

    bool resume(const std::string& id, const std::string& owner_user_id) override
    {
        auto transfer = find_by_id(id, owner_user_id);
        if (!transfer.has_value()) return false;

        if (scheduler_)
        {
            if (!confine_stored(*transfer)) return false;
            return scheduler_->resume(id);
        }

        transfer_manager_.update_status(id, tf::domain::TransferStatus::Running);
        return true;
    }

    bool cancel(const std::string& id, const std::string& owner_user_id) override
    {
        auto transfer = find_by_id(id, owner_user_id);
        if (!transfer.has_value()) return false;

        if (scheduler_)
        {
            return scheduler_->cancel(id);
        }

        transfer_manager_.update_status(id, tf::domain::TransferStatus::Failed);
        return true;
    }

    bool delete_transfer(const std::string& id, const std::string& owner_user_id) override
    {
        auto transfer = find_by_id(id, owner_user_id);
        if (!transfer) return false;
        if (scheduler_) scheduler_->remove_transfer(id);
        transfer_manager_.delete_transfer(id);
        return true;
    }

    bool dequeue(const std::string& id, const std::string& owner) override
    {
        return scheduler_ && find_by_id(id, owner) && scheduler_->dequeue(id);
    }

    bool force_stop(const std::string& id, const std::string& owner) override
    {
        if (!scheduler_ || !find_by_id(id, owner) || !scheduler_->force_stop(id)) return false;
        auto transfer = transfer_manager_.find_by_id(id);
        if (transfer)
        {
            transfer->error_message = "Force stopped";
            transfer_manager_.save_transfer(*transfer);
        }
        return true;
    }

    bool restart(const std::string& id, const std::string& owner) override
    {
        auto transfer = find_by_id(id, owner);
        if (!scheduler_ || !transfer) return false;
        if (!confine_stored(*transfer)) return false;
        if (!scheduler_->restart(id)) return false;
        // Restart must re-dispatch, not simply leave the transfer in the queue.
        // When the required engine is unavailable, the scheduler records failure.
        scheduler_->dispatch_all();
        return true;
    }

    bool remove_data(const std::string& id, const std::string& owner) override
    {
        return scheduler_ && find_by_id(id, owner) && scheduler_->remove_data(id);
    }

private:
    TransferManager& transfer_manager_;
    TransferRepository& transfer_repository_;
    TransferScheduler* scheduler_;
    std::mutex defaults_mutex_;
    Defaults defaults_;
    std::filesystem::path download_root_;  // Empty: destinations are not confined

    std::optional<std::string> confine(const std::string& destination) const
    {
        if (download_root_.empty()) return destination;
        return resolve_download_path(download_root_, destination);
    }

    // Stored destinations can predate confinement or come from a migration.
    bool confine_stored(tf::domain::Transfer& transfer)
    {
        const auto confined = confine(transfer.destination);
        if (!confined) return false;
        if (*confined != transfer.destination)
        {
            transfer.destination = *confined;
            transfer_manager_.save_transfer(transfer);
        }
        return true;
    }

    std::optional<tf::domain::Transfer> add(
        const std::string& owner_user_id, const std::string& source,
        const std::string& destination, const TransferSettings* settings)
    {
        Defaults defaults;
        {
            std::lock_guard lock(defaults_mutex_);
            defaults = defaults_;
        }
        auto confined = confine(destination.empty() ? defaults.destination : destination);
        if (!confined) return std::nullopt;
        if (defaults.home_directory && (destination.empty() || confined == confine("") || confined == confine(defaults.destination)))
        {
            const auto home = std::filesystem::path(defaults.home_directory(owner_user_id)).filename();
            if (!home.empty() && home != "." && home != "..") confined = confine((std::filesystem::path(*confined) / home / "").string());
            if (!confined) return std::nullopt;
        }

        tf::domain::Transfer transfer;
        transfer.id = generate_id();
        transfer.owner_user_id = owner_user_id;
        transfer.source = source;
        transfer.destination = *confined;
        transfer.status = defaults.auto_start ? tf::domain::TransferStatus::Queued : tf::domain::TransferStatus::Paused;
        transfer.created_at = std::chrono::system_clock::now();
        if (scheduler_ && settings) scheduler_->save_settings(transfer.id, *settings);
        if (!defaults.auto_start)
        {
            transfer_manager_.save_transfer(transfer);
            return transfer;
        }
        transfer_manager_.enqueue(transfer);
        if (!scheduler_) return transfer;
        scheduler_->dispatch_all();
        // It may already be running, or have failed to start.
        return transfer_manager_.find_by_id(transfer.id).value_or(transfer);
    }

    static std::string generate_id()
    {
        std::random_device device;
        std::mt19937 generator(device());
        std::uniform_int_distribution<int> distribution(0, 25);

        constexpr const char* charset = "abcdefghijklmnopqrstuvwxyz0123456789";
        std::string result;
        for (int i = 0; i < 16; ++i)
        {
            result += charset[distribution(generator)];
        }
        return result;
    }
};

} // namespace tf::application