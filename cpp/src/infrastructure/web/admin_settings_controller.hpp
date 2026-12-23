#pragma once
#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "../../application/admin_settings.hpp"
#include "../../application/activity_logger.hpp"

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
    METHOD_LIST_END

    explicit AdminSettingsController(tf::application::AdminSettings& settings,
                                     tf::application::ActivityLogger* logger = nullptr)
        : settings_(settings), logger_(logger) {}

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
        try { callback(SharedControllerBase::create_json_response(settings_.get(category))); }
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
        if (!body || !settings_.update(category, *body))
        {
            callback(error(drogon::k400BadRequest));
            return;
        }
        if (logger_)
            logger_->log(SharedControllerBase::get_user_id(request),
                         "admin.settings_changed", category, request->peerAddr().toIp());
        callback(SharedControllerBase::create_json_response(settings_.get(category)));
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
            callback(SharedControllerBase::create_json_response(settings_.get(category)));
        }
        catch (const std::invalid_argument&) { callback(error(drogon::k404NotFound)); }
    }

private:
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