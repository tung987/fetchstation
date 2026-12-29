#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "directory_browser_controller.hpp"
#include "../persistence/sqlite_link_repository.hpp"

#include "../../application/transfer_service.hpp"
#include "../../application/transfer_scheduler.hpp"
#include <json/json.h>
#include "../../application/user_repository.hpp"
#include "../../domain/transfer.hpp"

namespace tf::infrastructure::web
{

class DashboardController : public drogon::HttpController<DashboardController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(DashboardController::dashboard, "/", drogon::Get);
    ADD_METHOD_TO(DashboardController::dashboard, "/transfers", drogon::Get);
    METHOD_LIST_END

    DashboardController(tf::application::TransferService& transfer_service,
                        tf::application::UserRepository& user_repo,
                        tf::application::TransferScheduler* scheduler = nullptr,
                        tf::infrastructure::persistence::SqliteLinkRepository* links = nullptr,
                        std::filesystem::path download_root = {})
        : transfer_service_(transfer_service), user_repo_(user_repo),
          scheduler_(scheduler), links_(links), download_root_(std::move(download_root))
    {
    }

    // The address of the Files page for the folder of a transfer: that of its own
    // files if it has one, else its destination.
    static std::string folder_link(const std::filesystem::path& root, const tf::domain::Transfer& transfer)
    {
        if (root.empty()) return "/dir";
        std::error_code error;
        const std::filesystem::path output = transfer.output_path;
        const auto folder = !output.empty() && std::filesystem::is_directory(output, error)
            ? output : std::filesystem::path(transfer.destination);
        const auto base = std::filesystem::weakly_canonical(std::filesystem::absolute(root), error);
        if (error) return "/dir";
        const auto full = std::filesystem::weakly_canonical(base / folder, error);
        if (error) return "/dir";
        const auto relative = full.lexically_relative(base);
        if (relative.empty() || relative == "." || *relative.begin() == "..") return "/dir";
        return "/dir?path=" + DirectoryBrowserController::encode(relative.string());
    }

    void dashboard(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        // Use shared controller base for authentication check and redirect
        if (!SharedControllerBase::is_authenticated(request))
        {
            SharedControllerBase::redirect_to_login(request, std::move(callback));
            return;
        }

        // Use shared controller base for user ID extraction
        const std::string user_id = SharedControllerBase::get_user_id(request);
        const auto user = user_repo_.find_by_id(user_id);
        const std::string username = user ? user->username : "";
        
        auto transfers = transfer_service_.list_for_user(user_id);

        // Extract data for template using shared controller base functions
        std::vector<std::string> transfer_ids;
        std::vector<std::string> sources;
        std::vector<std::string> destinations;
        std::vector<std::string> statuses;
        std::vector<std::string> reasons;
        std::vector<std::string> folders;

        int completed = 0, failed = 0;  // Listed in the history instead
        std::vector<const tf::domain::Transfer*> seeding;  // Below the unfinished ones
        for (const auto& transfer : transfers)
        {
            if (transfer.status == tf::domain::TransferStatus::Completed)
            {
                if (scheduler_ && scheduler_->seeding(transfer.id)) seeding.push_back(&transfer);
                else ++completed;
                continue;
            }
            if (transfer.status == tf::domain::TransferStatus::Failed) { ++failed; continue; }
            transfer_ids.push_back(transfer.id);
            sources.push_back(SharedControllerBase::transfer_name(transfer, scheduler_));
            destinations.push_back(transfer.destination);
            folders.push_back(folder_link(download_root_, transfer));
            statuses.push_back(SharedControllerBase::status_to_string(transfer.status));
            reasons.push_back(tf::application::TransferScheduler::waits_for_space(transfer) ? transfer.error_message : "");
        }

        for (const auto* transfer : seeding)
        {
            transfer_ids.push_back(transfer->id);
            sources.push_back(SharedControllerBase::transfer_name(*transfer, scheduler_));
            destinations.push_back(transfer->destination);
            folders.push_back(folder_link(download_root_, *transfer));
            statuses.push_back("Seeding");
            reasons.push_back("");
        }

        Json::Value stats_json(Json::objectValue);
        if (scheduler_)
        {
            const auto all_stats = scheduler_->get_all_stats();
            for (const auto& transfer : transfers)
            {
                auto it = all_stats.find(transfer.id);
                if (it == all_stats.end()) continue;
                const auto& s = it->second;
                Json::Value item;
                item["progress"] = s.progress;
                item["total_bytes"] = Json::Int64(s.total_bytes);
                item["download_rate"] = s.download_rate;
                item["upload_rate"] = s.upload_rate;
                item["state"] = s.state;
                item["eta_seconds"] = s.eta_seconds;
                item["num_seeds"] = s.num_seeds;
                item["num_peers"] = s.num_peers;
                stats_json[transfer.id] = item;
            }
        }
        const std::string stats_data = HtmlTemplates::script_json(stats_json);

        // Derive CSRF token from session cookie for the meta tag
        const std::string csrf_token = extract_csrf_token(request);

        // Configured links go below the page.
        std::string links_html;
        if (links_)
        {
            Json::Value data;
            data["links"] = Json::arrayValue;
            for (const auto& link : links_->list())
            {
                Json::Value item;
                item["url"] = link.url;
                item["name"] = link.name;
                data["links"].append(item);
            }
            if (!data["links"].empty()) links_html = TemplateEngine::render("dashboard_links", data);
        }

        std::string free_space;
        if (!download_root_.empty())
            if (const auto free = tf::application::TransferScheduler::disk_free_space(download_root_))
                free_space = SharedControllerBase::human_size(static_cast<std::int64_t>(*free));

        const std::string html = TemplateEngine::dashboard_template(
            transfer_ids, sources, destinations, statuses, username, csrf_token, stats_data, completed, failed, links_html, reasons,
            folders, free_space);

        // Use shared controller base response creation function
        auto response = SharedControllerBase::create_response(html);
        callback(response);
    }

private:
    tf::application::TransferService& transfer_service_;
    tf::application::UserRepository& user_repo_;
    tf::application::TransferScheduler* scheduler_;
    tf::infrastructure::persistence::SqliteLinkRepository* links_;
    std::filesystem::path download_root_;
};

} // namespace tf::infrastructure::web