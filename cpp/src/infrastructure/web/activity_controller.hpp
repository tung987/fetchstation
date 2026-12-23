#pragma once

#include "shared_controller_base.hpp"
#include "../../application/activity_logger.hpp"
#include "../../application/transfer_repository.hpp"
#include "../../application/user_repository.hpp"
#include "../../domain/user.hpp"

#include <drogon/HttpController.h>
#include <algorithm>
#include <cstdlib>
#include <map>

namespace tf::infrastructure::web
{

class ActivityController : public drogon::HttpController<ActivityController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(ActivityController::page, "/activity", drogon::Get);
    ADD_METHOD_TO(ActivityController::api, "/api/activity", drogon::Get);
    ADD_METHOD_TO(ActivityController::prune, "/api/activity/prune", drogon::Post);
    METHOD_LIST_END

    ActivityController(tf::application::ActivityLogger& logger,
                       tf::application::UserRepository& users,
                       tf::application::TransferRepository* transfers = nullptr)
        : logger_(logger), users_(users), transfers_(transfers) {}

    void api(const drogon::HttpRequestPtr& request,
             std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request, callback)) return;
        const auto filter = make_filter(request);
        Json::Value body;
        body["page"] = filter.page;
        body["limit"] = filter.limit;
        body["entries"] = Json::arrayValue;
        for (const auto& entry : logger_.list(filter))
        {
            Json::Value item;
            item["id"] = Json::Int64(entry.id);
            item["user_id"] = entry.user_id;
            item["action"] = entry.action;
            item["detail"] = entry.detail;
            item["ip_address"] = entry.ip_address;
            item["created_at"] = Json::Int64(entry.created_at);
            body["entries"].append(item);
        }
        callback(SharedControllerBase::create_json_response(body));
    }

    void prune(const drogon::HttpRequestPtr& request,
               std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request, callback)) return;
        if (!is_admin(request))
        {
            Json::Value error;
            error["error"] = "admin required";
            callback(SharedControllerBase::create_json_response(error, drogon::k403Forbidden));
            return;
        }
        const auto body = request->getJsonObject();
        const int days = body && (*body)["retention_days"].isInt()
            ? (*body)["retention_days"].asInt() : 90;
        if (days <= 0)
        {
            Json::Value error;
            error["error"] = "retention_days must be positive";
            callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
            return;
        }
        Json::Value result;
        result["deleted"] = logger_.prune(days);
        callback(SharedControllerBase::create_json_response(result));
    }

    void page(const drogon::HttpRequestPtr& request,
              std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            SharedControllerBase::redirect_to_login(request, std::move(callback));
            return;
        }
        const auto filter = make_filter(request);
        Json::Value data;
        data["is_admin"] = is_admin(request);
        data["user"] = request->getParameter("user");
        data["start"] = date_value(request->getParameter("start"));
        data["end"] = date_value(request->getParameter("end"));
        data["actions"] = Json::arrayValue;
        for (const char* action : {
                 "transfer.created", "transfer.started", "transfer.paused",
                 "transfer.resumed", "transfer.cancelled", "transfer.deleted",
                 "transfer.completed", "transfer.failed",
                 "transfer.settings_changed", "transfer.uploaded",
                 "auth.login", "auth.logout", "admin.user_created",
                 "admin.user_updated", "admin.user_deleted",
                 "admin.settings_changed", "admin.rss_added", "admin.rss_deleted",
                 "admin.watchdir_added", "admin.watchdir_deleted"})
        {
            Json::Value option;
            option["name"] = action;
            option["selected"] = filter.action == action;
            data["actions"].append(option);
        }
        const auto entries = logger_.list(filter);
        data["entries"] = Json::arrayValue;
        std::map<std::string, std::string> names;
        for (const auto& entry : entries)
        {
            if (!names.contains(entry.user_id))
            {
                const auto actor = users_.find_by_id(entry.user_id);
                names[entry.user_id] = actor ? actor->username : entry.user_id;
            }
            Json::Value row;
            row["time"] = SharedControllerBase::format_time(entry.created_at);
            row["actor"] = names[entry.user_id];
            row["action"] = entry.action;
            row["detail"] = entry.detail;
            row["ip_address"] = entry.ip_address;
            // Transfers are logged by ID; show their name while they still exist.
            if (transfers_ && entry.action.starts_with("transfer."))
                if (const auto transfer = transfers_->find_by_id(entry.detail))
                {
                    row["transfer_id"] = transfer->id;
                    row["detail"] = SharedControllerBase::transfer_name(*transfer);
                }
            data["entries"].append(row);
        }
        data["action_query"] = url_encode(filter.action);
        data["user_query"] = url_encode(request->getParameter("user"));
        data["previous_page"] = filter.page - 1;  // 0 for none
        data["next_page"] = static_cast<int>(entries.size()) == filter.limit ? filter.page + 1 : 0;
        const auto user = users_.find_by_id(SharedControllerBase::get_user_id(request));
        callback(SharedControllerBase::create_response(
            SharedControllerBase::get_template_engine().page_template(
                "Activity", TemplateEngine::render("activity", data), "activity", user ? user->username : "",
                extract_csrf_token(request))));
    }

private:
    bool is_admin(const drogon::HttpRequestPtr& request) const
    {
        const auto user = users_.find_by_id(SharedControllerBase::get_user_id(request));
        return user && user->role == tf::domain::UserRole::Admin;
    }

    static std::string url_encode(const std::string& input)
    {
        constexpr char hex[] = "0123456789ABCDEF";
        std::string output;
        for (unsigned char c : input)
        {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')
                output += static_cast<char>(c);
            else
            {
                output += '%';
                output += hex[c >> 4];
                output += hex[c & 15];
            }
        }
        return output;
    }

    static std::string date_value(const std::string& value)
    {
        if (value.size() != 10 || value[4] != '-' || value[7] != '-')
            return "";
        for (std::size_t i = 0; i < value.size(); ++i)
            if (i != 4 && i != 7 && (value[i] < '0' || value[i] > '9'))
                return "";
        return value;
    }

    static std::int64_t timestamp(const std::string& value)
    {
        if (value.empty()) return 0;
        const auto date = date_value(value);
        if (!date.empty())
        {
            std::tm tm{};
            tm.tm_year = std::stoi(date.substr(0, 4)) - 1900;
            tm.tm_mon = std::stoi(date.substr(5, 2)) - 1;
            tm.tm_mday = std::stoi(date.substr(8, 2));
            return timegm(&tm);
        }
        char* end = nullptr;
        const auto seconds = std::strtoll(value.c_str(), &end, 10);
        return end && *end == '\0' && end != value.c_str() ? seconds : 0;
    }

    tf::application::ActivityFilter make_filter(const drogon::HttpRequestPtr& request) const
    {
        tf::application::ActivityFilter filter;
        filter.user_id = is_admin(request) ? request->getParameter("user")
                                           : SharedControllerBase::get_user_id(request);
        if (const auto named = users_.find_by_username(filter.user_id); named && is_admin(request))
            filter.user_id = named->id;
        filter.action = request->getParameter("action");
        filter.start = timestamp(request->getParameter("start"));
        filter.end = timestamp(request->getParameter("end"));
        if (!date_value(request->getParameter("end")).empty()) filter.end += 86399;  // Include that day
        const auto page = timestamp(request->getParameter("page"));
        const auto limit = timestamp(request->getParameter("limit"));
        if (page > 0) filter.page = static_cast<int>(std::min<std::int64_t>(page, 1000000));
        if (limit > 0) filter.limit = static_cast<int>(std::min<std::int64_t>(limit, 200));
        return filter;
    }

    static bool authorized(const drogon::HttpRequestPtr& request,
                           const std::function<void(const drogon::HttpResponsePtr&)>& callback)
    {
        if (SharedControllerBase::is_authenticated(request)) return true;
        Json::Value error;
        error["error"] = "authentication required";
        callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
        return false;
    }

    tf::application::ActivityLogger& logger_;
    tf::application::UserRepository& users_;
    tf::application::TransferRepository* transfers_;
};

} // namespace tf::infrastructure::web