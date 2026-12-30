#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "directory_browser_controller.hpp"
#include "../persistence/sqlite_link_repository.hpp"
#include "../release_title.hpp"

#include "../../application/transfer_service.hpp"
#include "../../application/transfer_scheduler.hpp"
#include <json/json.h>
#include "../../application/user_repository.hpp"
#include "../../domain/transfer.hpp"

#include <map>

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

    // The destination of a transfer below the download folder, or nothing for that folder itself.
    static std::string folder_name(const std::filesystem::path& root, const std::string& destination)
    {
        if (root.empty() || destination.empty()) return {};
        std::error_code error;
        const auto base = std::filesystem::weakly_canonical(std::filesystem::absolute(root), error);
        if (error) return {};
        const auto full = std::filesystem::weakly_canonical(base / destination, error);
        if (error) return {};
        auto name = full.lexically_relative(base).string();
        while (name.ends_with('/')) name.pop_back();
        return name.empty() || name.front() == '.' ? "" : name;
    }

    static TemplateEngine::TransferDetails details_of(const std::filesystem::path& root, const tf::domain::Transfer& transfer, const std::string& name)
    {
        TemplateEngine::TransferDetails result;
        if (auto release = ReleaseTitleReader::read(name))
        {
            result.title = std::move(release->title);
            result.tags = std::move(release->tags);
        }
        using tf::application::SourceType;
        switch (tf::application::classify_source(transfer.source))
        {
            case SourceType::BitTorrent: result.kind = "Torrent"; break;
            case SourceType::YouTube: result.kind = "YouTube"; break;
            case SourceType::Ed2k: result.kind = "eD2k"; break;
            case SourceType::Usenet: result.kind = "Usenet"; break;
            case SourceType::Fetch: result.kind = "Direct download"; break;
        }
        const auto added = std::chrono::duration_cast<std::chrono::seconds>(transfer.created_at.time_since_epoch()).count();
        if (added > 0)
        {
            result.added_text = SharedControllerBase::format_time(added);
            result.added = result.added_text.substr(0, 10) + "T" + result.added_text.substr(11, 5) + "Z";
        }
        result.folder = folder_name(root, transfer.destination);
        return result;
    }

    // Transfers that would look the same are shown with their full names.
    static void tell_apart(std::vector<TemplateEngine::TransferDetails>& details)
    {
        std::map<std::pair<std::string, std::vector<std::string>>, int> seen;
        for (const auto& item : details) if (!item.title.empty()) ++seen[{item.title, item.tags}];
        for (auto& item : details)
            if (const auto it = seen.find({item.title, item.tags}); it != seen.end() && it->second > 1) item.title.clear();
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
        std::vector<TemplateEngine::TransferDetails> details;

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
            details.push_back(details_of(download_root_, transfer, sources.back()));
            destinations.push_back(transfer.destination);
            folders.push_back(folder_link(download_root_, transfer));
            statuses.push_back(SharedControllerBase::status_to_string(transfer.status));
            reasons.push_back(tf::application::TransferScheduler::waits_for_space(transfer) ? transfer.error_message : "");
        }

        for (const auto* transfer : seeding)
        {
            transfer_ids.push_back(transfer->id);
            sources.push_back(SharedControllerBase::transfer_name(*transfer, scheduler_));
            details.push_back(details_of(download_root_, *transfer, sources.back()));
            destinations.push_back(transfer->destination);
            folders.push_back(folder_link(download_root_, *transfer));
            statuses.push_back("Seeding");
            reasons.push_back("");
        }

        tell_apart(details);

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
                item["downloaded_bytes"] = Json::Int64(s.downloaded_bytes);
                item["uploaded_bytes"] = Json::Int64(s.uploaded_bytes);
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
            folders, free_space, details, scheduler_ ? scheduler_->slots() : 0);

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