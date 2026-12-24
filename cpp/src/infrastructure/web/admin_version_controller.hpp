#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"

#include <chrono>
#include <ctime>
#include <string>

namespace tf::infrastructure::web
{

class AdminVersionController : public drogon::HttpController<AdminVersionController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(AdminVersionController::version, "/api/admin/version", drogon::Get);
    METHOD_LIST_END

    AdminVersionController()
        : started_at_(std::chrono::steady_clock::now())
    {
    }

    void version(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request))
        {
            Json::Value result;
            result["error"] = "Admin access required";
            callback(SharedControllerBase::create_json_response(
                result, drogon::k403Forbidden));
            return;
        }

        Json::Value result;
        result["name"] = "FetchStation";
        result["version"] = TemplateEngine::version;
        result["build_date"] = __DATE__ " " __TIME__;
        const auto now = std::time(nullptr);
        std::tm local{};
        ::localtime_r(&now, &local);
        char clock[64]{};
        std::strftime(clock, sizeof clock, "%A %H:%M (%Z)", &local);
        result["server_time"] = clock;
        result["uptime_seconds"] = Json::Int64(
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - started_at_).count());

        callback(SharedControllerBase::create_json_response(result));
    }

private:
    std::chrono::steady_clock::time_point started_at_;

    static bool authorized(const drogon::HttpRequestPtr& request)
    {
        if (!SharedControllerBase::is_authenticated(request))
            return false;

        const auto attrs = request->attributes();
        if (attrs && attrs->find("tf_user_role"))
            return attrs->get<std::string>("tf_user_role") == "Admin";

        const auto cookie = request->getCookie("fs_session");
        auto* auth = SharedControllerBase::get_auth_service();

        if (cookie.empty() || !auth)
            return false;

        const auto user = auth->authenticate_session(cookie);
        return user && user->role == tf::domain::UserRole::Admin;
    }
};

} // namespace tf::infrastructure::web