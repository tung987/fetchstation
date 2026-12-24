#pragma once
#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "../persistence/sqlite_backup.hpp"
#include "../../domain/user.hpp"

namespace tf::infrastructure::web
{
class BackupController : public drogon::HttpController<BackupController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(BackupController::create, "/api/admin/backup/create", drogon::Post);
    ADD_METHOD_TO(BackupController::list, "/api/admin/backup/list", drogon::Get);
    ADD_METHOD_TO(BackupController::download, "/api/admin/backup/{1}", drogon::Get);
    ADD_METHOD_TO(BackupController::restore, "/api/admin/backup/restore", drogon::Post);
    METHOD_LIST_END

    explicit BackupController(tf::infrastructure::persistence::SqliteBackup& service)
        : service_(service) {}

    void create(const drogon::HttpRequestPtr& request,
                std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request)) return forbidden(callback);
        try
        {
            Json::Value result;
            result["filename"] = service_.create();
            result["success"] = true;
            callback(SharedControllerBase::create_json_response(result));
        }
        catch (const std::exception&) { error(callback, drogon::k500InternalServerError, "Backup creation failed"); }
    }

    void list(const drogon::HttpRequestPtr& request,
              std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request)) return forbidden(callback);
        Json::Value result;
        result["backups"] = Json::arrayValue;
        for (const auto& entry : service_.list())
        {
            Json::Value item;
            item["filename"] = entry.filename;
            item["timestamp"] = entry.filename.substr(7, 15);
            item["automatic"] = tf::infrastructure::persistence::SqliteBackup::is_automatic(entry.filename);
            item["size"] = Json::UInt64(entry.size);
            result["backups"].append(item);
        }
        callback(SharedControllerBase::create_json_response(result));
    }

    void download(const drogon::HttpRequestPtr& request,
                  std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                  std::string name)
    {
        if (!authorized(request)) return forbidden(callback);
        try
        {
            auto path = service_.download_path(name);
            auto response = drogon::HttpResponse::newFileResponse(path.string(), name,
                drogon::CT_APPLICATION_OCTET_STREAM);
            callback(response);
        }
        catch (const std::invalid_argument&) { error(callback, drogon::k400BadRequest, "Invalid backup filename"); }
        catch (const std::exception&) { error(callback, drogon::k500InternalServerError, "Download failed"); }
    }

    void restore(const drogon::HttpRequestPtr& request,
                 std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request)) return forbidden(callback);
        auto body = request->getJsonObject();
        if (!body || !(*body)["filename"].isString())
            return error(callback, drogon::k400BadRequest, "Filename required");
        try
        {
            service_.restore((*body)["filename"].asString());
            Json::Value result;
            result["success"] = true;
            callback(SharedControllerBase::create_json_response(result));
        }
        catch (const std::invalid_argument&) { error(callback, drogon::k400BadRequest, "Invalid backup filename"); }
        catch (const std::exception&) { error(callback, drogon::k500InternalServerError, "Restore failed"); }
    }

private:
    tf::infrastructure::persistence::SqliteBackup& service_;

    static bool authorized(const drogon::HttpRequestPtr& request)
    {
        if (!SharedControllerBase::is_authenticated(request)) return false;
        auto attrs = request->attributes();
        if (attrs && attrs->find("tf_user_role"))
            return attrs->get<std::string>("tf_user_role") == "Admin";
        const auto cookie = request->getCookie("fs_session");
        auto* auth = SharedControllerBase::get_auth_service();
        if (!cookie.empty() && auth)
        {
            auto user = auth->authenticate_session(cookie);
            return user && user->role == tf::domain::UserRole::Admin;
        }
        return false;
    }

    static void error(std::function<void(const drogon::HttpResponsePtr&)>& callback,
                      drogon::HttpStatusCode status, const std::string& message)
    {
        Json::Value result;
        result["error"] = message;
        callback(SharedControllerBase::create_json_response(result, status));
    }

    static void forbidden(std::function<void(const drogon::HttpResponsePtr&)>& callback)
    {
        error(callback, drogon::k403Forbidden, "Administrator access required");
    }
};
} // namespace tf::infrastructure::web
