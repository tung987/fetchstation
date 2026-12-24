#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "admin_controller.hpp"
#include "../../application/user_repository.hpp"
#include "../rss_downloader.hpp"
#include "../watch_directory_manager.hpp"

namespace tf::infrastructure::web
{

class AdminHtmlController : public drogon::HttpController<AdminHtmlController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(AdminHtmlController::admin_page, "/admin", drogon::Get);
    METHOD_LIST_END

    AdminHtmlController(tf::application::UserRepository& user_repo,
                        tf::infrastructure::RssDownloader* rss_downloader = nullptr,
                        tf::infrastructure::WatchDirectoryManager* watch_dir_manager = nullptr,
                        ProtocolList protocols = default_protocols())
        : user_repo_(user_repo),
          rss_downloader_(rss_downloader),
          watch_dir_manager_(watch_dir_manager),
          protocols_(std::move(protocols))
    {
    }

    void configure_storage(SharedControllerBase::StorageUsed used) { storage_used_ = std::move(used); }

    void admin_page(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            SharedControllerBase::redirect_to_login(request, std::move(callback));
            return;
        }

        Json::Value users(Json::arrayValue);
        for (const auto& user : user_repo_.list_all())
        {
            Json::Value entry;
            entry["id"] = user.id;
            entry["username"] = user.username;
            entry["email"] = user.email;
            entry["role"] = user.role == tf::domain::UserRole::Admin ? "Admin" : "User";
            entry["storage_limit_gb"] = user.storage_limit_gb;
            entry["storage"] = SharedControllerBase::storage_text(user, storage_used_);
            users.append(entry);
        }

        Json::Value protocols(Json::arrayValue);
        for (const auto& [name, enabled] : protocols_)
        {
            Json::Value entry;
            entry["name"] = name;
            entry["enabled"] = enabled;
            protocols.append(entry);
        }

        Json::Value rss(Json::arrayValue);
        if (rss_downloader_)
        {
            for (const auto& url : rss_downloader_->get_monitored_feeds())
            {
                Json::Value entry;
                entry["url"] = url;
                rss.append(entry);
            }
        }

        Json::Value watch(Json::arrayValue);
        if (watch_dir_manager_)
        {
            for (const auto& path : watch_dir_manager_->get_monitored_directories())
            {
                Json::Value entry;
                entry["path"] = path;
                watch.append(entry);
            }
        }

        const std::string csrf_token = extract_csrf_token(request);

        Json::StreamWriterBuilder writer;
        const auto html = SharedControllerBase::get_template_engine().admin_template(
            Json::writeString(writer, users),
            Json::writeString(writer, protocols),
            Json::writeString(writer, rss),
            Json::writeString(writer, watch),
            csrf_token, SharedControllerBase::current_username(request));

        callback(SharedControllerBase::create_response(html));
    }

private:
    tf::application::UserRepository& user_repo_;
    tf::infrastructure::RssDownloader* rss_downloader_;
    tf::infrastructure::WatchDirectoryManager* watch_dir_manager_;
    ProtocolList protocols_;
    SharedControllerBase::StorageUsed storage_used_;
};

} // namespace tf::infrastructure::web