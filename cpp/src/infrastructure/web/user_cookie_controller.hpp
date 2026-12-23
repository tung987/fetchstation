#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "../../application/user_cookie_repository.hpp"
#include "../../application/user_repository.hpp"
#include <atomic>
#include <chrono>

namespace tf::infrastructure::web
{

class UserCookieController : public drogon::HttpController<UserCookieController, false>
{
    using Callback = std::function<void(const drogon::HttpResponsePtr&)>;

public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(UserCookieController::list, "/api/cookies", drogon::Get);
    ADD_METHOD_TO(UserCookieController::create, "/api/cookies", drogon::Post);
    ADD_METHOD_TO(UserCookieController::update, "/api/cookies/{1}", drogon::Put);
    ADD_METHOD_TO(UserCookieController::remove, "/api/cookies/{1}", drogon::Delete);
    ADD_METHOD_TO(UserCookieController::admin_list, "/admin/users/{1}/cookies", drogon::Get);
    METHOD_LIST_END

    UserCookieController(tf::application::UserCookieRepository& cookies,
                         tf::application::UserRepository& users)
        : cookies_(cookies), users_(users) {}

    static Json::Value to_json(const tf::domain::UserCookie& c)
    {
        Json::Value j;
        j["id"] = c.id;
        j["user_id"] = c.user_id;
        j["name"] = c.name;
        j["value"] = c.value;
        j["domain"] = c.domain;
        j["created_at"] = Json::Int64(c.created_at);
        return j;
    }

    void list(const drogon::HttpRequestPtr& req, Callback&& cb)
    {
        if (!authenticated(req, cb)) return;
        respond_list(SharedControllerBase::get_user_id(req), cb);
    }

    void admin_list(const drogon::HttpRequestPtr& req, Callback&& cb, std::string user_id)
    {
        if (!authenticated(req, cb)) return;
        const auto admin = users_.find_by_id(SharedControllerBase::get_user_id(req));
        if (!admin || admin->role != tf::domain::UserRole::Admin)
        {
            fail(cb, drogon::k403Forbidden, "administrator required");
            return;
        }
        if (!users_.find_by_id(user_id))
        {
            fail(cb, drogon::k404NotFound, "user not found");
            return;
        }
        respond_list(user_id, cb);
    }

    void create(const drogon::HttpRequestPtr& req, Callback&& cb)
    {
        if (!authenticated(req, cb)) return;
        auto body = req->getJsonObject();
        if (!valid(body))
        {
            fail(cb, drogon::k400BadRequest, "invalid cookie");
            return;
        }
        tf::domain::UserCookie c;
        c.user_id = SharedControllerBase::get_user_id(req);
        c.created_at = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        static std::atomic<std::uint64_t> counter{0};
        c.id = c.user_id + "-" + std::to_string(c.created_at) + "-" + std::to_string(++counter);
        apply(c, *body);
        if (!cookies_.create(c))
        {
            fail(cb, drogon::k500InternalServerError, "could not create cookie");
            return;
        }
        cb(SharedControllerBase::create_json_response(to_json(c), drogon::k201Created));
    }

    void update(const drogon::HttpRequestPtr& req, Callback&& cb, std::string id)
    {
        if (!authenticated(req, cb)) return;
        auto c = cookies_.find_by_id(id);
        if (!c || c->user_id != SharedControllerBase::get_user_id(req))
        {
            fail(cb, drogon::k404NotFound, "cookie not found");
            return;
        }
        auto body = req->getJsonObject();
        if (!valid(body))
        {
            fail(cb, drogon::k400BadRequest, "invalid cookie");
            return;
        }
        apply(*c, *body);
        if (!cookies_.update(*c))
        {
            fail(cb, drogon::k500InternalServerError, "could not update cookie");
            return;
        }
        cb(SharedControllerBase::create_json_response(to_json(*c)));
    }

    void remove(const drogon::HttpRequestPtr& req, Callback&& cb, std::string id)
    {
        if (!authenticated(req, cb)) return;
        if (!cookies_.remove(id, SharedControllerBase::get_user_id(req)))
        {
            fail(cb, drogon::k404NotFound, "cookie not found");
            return;
        }
        Json::Value response;
        response["success"] = true;
        cb(SharedControllerBase::create_json_response(response));
    }

private:
    tf::application::UserCookieRepository& cookies_;
    tf::application::UserRepository& users_;

    static bool valid(const std::shared_ptr<Json::Value>& b)
    {
        if (!b || !(*b)["name"].isString() ||
            !(*b)["value"].isString() || !(*b)["domain"].isString())
            return false;

        const auto name = (*b)["name"].asString();
        const auto value = (*b)["value"].asString();
        const auto domain = (*b)["domain"].asString();

        return !name.empty() && name.size() <= 200 &&
               value.size() <= 8192 &&
               !domain.empty() && domain.size() <= 253 &&
               domain.front() != '-' && domain.back() != '.' &&
               domain != "." &&
               domain.find("..") == std::string::npos &&
               name.find_first_of("=;\r\n\t ") == std::string::npos &&
               value.find_first_of(";\r\n") == std::string::npos &&
               domain.find_first_not_of(
                   "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")
                   == std::string::npos;
    }

    static void apply(tf::domain::UserCookie& c, const Json::Value& b)
    {
        c.name = b["name"].asString();
        c.value = b["value"].asString();
        c.domain = b["domain"].asString();
    }

    static void fail(const Callback& cb, drogon::HttpStatusCode status,
                     const std::string& message)
    {
        Json::Value j;
        j["error"] = message;
        cb(SharedControllerBase::create_json_response(j, status));
    }

    static bool authenticated(const drogon::HttpRequestPtr& req, const Callback& cb)
    {
        if (SharedControllerBase::is_authenticated(req)) return true;
        fail(cb, drogon::k401Unauthorized, "authentication required");
        return false;
    }

    void respond_list(const std::string& user_id, const Callback& cb)
    {
        Json::Value response(Json::arrayValue);
        for (const auto& c : cookies_.list_by_user(user_id))
            response.append(to_json(c));
        cb(SharedControllerBase::create_json_response(response));
    }
};

} // namespace tf::infrastructure::web
