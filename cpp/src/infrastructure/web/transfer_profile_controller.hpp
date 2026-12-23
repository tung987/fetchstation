#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "../../application/transfer_profile_repository.hpp"
#include "../../application/user_repository.hpp"
#include <atomic>
#include <chrono>

namespace tf::infrastructure::web
{

class TransferProfileController : public drogon::HttpController<TransferProfileController, false>
{
    using Callback = std::function<void(const drogon::HttpResponsePtr&)>;
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(TransferProfileController::list, "/api/profiles", drogon::Get);
    ADD_METHOD_TO(TransferProfileController::create, "/api/profiles", drogon::Post);
    ADD_METHOD_TO(TransferProfileController::update, "/api/profiles/{1}", drogon::Put);
    ADD_METHOD_TO(TransferProfileController::remove, "/api/profiles/{1}", drogon::Delete);
    ADD_METHOD_TO(TransferProfileController::admin_list, "/admin/users/{1}/profiles", drogon::Get);
    METHOD_LIST_END

    TransferProfileController(tf::application::TransferProfileRepository& profiles,
                              tf::application::UserRepository& users)
        : profiles_(profiles), users_(users) {}

    static Json::Value to_json(const tf::domain::TransferProfile& p)
    {
        Json::Value j;
        j["id"] = p.id;
        j["user_id"] = p.user_id;
        j["name"] = p.name;
        j["destination"] = p.destination;
        j["max_upload_rate"] = p.max_upload_rate;
        j["max_download_rate"] = p.max_download_rate;
        j["max_connections"] = p.max_connections;
        j["seed_ratio_limit"] = p.seed_ratio_limit;
        j["created_at"] = Json::Int64(p.created_at);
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
        auto admin = users_.find_by_id(SharedControllerBase::get_user_id(req));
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
            fail(cb, drogon::k400BadRequest, "invalid transfer profile");
            return;
        }
        tf::domain::TransferProfile p;
        p.user_id = SharedControllerBase::get_user_id(req);
        p.created_at = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        static std::atomic<std::uint64_t> counter{0};
        p.id = p.user_id + "-" + std::to_string(p.created_at) + "-" + std::to_string(++counter);
        apply(p, *body);
        if (!profiles_.create(p))
        {
            fail(cb, drogon::k500InternalServerError, "could not create profile");
            return;
        }
        cb(SharedControllerBase::create_json_response(to_json(p), drogon::k201Created));
    }

    void update(const drogon::HttpRequestPtr& req, Callback&& cb, std::string id)
    {
        if (!authenticated(req, cb)) return;
        auto p = profiles_.find_by_id(id);
        if (!p || p->user_id != SharedControllerBase::get_user_id(req))
        {
            fail(cb, drogon::k404NotFound, "profile not found");
            return;
        }
        auto body = req->getJsonObject();
        if (!valid(body))
        {
            fail(cb, drogon::k400BadRequest, "invalid transfer profile");
            return;
        }
        apply(*p, *body);
        if (!profiles_.update(*p))
        {
            fail(cb, drogon::k500InternalServerError, "could not update profile");
            return;
        }
        cb(SharedControllerBase::create_json_response(to_json(*p)));
    }

    void remove(const drogon::HttpRequestPtr& req, Callback&& cb, std::string id)
    {
        if (!authenticated(req, cb)) return;
        if (!profiles_.remove(id, SharedControllerBase::get_user_id(req)))
        {
            fail(cb, drogon::k404NotFound, "profile not found");
            return;
        }
        Json::Value response;
        response["success"] = true;
        cb(SharedControllerBase::create_json_response(response));
    }

private:
    tf::application::TransferProfileRepository& profiles_;
    tf::application::UserRepository& users_;

    static bool valid(const std::shared_ptr<Json::Value>& b)
    {
        return b && (*b)["name"].isString() && !(*b)["name"].asString().empty() &&
               (*b)["name"].asString().size() <= 200 &&
               (*b)["destination"].isString() &&
               (*b)["max_upload_rate"].isInt() && (*b)["max_upload_rate"].asInt() >= 0 &&
               (*b)["max_download_rate"].isInt() && (*b)["max_download_rate"].asInt() >= 0 &&
               (*b)["max_connections"].isInt() && (*b)["max_connections"].asInt() >= 0 &&
               (*b)["seed_ratio_limit"].isNumeric() && (*b)["seed_ratio_limit"].asDouble() >= 0 &&
               (*b)["seed_ratio_limit"].asDouble() <= 1000000;
    }

    static void apply(tf::domain::TransferProfile& p, const Json::Value& b)
    {
        p.name = b["name"].asString();
        p.destination = b["destination"].asString();
        p.max_upload_rate = b["max_upload_rate"].asInt();
        p.max_download_rate = b["max_download_rate"].asInt();
        p.max_connections = b["max_connections"].asInt();
        p.seed_ratio_limit = b["seed_ratio_limit"].asDouble();
    }

    static void fail(const Callback& cb, drogon::HttpStatusCode status, const std::string& message)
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
        for (const auto& p : profiles_.list_by_user(user_id)) response.append(to_json(p));
        cb(SharedControllerBase::create_json_response(response));
    }
};

} // namespace tf::infrastructure::web