#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "../../infrastructure/persistence/sqlite_maintenance.hpp"
#include "../../domain/user.hpp"
#include <filesystem>

namespace tf::infrastructure::web
{
class MaintenanceController : public drogon::HttpController<MaintenanceController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(MaintenanceController::vacuum, "/api/admin/maintenance/vacuum", drogon::Post);
    ADD_METHOD_TO(MaintenanceController::cleanup, "/api/admin/maintenance/cleanup", drogon::Post);
    ADD_METHOD_TO(MaintenanceController::reset_stats, "/api/admin/maintenance/reset-stats", drogon::Post);
    ADD_METHOD_TO(MaintenanceController::lock, "/api/admin/maintenance/lock", drogon::Post);
    ADD_METHOD_TO(MaintenanceController::unlock, "/api/admin/maintenance/unlock", drogon::Post);
    ADD_METHOD_TO(MaintenanceController::status, "/api/admin/maintenance", drogon::Get);
    METHOD_LIST_END

    MaintenanceController(tf::infrastructure::persistence::SqliteMaintenance& maintenance,
                          std::filesystem::path upload_directory)
        : maintenance_(maintenance), upload_directory_(std::move(upload_directory)) {}

    void vacuum(const drogon::HttpRequestPtr& r, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    { perform(r, cb, [&] { maintenance_.vacuum(); }); }
    void cleanup(const drogon::HttpRequestPtr& r, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    { perform(r, cb, [&] { return maintenance_.cleanup_uploads(upload_directory_); }); }
    void reset_stats(const drogon::HttpRequestPtr& r, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    { perform(r, cb, [&] { maintenance_.reset_stats(); }); }
    void lock(const drogon::HttpRequestPtr& r, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    { perform(r, cb, [&] { maintenance_.set_locked(true); }); }
    void unlock(const drogon::HttpRequestPtr& r, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    { perform(r, cb, [&] { maintenance_.set_locked(false); }); }
    void status(const drogon::HttpRequestPtr& r, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    {
        perform(r, cb, [&] {
            Json::Value result;
            result["locked"] = maintenance_.locked();
            return result;
        });
    }

private:
    template<class F>
    void perform(const drogon::HttpRequestPtr& request,
                 const std::function<void(const drogon::HttpResponsePtr&)>& callback, F operation)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "Forbidden";
            callback(SharedControllerBase::create_json_response(error, drogon::k403Forbidden));
            return;
        }
        bool admin = false;
        auto attrs = request->attributes();
        if (attrs && attrs->find("tf_user_role"))
            admin = attrs->get<std::string>("tf_user_role") == "Admin";
        else if (auto* auth = SharedControllerBase::get_auth_service())
        {
            const auto user = auth->authenticate_session(request->getCookie("fs_session"));
            admin = user && user->role == tf::domain::UserRole::Admin;
        }
        if (!admin)
        {
            Json::Value error;
            error["error"] = "Forbidden";
            callback(SharedControllerBase::create_json_response(error, drogon::k403Forbidden));
            return;
        }
        Json::Value result;
        try
        {
            if constexpr (std::is_void_v<decltype(operation())>)
                operation();
            else if constexpr (std::is_same_v<decltype(operation()), Json::Value>)
                result = operation();
            else
                result["removed"] = static_cast<Json::UInt64>(operation());
            result["success"] = true;
            callback(SharedControllerBase::create_json_response(result));
        }
        catch (const std::exception& e)
        {
            result["error"] = e.what();
            callback(SharedControllerBase::create_json_response(result, drogon::k500InternalServerError));
        }
    }
    tf::infrastructure::persistence::SqliteMaintenance& maintenance_;
    std::filesystem::path upload_directory_;
};
}
