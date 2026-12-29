#pragma once

#include "shared_controller_base.hpp"
#include "../system_stats_collector.hpp"
#include "../../application/transfer_repository.hpp"
#include "../../application/transfer_scheduler.hpp"
#include "../../application/user_repository.hpp"

#include <drogon/HttpController.h>
#include <algorithm>
#include <mutex>
#include <string>

namespace tf::infrastructure::web
{

class ServerMonitorController : public drogon::HttpController<ServerMonitorController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(ServerMonitorController::monitor_page, "/admin/monitor", drogon::Get);
    ADD_METHOD_TO(ServerMonitorController::monitor_stats, "/api/admin/monitor", drogon::Get);
    METHOD_LIST_END

    ServerMonitorController(tf::application::TransferRepository& transfers,
                            tf::application::UserRepository& users,
                            tf::application::TransferScheduler& scheduler,
                            std::string download_root,
                            int interval_seconds = 5)
        : transfers_(transfers), users_(users), scheduler_(scheduler),
          download_root_(std::move(download_root)),
          interval_seconds_(std::max(1, interval_seconds)) {}

    void monitor_page(const drogon::HttpRequestPtr& request,
                      std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request))
        {
            SharedControllerBase::redirect_to_login(request, std::move(callback));
            return;
        }

        Json::Value data;
        data["interval"] = interval_seconds_ * 1000;
        const auto content = TemplateEngine::render("monitor", data);
        callback(SharedControllerBase::create_response(
            SharedControllerBase::get_template_engine().page_template(
                "FetchStation - Server Monitor", content, "monitor", SharedControllerBase::current_username(request),
                extract_csrf_token(request))));
    }

    void monitor_stats(const drogon::HttpRequestPtr& request,
                       std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request))
        {
            Json::Value error;
            error["error"] = "Forbidden";
            callback(SharedControllerBase::create_json_response(error, drogon::k403Forbidden));
            return;
        }

        Json::Value result;
        {
            std::lock_guard lock(collector_mutex_);
            result = collector_.collect({"/", download_root_});
        }
        Json::Value counts;
        for (const char* status : {"active", "queued", "paused", "completed", "failed"})
            counts[status] = 0;
        Json::Value engines;
        for (const char* engine : {"BitTorrent", "HTTP/FTP", "YouTube", "eD2k", "Usenet"})
            engines[engine] = 0;
        double download = 0, upload = 0;
        for (const auto& transfer : transfers_.list())
        {
            using tf::domain::TransferStatus;
            switch (transfer.status)
            {
                case TransferStatus::Running:
                {
                    counts["active"] = counts["active"].asInt() + 1;
                    const std::string& source = transfer.source;
                    const char* engine = source.starts_with("magnet:") || source.ends_with(".torrent")
                        ? "BitTorrent" : source.starts_with("ed2k:") ? "eD2k"
                        : tf::application::classify_source(source) == tf::application::SourceType::Usenet ? "Usenet"
                        : source.find("youtube.com") != std::string::npos ||
                          source.find("youtu.be") != std::string::npos ? "YouTube" : "HTTP/FTP";
                    engines[engine] = engines[engine].asInt() + 1;
                    // Engine state is sampled through the scheduler while the transfer is active.
                    if (auto stats = scheduler_.get_stats(transfer.id))
                    {
                        download += stats->download_rate;
                        upload += stats->upload_rate;
                    }
                    break;
                }
                case TransferStatus::Queued: counts["queued"] = counts["queued"].asInt() + 1; break;
                case TransferStatus::Paused: counts["paused"] = counts["paused"].asInt() + 1; break;
                case TransferStatus::Completed: counts["completed"] = counts["completed"].asInt() + 1; break;
                case TransferStatus::Failed: counts["failed"] = counts["failed"].asInt() + 1; break;
            }
        }
        result["transfer_counts"] = counts;
        result["engine_status"] = engines;
        result["network"]["download_bytes_per_second"] = download;
        result["network"]["upload_bytes_per_second"] = upload;
        callback(SharedControllerBase::create_json_response(result));
    }

private:
    bool authorized(const drogon::HttpRequestPtr& request) const
    {
        if (!SharedControllerBase::is_authenticated(request)) return false;
        const auto user = users_.find_by_id(SharedControllerBase::get_user_id(request));
        return user && user->role == tf::domain::UserRole::Admin;
    }

    tf::application::TransferRepository& transfers_;
    tf::application::UserRepository& users_;
    tf::application::TransferScheduler& scheduler_;
    std::string download_root_;
    int interval_seconds_;
    tf::infrastructure::SystemStatsCollector collector_;
    std::mutex collector_mutex_;
};

} // namespace tf::infrastructure::web