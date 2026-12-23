#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "../../infrastructure/persistence/sqlite_link_repository.hpp"

#include <chrono>
#include <string>

namespace tf::infrastructure::web
{

class AdminLinksController : public drogon::HttpController<AdminLinksController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(AdminLinksController::list, "/api/admin/links", drogon::Get);
    ADD_METHOD_TO(AdminLinksController::create, "/api/admin/links", drogon::Post);
    ADD_METHOD_TO(AdminLinksController::update, "/api/admin/links/{1}", drogon::Put);
    ADD_METHOD_TO(AdminLinksController::remove, "/api/admin/links/{1}", drogon::Delete);
    METHOD_LIST_END

    explicit AdminLinksController(tf::infrastructure::persistence::SqliteLinkRepository& repository)
        : repository_(repository) {}

    void list(const drogon::HttpRequestPtr& request,
              std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request)) { callback(error(drogon::k403Forbidden)); return; }
        Json::Value result(Json::arrayValue);
        for (const auto& link : repository_.list())
            result.append(to_json(link));
        callback(SharedControllerBase::create_json_response(result));
    }

    void create(const drogon::HttpRequestPtr& request,
                std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request)) { callback(error(drogon::k403Forbidden)); return; }
        const auto body = request->getJsonObject();
        if (!body || !valid(*body))
        {
            callback(error(drogon::k400BadRequest));
            return;
        }

        auto link = parse(*body);
        if (link.id.empty())
            link.id = drogon::utils::getUuid();
        if (!repository_.create(link))
        {
            callback(error(drogon::k409Conflict));
            return;
        }
        callback(SharedControllerBase::create_json_response(to_json(link),
                                                              drogon::k201Created));
    }

    void update(const drogon::HttpRequestPtr& request,
                std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                std::string id)
    {
        if (!authorized(request)) { callback(error(drogon::k403Forbidden)); return; }
        const auto body = request->getJsonObject();
        if (!body || !valid(*body))
        {
            callback(error(drogon::k400BadRequest));
            return;
        }

        auto link = parse(*body);
        link.id = std::move(id);
        if (!repository_.update(link))
        {
            callback(error(drogon::k404NotFound));
            return;
        }
        callback(SharedControllerBase::create_json_response(to_json(link)));
    }

    void remove(const drogon::HttpRequestPtr& request,
                std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                std::string id)
    {
        if (!authorized(request)) { callback(error(drogon::k403Forbidden)); return; }
        if (!repository_.remove(id))
        {
            callback(error(drogon::k404NotFound));
            return;
        }
        Json::Value result;
        result["deleted"] = true;
        callback(SharedControllerBase::create_json_response(result));
    }

private:
    tf::infrastructure::persistence::SqliteLinkRepository& repository_;

    static bool authorized(const drogon::HttpRequestPtr& request)
    {
        if (!SharedControllerBase::is_authenticated(request)) return false;
        const auto attrs = request->attributes();
        if (attrs && attrs->find("tf_user_role"))
            return attrs->get<std::string>("tf_user_role") == "Admin";

        const auto cookie = request->getCookie("fs_session");
        auto* auth = SharedControllerBase::get_auth_service();
        if (cookie.empty() || !auth) return false;
        const auto user = auth->authenticate_session(cookie);
        return user && user->role == tf::domain::UserRole::Admin;
    }

    static bool valid(const Json::Value& body)
    {
        if (!body.isObject() || !body.isMember("url") || !body["url"].isString() ||
            !body.isMember("name") || !body["name"].isString())
            return false;

        const auto url = body["url"].asString();
        if (url.size() > 2048 || url.find_first_of(" \t\r\n") != std::string::npos ||
            !(url.starts_with("https://") || url.starts_with("http://")) ||
            url.find("://") + 3 >= url.size() ||
            body["name"].asString().empty() || body["name"].asString().size() > 255)
            return false;

        return (!body.isMember("sort_order") || body["sort_order"].isInt()) &&
               (!body.isMember("id") || (body["id"].isString() &&
                  body["id"].asString().size() <= 128));
    }

    static tf::infrastructure::persistence::Link parse(const Json::Value& body)
    {
        return {body.get("id", "").asString(),
                body["url"].asString(),
                body["name"].asString(),
                body.get("sort_order", 0).asInt()};
    }

    static Json::Value to_json(const tf::infrastructure::persistence::Link& link)
    {
        Json::Value result;
        result["id"] = link.id;
        result["url"] = link.url;
        result["name"] = link.name;
        result["sort_order"] = link.sort_order;
        return result;
    }

    static drogon::HttpResponsePtr error(drogon::HttpStatusCode code)
    {
        Json::Value result;
        result["error"] = "Invalid links request";
        return SharedControllerBase::create_json_response(result, code);
    }
};

} // namespace tf::infrastructure::web