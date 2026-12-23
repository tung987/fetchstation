#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"

#include "../../application/authentication_service.hpp"
#include "../../application/activity_logger.hpp"
#include "../../application/login_limiter.hpp"
#include "../../domain/user.hpp"

#include <arpa/inet.h>
#include <algorithm>
#include <cstdint>
#include <string>

namespace tf::infrastructure::web
{

class AuthController : public drogon::HttpController<AuthController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(AuthController::login, "/api/auth/login", drogon::Post);
    ADD_METHOD_TO(AuthController::logout, "/api/auth/logout", drogon::Post);
    METHOD_LIST_END

    explicit AuthController(tf::application::AuthenticationService& auth_service,
                            tf::application::ActivityLogger* activity_logger = nullptr)
        : auth_service_(auth_service), activity_logger_(activity_logger)
    {
    }

    void login(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        auto body = request->getJsonObject();
        if (!body || !body->isMember("username") || !body->isMember("password"))
        {
            Json::Value error;
            error["error"] = "invalid request";
            callback(SharedControllerBase::create_json_response(error));
            return;
        }

        const std::string username = (*body)["username"].asString();
        const std::string password = (*body)["password"].asString();

        const auto address = limiter_address(request->peerAddr().toIp());
        if (const auto wait = limiter_.attempt(address, username); wait.count() > 0)
        {
            Json::Value error;
            error["error"] = "Too many failed attempts. Try again in " + std::to_string(wait.count()) +
                (wait.count() == 1 ? " second" : " seconds");
            auto response = SharedControllerBase::create_json_response(error, drogon::k429TooManyRequests);
            response->addHeader("Retry-After", std::to_string(wait.count()));
            callback(response);
            return;
        }

        auto session = auth_service_.login(username, password);
        if (!session.has_value())
        {
            Json::Value error;
            error["error"] = "authentication failed";
            callback(SharedControllerBase::create_json_response(error));
            return;
        }

        limiter_.succeeded(address, username);

        // Derive CSRF nonce from session ID (checked by SecurityGate)
        std::string csrf_nonce = derive_csrf_nonce(session->id);

        Json::Value response_body;
        response_body["session_id"] = session->id;
        response_body["csrf_token"] = csrf_nonce;
        if (const auto user = auth_service_.authenticate_session(session->id); user && user->must_change_password)
            response_body["password_change_required"] = true;

        auto response = SharedControllerBase::create_json_response(response_body);
        response->setStatusCode(drogon::k200OK);
        response->addCookie(SharedControllerBase::session_cookie(request, session->id));
        if (body->get("remember_me", false).asBool())
        {
            auto token = auth_service_.create_remember_token(session->user_id);
            if (token)
            {
                drogon::Cookie remember("fs_remember", *token);
                remember.setPath("/");
                remember.setHttpOnly(true);
                remember.setSameSite(drogon::Cookie::SameSite::kLax);
                remember.setSecure(SharedControllerBase::is_https(request));
                remember.setMaxAge(30 * 24 * 60 * 60);
                response->addCookie(std::move(remember));
            }
        }
        response->addHeader("X-FS-CSRF", csrf_nonce);

        if (activity_logger_)
            activity_logger_->log(session->user_id, "auth.login", username, request->peerAddr().toIp());
        callback(response);
    }

    // One IPv6 connection usually has a whole /64 network of addresses.
    static std::string limiter_address(const std::string& ip)
    {
        in6_addr address{};
        if (::inet_pton(AF_INET6, ip.c_str(), &address) != 1 || IN6_IS_ADDR_V4MAPPED(&address)) return ip;
        std::fill(address.s6_addr + 8, address.s6_addr + 16, std::uint8_t{0});
        char text[INET6_ADDRSTRLEN]{};
        ::inet_ntop(AF_INET6, &address, text, sizeof text);
        return std::string(text) + "/64";
    }

    void logout(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        auto session_cookie = request->getCookie("fs_session");
        if (session_cookie.empty())
        {
            Json::Value error;
            error["error"] = "no active session";
            callback(SharedControllerBase::create_json_response(error));
            return;
        }

        const auto user_id = SharedControllerBase::get_user_id(request);
        tf::domain::Session s;
        s.id = session_cookie;
        auth_service_.logout(s);
        auth_service_.revoke_remember_token(request->getCookie("fs_remember"));
        if (activity_logger_ && !user_id.empty())
            activity_logger_->log(user_id, "auth.logout", "", request->peerAddr().toIp());

        Json::Value response_body;
        auto response = SharedControllerBase::create_json_response(response_body);
        response->setStatusCode(drogon::k200OK);
        drogon::Cookie clear_cookie("fs_session", "");
        clear_cookie.setPath("/");
        clear_cookie.setHttpOnly(true);
        response->addCookie(std::move(clear_cookie));
        drogon::Cookie clear_remember("fs_remember", "");
        clear_remember.setPath("/");
        clear_remember.setHttpOnly(true);
        clear_remember.setMaxAge(0);
        response->addCookie(std::move(clear_remember));

        callback(response);
    }

private:
    tf::application::AuthenticationService& auth_service_;
    tf::application::ActivityLogger* activity_logger_{};
    tf::application::LoginLimiter limiter_;
};

} // namespace tf::infrastructure::web
