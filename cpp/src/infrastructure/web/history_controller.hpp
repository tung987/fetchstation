#pragma once

#include <drogon/HttpController.h>
#include "directory_browser_controller.hpp"
#include "shared_controller_base.hpp"
#include "../../application/transfer_repository.hpp"
#include "../../application/transfer_scheduler.hpp"
#include "../../application/user_repository.hpp"
#include "../../domain/user.hpp"

#include <algorithm>
#include <chrono>
#include <string>

namespace tf::infrastructure::web
{

class HistoryController : public drogon::HttpController<HistoryController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(HistoryController::page, "/history", drogon::Get);
    ADD_METHOD_TO(HistoryController::api, "/api/transfers/history", drogon::Get);
    METHOD_LIST_END

    HistoryController(tf::application::TransferRepository& transfers,
                      tf::application::UserRepository& users,
                      tf::application::TransferScheduler* scheduler = nullptr)
        : transfers_(transfers), users_(users), scheduler_(scheduler) {}

    std::vector<tf::domain::Transfer> history_for(const std::string& user_id)
    {
        const auto user = users_.find_by_id(user_id);
        const bool admin = user && user->role == tf::domain::UserRole::Admin;
        auto all = transfers_.list();
        std::vector<tf::domain::Transfer> result;
        for (auto& transfer : all)
            if ((admin || transfer.owner_user_id == user_id) &&
                (transfer.status == tf::domain::TransferStatus::Completed ||
                 transfer.status == tf::domain::TransferStatus::Failed))
                result.push_back(std::move(transfer));
        std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
            return a.completed_at > b.completed_at;
        });
        if (result.size() > kMostShown) result.resize(kMostShown);
        return result;
    }

    void api(const drogon::HttpRequestPtr& request,
             std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }
        Json::Value body(Json::arrayValue);
        for (const auto& transfer : history_for(SharedControllerBase::get_user_id(request)))
        {
            Json::Value entry;
            entry["id"] = transfer.id;
            entry["owner_user_id"] = transfer.owner_user_id;
            entry["name"] = SharedControllerBase::transfer_name(transfer);
            entry["source"] = transfer.source;
            entry["destination"] = transfer.destination;
            entry["status"] = SharedControllerBase::status_to_string(transfer.status);
            entry["created_at"] = millis(transfer.created_at);
            entry["completed_at"] = millis(transfer.completed_at);
            entry["total_bytes"] = Json::Int64(transfer.total_bytes);
            body.append(entry);
        }
        callback(SharedControllerBase::create_json_response(body));
    }

    void page(const drogon::HttpRequestPtr& request,
              std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            SharedControllerBase::redirect_to_login(request, std::move(callback));
            return;
        }

        const auto id = SharedControllerBase::get_user_id(request);
        const auto user = users_.find_by_id(id);
        const bool admin = user && user->role == tf::domain::UserRole::Admin;
        const auto transfers = history_for(id);
        int64_t total_bytes = 0;
        Json::Value data;
        data["is_admin"] = admin;
        data["transfers"] = Json::arrayValue;
        int failed = 0;
        for (const auto& transfer : transfers)
        {
            total_bytes += transfer.total_bytes;
            const bool is_failed = transfer.status == tf::domain::TransferStatus::Failed;
            failed += is_failed;
            const auto owner = users_.find_by_id(transfer.owner_user_id);
            Json::Value row;
            row["id"] = transfer.id;
            row["name"] = SharedControllerBase::transfer_name(transfer);
            row["kind"] = kind(transfer);
            row["origin"] = origin(transfer.source);
            row["source"] = transfer.source;
            row["destination"] = transfer.destination;
            row["status"] = SharedControllerBase::status_to_string(transfer.status);
            row["status_class"] = is_failed ? "failed" : "completed";
            row["is_failed"] = is_failed;
            row["is_seeding"] = !is_failed && scheduler_ && scheduler_->seeding(transfer.id);
            row["is_own"] = transfer.owner_user_id == id;  // Only the owner can delete it
            row["error_message"] = transfer.error_message;
            row["size"] = SharedControllerBase::human_size(transfer.total_bytes);
            row["created"] = date(transfer.created_at);
            row["completed"] = date(transfer.completed_at);
            row["owner"] = owner ? owner->username : transfer.owner_user_id;
            data["transfers"].append(row);
        }

        // Also those that are not shown, but not those of others
        const auto all = transfers_.list();
        data["can_clear"] = std::any_of(all.begin(), all.end(), [&](const auto& transfer) {
            return transfer.owner_user_id == id && transfer.status == tf::domain::TransferStatus::Failed;
        });

        const auto total = static_cast<int>(transfers.size());
        data["total"] = total;
        data["one_transfer"] = total == 1;
        data["is_limited"] = transfers.size() == kMostShown;
        data["completed_count"] = total - failed;
        data["failed_count"] = failed;
        data["total_size"] = SharedControllerBase::human_size(total_bytes);

        callback(SharedControllerBase::create_response(
            TemplateEngine::page_template("FetchStation - History", TemplateEngine::render("history", data), "history",
                                          user ? user->username : "", extract_csrf_token(request))));
    }

    // Where a transfer comes from, in a few words and without passwords or keys
    static std::string origin(const std::string& source)
    {
        if (source.starts_with("magnet:")) return "Magnet link";
        if (source.starts_with("ed2k:")) return "eD2k link";
        const auto scheme = source.find("://");
        if (scheme == std::string::npos) return source.ends_with(".nzb") ? "NZB file" : "Torrent file";
        auto host = source.substr(scheme + 3);
        host = host.substr(0, host.find_first_of("/?#"));
        if (const auto user = host.rfind('@'); user != std::string::npos) host.erase(0, user + 1);
        return host.starts_with("www.") ? host.substr(4) : host;
    }

private:
    static constexpr std::size_t kMostShown = 100;

    static Json::Int64 millis(std::chrono::system_clock::time_point t)
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count();
    }

    static std::string date(std::chrono::system_clock::time_point t)
    {
        return SharedControllerBase::format_time(std::chrono::system_clock::to_time_t(t));
    }

    // Picks the icon. Torrents without a file ending are folders of files.
    static std::string kind(const tf::domain::Transfer& transfer)
    {
        const auto result = DirectoryBrowserController::kind_of(SharedControllerBase::transfer_name(transfer));
        const bool torrent = transfer.source.starts_with("magnet:") || transfer.source.ends_with(".torrent") ||
                             tf::application::classify_source(transfer.source) == tf::application::SourceType::Usenet;
        return torrent && result == "file" ? "folder" : result;
    }

    tf::application::TransferRepository& transfers_;
    tf::application::UserRepository& users_;
    tf::application::TransferScheduler* scheduler_;
};

} // namespace tf::infrastructure::web