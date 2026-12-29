#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "../../application/user_repository.hpp"
#include "../../application/activity_logger.hpp"
#include "../../application/password_hasher.hpp"
#include <atomic>
#include <filesystem>
#include <utility>
#include <vector>
#include "../../application/user_settings_repository.hpp"
#include "../../application/rss_downloader.hpp"
#include "../../application/watch_directory_manager.hpp"
#include "../../domain/user.hpp"
#include "../../domain/user_settings.hpp"

namespace tf::infrastructure::web
{

// Protocol names and whether each is enabled in the configuration.
using ProtocolList = std::vector<std::pair<std::string, bool>>;

inline ProtocolList default_protocols()
{
    return {{"BitTorrent", true}, {"HTTP/HTTPS", true}, {"FTP/SFTP/SCP", true}, {"YouTube", true}, {"eD2k", true}, {"Usenet", true}};
}

// Admin controller for user management, settings, protocols, RSS feeds,
// and watch directories.
class AdminController : public drogon::HttpController<AdminController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(AdminController::user_list, "/admin/users", drogon::Get);
    ADD_METHOD_TO(AdminController::add_user, "/admin/users", drogon::Post);
    ADD_METHOD_TO(AdminController::edit_user, "/admin/users/{1}", drogon::Put);
    ADD_METHOD_TO(AdminController::remove_user, "/admin/users/{1}", drogon::Delete);
    ADD_METHOD_TO(AdminController::user_settings, "/admin/user-settings", drogon::Get);
    ADD_METHOD_TO(AdminController::protocol_config, "/admin/protocols", drogon::Get);
    ADD_METHOD_TO(AdminController::rss_feeds, "/admin/rss", drogon::Get);
    ADD_METHOD_TO(AdminController::add_rss_feed, "/admin/rss", drogon::Post);
    ADD_METHOD_TO(AdminController::remove_rss_feed, "/admin/rss?url={1}", drogon::Delete);
    ADD_METHOD_TO(AdminController::watch_directories, "/admin/watch-dirs", drogon::Get);
    ADD_METHOD_TO(AdminController::add_watch_directory, "/admin/watch-dirs", drogon::Post);
    ADD_METHOD_TO(AdminController::remove_watch_directory, "/admin/watch-dirs?path={1}", drogon::Delete);
    METHOD_LIST_END

    AdminController(tf::application::UserRepository& user_repo,
                    tf::application::UserSettingsRepository& settings_repo,
                    tf::application::PasswordHasher& hasher,
                    tf::application::RssDownloader* rss = nullptr,
                    tf::application::WatchDirectoryManager* watch = nullptr,
                    tf::application::ActivityLogger* activity_logger = nullptr,
                    ProtocolList protocols = default_protocols())
        : protocols_(std::move(protocols)),
          user_repo_(user_repo),
          activity_logger_(activity_logger),
          settings_repo_(settings_repo),
          hasher_(hasher),
          rss_(rss),
          watch_(watch)
    {
    }

    void user_list(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        auto users = user_repo_.list_all();

        Json::Value response_body;
        response_body["users"] = Json::Value(Json::arrayValue);

        for (const auto& user : users)
        {
            Json::Value user_json;
            user_json["id"] = user.id;
            user_json["username"] = user.username;
            user_json["email"] = user.email;
            user_json["role"] = static_cast<int>(user.role);
            user_json["storage_limit_gb"] = user.storage_limit_gb;
            response_body["users"].append(user_json);
        }

        callback(SharedControllerBase::create_json_response(response_body));
    }

    void add_user(const drogon::HttpRequestPtr& request,
                  std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        auto body = request->getJsonObject();
        if (!body || !(*body)["username"].isString() || !(*body)["password"].isString()
            || !(*body)["role"].isString() || (*body)["username"].asString().empty()
            || (*body)["password"].asString().empty()
            || !valid_role((*body)["role"].asString()) || !valid_limit(*body))
        {
            callback(error_response("Invalid username, password or role", drogon::k400BadRequest));
            return;
        }
        const auto username = (*body)["username"].asString();
        if (user_repo_.find_by_username(username))
        {
            callback(error_response("Username already exists", drogon::k409Conflict));
            return;
        }
        static std::atomic<unsigned long long> sequence{0};
        tf::domain::User user;
        user.id = drogon::utils::getUuid() + "-" + std::to_string(sequence++);
        user.username = username;
        user.password_hash = hasher_.hash((*body)["password"].asString());
        user.role = (*body)["role"].asString() == "Admin"
                        ? tf::domain::UserRole::Admin : tf::domain::UserRole::User;
        user.storage_limit_gb = body->get("storage_limit_gb", 0).asInt();
        if (!user_repo_.create(user))
        {
            callback(error_response("Could not create user", drogon::k409Conflict));
            return;
        }
        Json::Value result;
        result["id"] = user.id;
        result["username"] = user.username;
        log_action(request, "admin.user_created", user.id);
        callback(SharedControllerBase::create_json_response(result, drogon::k201Created));
    }

    void edit_user(const drogon::HttpRequestPtr& request,
                   std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                   std::string id)
    {
        auto body = request->getJsonObject();
        if (!body || !(*body)["email"].isString() || !(*body)["role"].isString()
            || !valid_role((*body)["role"].asString()) || !valid_limit(*body))
        {
            callback(error_response("Invalid email, role or storage limit", drogon::k400BadRequest));
            return;
        }
        if (!user_repo_.update(id, (*body)["email"].asString(), (*body)["role"].asString()))
        {
            callback(error_response("User not found", drogon::k404NotFound));
            return;
        }
        if (body->isMember("storage_limit_gb")) user_repo_.set_storage_limit(id, (*body)["storage_limit_gb"].asInt());
        Json::Value result;
        result["status"] = "updated";
        log_action(request, "admin.user_updated", id);
        callback(SharedControllerBase::create_json_response(result));
    }

    void remove_user(const drogon::HttpRequestPtr& request,
                     std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                     std::string id)
    {
        if (!user_repo_.delete_user(id))
        {
            callback(error_response("User not found", drogon::k404NotFound));
            return;
        }
        Json::Value result;
        result["status"] = "deleted";
        log_action(request, "admin.user_deleted", id);
        callback(SharedControllerBase::create_json_response(result));
    }

    void user_settings(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        auto users = user_repo_.list_all();

        Json::Value response_body;
        response_body["settings"] = Json::Value(Json::arrayValue);

        for (const auto& user : users)
        {
            auto settings = settings_repo_.find_by_user_id(user.id);
            if (settings.has_value())
            {
                Json::Value setting_json;
                setting_json["user_id"] = settings->user_id;
                setting_json["max_bandwidth_kb_per_sec"] = settings->max_bandwidth_kb_per_sec;
                setting_json["auto_download_enabled"] = settings->auto_download_enabled;
                setting_json["download_directory"] = settings->download_directory;
                response_body["settings"].append(setting_json);
            }
        }

        callback(SharedControllerBase::create_json_response(response_body));
    }

    void protocol_config(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        Json::Value response_body;
        response_body["protocols"] = Json::Value(Json::arrayValue);

        for (const auto& [name, enabled] : protocols_)
            response_body["protocols"].append(make_protocol(name, enabled));

        callback(SharedControllerBase::create_json_response(response_body));
    }

    // GET /admin/rss — list monitored feeds
    void rss_feeds(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        Json::Value response_body;
        response_body["feeds"] = Json::Value(Json::arrayValue);

        if (rss_)
        {
            auto feeds = rss_->get_monitored_feeds();
            for (const auto& feed : feeds)
            {
                response_body["feeds"].append(feed);
            }
        }

        callback(SharedControllerBase::create_json_response(response_body));
    }

    // POST /admin/rss — add a feed
    void add_rss_feed(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        auto body = request->getJsonObject();
        if (!body || !body->isMember("url"))
        {
            Json::Value error;
            error["error"] = "missing 'url' field";
            callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
            return;
        }

        std::string url = (*body)["url"].asString();
        if (!url.starts_with("http://") && !url.starts_with("https://"))
        {
            callback(error_response("Feed address must start with http:// or https://", drogon::k400BadRequest));
            return;
        }

        if (rss_)
        {
            rss_->add_feed(url);
        }

        Json::Value response_body;
        response_body["url"] = url;
        response_body["status"] = "added";
        log_action(request, "admin.rss_added", url);

        callback(SharedControllerBase::create_json_response(response_body, drogon::k201Created));
    }

    // DELETE /admin/rss?url= — remove a feed. Not part of the path: its slashes would not match.
    void remove_rss_feed(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::string url)
    {
        if (rss_)
        {
            rss_->remove_feed(url);
        }

        Json::Value response_body;
        response_body["url"] = url;
        response_body["status"] = "removed";
        log_action(request, "admin.rss_deleted", url);

        callback(SharedControllerBase::create_json_response(response_body));
    }

    // GET /admin/watch-dirs — list monitored directories
    void watch_directories(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        Json::Value response_body;
        response_body["directories"] = Json::Value(Json::arrayValue);

        if (watch_)
        {
            auto dirs = watch_->get_monitored_directories();
            for (const auto& dir : dirs)
            {
                response_body["directories"].append(dir);
            }
        }

        callback(SharedControllerBase::create_json_response(response_body));
    }

    // POST /admin/watch-dirs — add a watch directory
    void add_watch_directory(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        auto body = request->getJsonObject();
        if (!body || !body->isMember("path"))
        {
            Json::Value error;
            error["error"] = "missing 'path' field";
            callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
            return;
        }

        std::string path = (*body)["path"].asString();
        std::error_code ignored;
        if (!path.starts_with('/') || !std::filesystem::is_directory(path, ignored))
        {
            callback(error_response("Not an existing directory", drogon::k400BadRequest));
            return;
        }

        if (watch_)
        {
            watch_->add_watch_directory(path);
        }

        Json::Value response_body;
        response_body["path"] = path;
        response_body["status"] = "added";
        log_action(request, "admin.watchdir_added", path);

        callback(SharedControllerBase::create_json_response(response_body, drogon::k201Created));
    }

    // DELETE /admin/watch-dirs?path= — remove a watch directory
    void remove_watch_directory(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::string path)
    {
        if (watch_)
        {
            watch_->remove_watch_directory(path);
        }

        Json::Value response_body;
        response_body["path"] = path;
        response_body["status"] = "removed";
        log_action(request, "admin.watchdir_deleted", path);

        callback(SharedControllerBase::create_json_response(response_body));
    }

private:
    void log_action(const drogon::HttpRequestPtr& request, const std::string& action,
                    const std::string& detail)
    {
        if (activity_logger_)
            activity_logger_->log(SharedControllerBase::get_user_id(request), action,
                                  detail, request->peerAddr().toIp());
    }
    ProtocolList protocols_;
    tf::application::ActivityLogger* activity_logger_{};
    tf::application::UserRepository& user_repo_;
    tf::application::UserSettingsRepository& settings_repo_;
    tf::application::PasswordHasher& hasher_;

    static bool valid_limit(const Json::Value& body)
    {
        if (!body.isMember("storage_limit_gb")) return true;
        const auto& limit = body["storage_limit_gb"];
        return limit.isInt() && limit.asInt() >= 0 && limit.asInt() <= 1000000;
    }

    static bool valid_role(const std::string& role) { return role == "User" || role == "Admin"; }

    static drogon::HttpResponsePtr error_response(const std::string& message, drogon::HttpStatusCode code)
    {
        Json::Value body;
        body["error"] = message;
        return SharedControllerBase::create_json_response(body, code);
    }

    tf::application::RssDownloader* rss_;
    tf::application::WatchDirectoryManager* watch_;

    static Json::Value make_protocol(const std::string& name, bool enabled)
    {
        Json::Value protocol;
        protocol["name"] = name;
        protocol["enabled"] = enabled;
        return protocol;
    }
};

} // namespace tf::infrastructure::web