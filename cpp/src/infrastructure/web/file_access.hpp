#pragma once

#include "directory_browser_controller.hpp"
#include "shared_controller_base.hpp"
#include "../../application/transfer_repository.hpp"
#include "../../application/transfer_scheduler.hpp"
#include "../../application/user_repository.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace tf::infrastructure::web
{

// Which files a request may read or change: all of them for administrators,
// for others only those that their own finished transfer left behind. The
// folder of a transfer says nothing, because everyone may choose any folder.
class FileAccess
{
public:
    FileAccess(std::filesystem::path root, tf::application::TransferRepository& transfers,
               tf::application::UserRepository& users, tf::application::TransferScheduler* scheduler)
        : root_(std::filesystem::absolute(std::move(root))), transfers_(transfers), users_(users), scheduler_(scheduler) {}

    struct Grant
    {
        std::filesystem::path root;
        bool all{false};
        std::vector<tf::application::TransferScheduler::StoredFile> files;

        // `value` is a path, or a name from the file list of the transfer.
        std::optional<std::filesystem::path> find(const std::string& value) const
        {
            for (const auto& file : files) if (file.name == value) return file.path;
            std::filesystem::path path;
            if (!resolve(root, value, path)) return std::nullopt;
            if (all) return path;
            for (const auto& file : files) if (file.path == path) return path;
            return std::nullopt;
        }
    };

    Grant open(const drogon::HttpRequestPtr& request, const std::string& transfer_id)
    {
        Grant grant{root_, false, {}};
        const auto user = users_.find_by_id(SharedControllerBase::get_user_id(request));
        if (!user) return grant;
        grant.all = user->role == tf::domain::UserRole::Admin;
        const auto transfer = transfer_id.empty() ? std::nullopt : transfers_.find_by_id(transfer_id);
        if (scheduler_ && transfer && (grant.all || transfer->owner_user_id == user->id))
            grant.files = scheduler_->stored_files(transfer->owner_user_id, transfer->id);
        return grant;
    }

    // A path in the download folder, absolute or relative to it.
    static bool resolve(const std::filesystem::path& root, const std::string& value, std::filesystem::path& result)
    {
        if (value.empty()) return false;
        const auto input = std::filesystem::path(value);
        if (!input.is_absolute()) return DirectoryBrowserController::resolve(root, value, result);
        std::error_code error;
        const auto base = std::filesystem::weakly_canonical(root, error);
        if (error) return false;
        const auto relative = input.lexically_relative(base);
        if (relative.empty() || *relative.begin() == "..") return false;
        return DirectoryBrowserController::resolve(base, relative.generic_string(), result);
    }

private:
    std::filesystem::path root_;
    tf::application::TransferRepository& transfers_;
    tf::application::UserRepository& users_;
    tf::application::TransferScheduler* scheduler_;
};

} // namespace tf::infrastructure::web
