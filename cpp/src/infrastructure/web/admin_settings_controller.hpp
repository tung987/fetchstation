#pragma once
#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "../../application/admin_settings.hpp"
#include "../../application/activity_logger.hpp"
#include "../notifier.hpp"

namespace tf::infrastructure::web
{
class AdminSettingsController : public drogon::HttpController<AdminSettingsController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(AdminSettingsController::page, "/admin/settings", drogon::Get);
    ADD_METHOD_TO(AdminSettingsController::get_category, "/api/admin/settings/{1}", drogon::Get);
    ADD_METHOD_TO(AdminSettingsController::put_category, "/api/admin/settings/{1}", drogon::Put);
    ADD_METHOD_TO(AdminSettingsController::reset_category, "/api/admin/settings/{1}", drogon::Delete);
    ADD_METHOD_TO(AdminSettingsController::test_notification, "/api/admin/notify/test", drogon::Post);
    METHOD_LIST_END

    explicit AdminSettingsController(tf::application::AdminSettings& settings,
                                     tf::application::ActivityLogger* logger = nullptr,
                                     tf::infrastructure::Notifier* notifier = nullptr)
        : notifier_(notifier), logger_(logger), settings_(settings) {}

    // Shown instead of a saved password. Sent back unchanged, it is kept.
    static constexpr const char* kHidden = "********";

    void page(const drogon::HttpRequestPtr& request,
              std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request))
        {
            SharedControllerBase::redirect_to_login(request, std::move(callback));
            return;
        }
        callback(SharedControllerBase::create_response(
            SharedControllerBase::get_template_engine().admin_settings_template(
                extract_csrf_token(request), SharedControllerBase::current_username(request))));
    }

    void get_category(const drogon::HttpRequestPtr& request,
                      std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                      std::string category)
    {
        if (!authorized(request))
        {
            callback(error(drogon::k403Forbidden));
            return;
        }
        try { callback(SharedControllerBase::create_json_response(visible(category))); }
        catch (const std::invalid_argument&) { callback(error(drogon::k404NotFound)); }
    }

    void put_category(const drogon::HttpRequestPtr& request,
                      std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                      std::string category)
    {
        if (!authorized(request))
        {
            callback(error(drogon::k403Forbidden));
            return;
        }
        const auto body = request->getJsonObject();
        Json::Value changes = body ? *body : Json::Value();
        if (changes.isObject())
            for (const auto& key : changes.getMemberNames())
                if (tf::application::AdminSettings::is_secret(key) && changes[key] == kHidden) changes.removeMember(key);
        if (!body || !settings_.update(category, changes))
        {
            callback(error(drogon::k400BadRequest));
            return;
        }
        if (logger_)
            logger_->log(SharedControllerBase::get_user_id(request),
                         "admin.settings_changed", category, request->peerAddr().toIp());
        callback(SharedControllerBase::create_json_response(visible(category)));
    }

    void reset_category(const drogon::HttpRequestPtr& request,
                        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                        std::string category)
    {
        if (!authorized(request))
        {
            callback(error(drogon::k403Forbidden));
            return;
        }
        try
        {
            settings_.get(category);
            settings_.reset(category);
            if (logger_)
                logger_->log(SharedControllerBase::get_user_id(request),
                             "admin.settings_changed", category, request->peerAddr().toIp());
            callback(SharedControllerBase::create_json_response(visible(category)));
        }
        catch (const std::invalid_argument&) { callback(error(drogon::k404NotFound)); }
    }

    // Sends a message to every service that is set up and reports each result.
    void test_notification(const drogon::HttpRequestPtr& request,
                           std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request) || !notifier_)
        {
            callback(error(drogon::k403Forbidden));
            return;
        }
        notifier_->send({"test", "Test message", "Notifications from this server work."},
            [callback = std::move(callback)](const tf::infrastructure::Notifier::Results& results) {
                Json::Value body;
                body["results"] = Json::arrayValue;
                for (const auto& [service, problem] : results)
                {
                    Json::Value entry;
                    entry["service"] = service;
                    entry["error"] = problem;
                    body["results"].append(entry);
                }
                callback(SharedControllerBase::create_json_response(body));
            });
    }

private:
    Json::Value visible(const std::string& category) const
    {
        auto values = settings_.get(category);
        for (const auto& key : values.getMemberNames())
            if (tf::application::AdminSettings::is_secret(key) && !values[key].asString().empty()) values[key] = kHidden;
        return values;
    }

    tf::infrastructure::Notifier* notifier_{};
    tf::application::ActivityLogger* logger_{};
    static bool authorized(const drogon::HttpRequestPtr& request)
    {
        if (!SharedControllerBase::is_authenticated(request)) return false;
        const auto attrs = request->attributes();
        if (attrs && attrs->find("tf_user_role"))
        {
            return attrs->get<std::string>("tf_user_role") == "Admin";
        }
        // Fallback: middleware attributes may not propagate in test environments.
        // Use the global auth service to resolve the user and check role.
        auto session_cookie = request->getCookie("fs_session");
        if (!session_cookie.empty())
        {
            auto* auth_service = SharedControllerBase::get_auth_service();
            if (auth_service)
            {
                auto user = auth_service->authenticate_session(session_cookie);
                if (user.has_value() &&
                    user->role == tf::domain::UserRole::Admin)
                {
                    return true;
                }
            }
        }
        return false;
    }

    static drogon::HttpResponsePtr error(drogon::HttpStatusCode code)
    {
        Json::Value result;
        result["error"] = "Invalid settings request";
        return SharedControllerBase::create_json_response(result, code);
    }
    tf::application::AdminSettings& settings_;
};
}