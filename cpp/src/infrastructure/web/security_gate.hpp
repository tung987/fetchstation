#pragma once

#include <drogon/drogon.h>
#include "shared_controller_base.hpp"

#include "../../application/authentication_service.hpp"
#include "../../domain/user.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>

namespace tf::infrastructure::web
{

// Application-wide access control, run before routing for every request.
//
// Deny by default: a route needs a session unless its exact path is listed in
// is_public_path(), an administrator if it is under /admin or /api/admin, and a
// CSRF token if its method can change state. New routes are therefore protected
// without having to opt in.
//
// Drogon middleware is not used because registerMiddleware() only makes a
// middleware available by name; it does not run unless each route lists it.
class SecurityGate
{
public:
    // https_port: where to send requests that arrive without HTTPS; 0 accepts them.
    static void install(tf::application::AuthenticationService& auth_service, int https_port = 0)
    {
        // Drogon would otherwise serve files from the working folder, downloads
        // included, as pages of this site. Everything has a controller here.
        drogon::app().setDocumentRoot("/dev/null").setFileTypes({}).setImplicitPageEnable(false);
        drogon::app().enableServerHeader(false);
        drogon::app().setCustomErrorHandler([](drogon::HttpStatusCode code, const drogon::HttpRequestPtr& request) {
            return error_page(code, request);
        });

        drogon::app().registerPreRoutingAdvice(
            [&auth_service, https_port](const drogon::HttpRequestPtr& request,
                            drogon::AdviceCallback&& respond,
                            drogon::AdviceChainCallback&& next) {
                if (auto moved = require_https(request, https_port)) respond(moved);
                else if (auto denied = check(request, auth_service)) respond(denied);
                else next();
            });

        // Post-handling, not pre-sending: Drogon shares some built-in responses
        // (such as 404) between requests, and a cookie must never be added there.
        drogon::app().registerPostHandlingAdvice(
            [](const drogon::HttpRequestPtr& request,
               const drogon::HttpResponsePtr& response) {
                for (const auto& [name, value] : kHeaders) response->addHeader(name, value);
                if (!request->attributes()->find("fs_session_restored")) return;
                response->addCookie(SharedControllerBase::session_cookie(
                    request, request->attributes()->get<std::string>("fs_session_id")));
            });
    }

    static bool is_public_path(std::string_view path)
    {
        static constexpr std::array<std::string_view, 9> paths = {
            "/health",
            "/login",
            "/api/auth/login",
            "/css/style.css",
            "/js/sse-client.js",
            "/img/logo.svg",
            "/img/icon.svg",
            "/img/icon.png",
            "/ws"  // Validates the session itself to close with code 4001
        };
        return std::find(paths.begin(), paths.end(), path) != paths.end();
    }

    // The same address with HTTPS, or nothing if the Host header is not a host
    static std::string https_address(const std::string& host, const std::string& path, int port)
    {
        const auto end = host.starts_with('[') ? host.find(']') + 1 : host.find(':');
        const auto name = host.substr(0, end);
        const bool bracketed = name.starts_with('[');
        const auto allowed = bracketed ? "0123456789abcdefABCDEF:.[]" :
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_";
        if (name.empty() || name.find_first_not_of(allowed) != std::string::npos) return "";
        return "https://" + name + (port == 443 ? "" : ":" + std::to_string(port)) +
               (path.starts_with('/') ? path : "/");
    }

    static bool is_admin_path(std::string path)
    {
        // Drogon matches routes case-insensitively, so this must as well.
        std::transform(path.begin(), path.end(), path.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (path == "/maketorrent" || path.starts_with("/api/maketorrent")) return true;  // Shares any file with the world
        return path == "/admin" || path.starts_with("/admin/") ||
               path == "/api/admin" || path.starts_with("/api/admin/");
    }

private:
    // The pages have scripts of their own in them, so the policy cannot forbid
    // those. It keeps out other sites: their scripts, frames and form targets.
    static constexpr std::array<std::pair<const char*, const char*>, 4> kHeaders{{
        {"Content-Security-Policy", "default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; "
                                    "img-src 'self' data:; object-src 'none'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'"},
        {"X-Frame-Options", "DENY"},
        {"X-Content-Type-Options", "nosniff"},
        {"Referrer-Policy", "same-origin"}}};

    // Instead of Drogon's own page, which names its version. The advice that
    // adds the headers does not run for these.
    static drogon::HttpResponsePtr error_page(drogon::HttpStatusCode code, const drogon::HttpRequestPtr& request)
    {
        const bool missing = code == drogon::k404NotFound;
        drogon::HttpResponsePtr response;
        if (request && request->path().starts_with("/api/"))
            response = refuse(code, missing ? "not found" : "the server could not answer this request");
        else
        {
            Json::Value data;
            data["heading"] = missing ? "Page not found" : "Something went wrong";
            data["text"] = missing ? "There is nothing at this address." :
                "The server could not answer this request (error " + std::to_string(static_cast<int>(code)) + ").";
            response = SharedControllerBase::create_response(TemplateEngine::base_template(
                "FetchStation - " + data["heading"].asString(), TemplateEngine::render("error", data)));
            response->setStatusCode(code);
        }
        for (const auto& [name, value] : kHeaders) response->addHeader(name, value);
        return response;
    }

    // Health checks stay on HTTP. A reverse proxy says itself that it uses HTTPS.
    static drogon::HttpResponsePtr require_https(const drogon::HttpRequestPtr& request, int https_port)
    {
        if (https_port == 0 || SharedControllerBase::is_https(request) || request->path() == "/health") return nullptr;
        const auto query = request->query();
        const auto address = https_address(request->getHeader("Host"),
            request->getOriginalPath() + (query.empty() ? "" : "?" + query), https_port);
        if (address.empty()) return refuse(drogon::k400BadRequest, "invalid Host header");
        // A write has already sent its data in the clear; repeating it would hide that.
        if (request->method() != drogon::Get && request->method() != drogon::Head)
            return refuse(drogon::k426UpgradeRequired, "use HTTPS");
        // Not permanent, as browsers would remember it after the setting is turned off.
        return drogon::HttpResponse::newRedirectionResponse(address, drogon::k307TemporaryRedirect);
    }

    // Returns the response to send when the request is refused, or nullptr.
    static drogon::HttpResponsePtr check(
        const drogon::HttpRequestPtr& request,
        tf::application::AuthenticationService& auth_service)
    {
        const std::string path = request->path();
        if (is_public_path(path)) return nullptr;

        const bool read_only = request->method() == drogon::Get ||
                               request->method() == drogon::Head ||
                               request->method() == drogon::Options;

        std::string session_id = request->getCookie("fs_session");
        auto user = session_id.empty()
            ? std::optional<tf::domain::User>{}
            : auth_service.authenticate_session(session_id);

        // Only reads can restore a session: a write needs the CSRF token of an
        // existing session, which a newly created one cannot have been given.
        if (!user && read_only)
        {
            if (const auto restored =
                    auth_service.login_with_remember_token(request->getCookie("fs_remember")))
            {
                session_id = restored->id;
                user = auth_service.authenticate_session(session_id);
                if (user) request->attributes()->insert("fs_session_restored", true);
            }
        }

        if (!user)
        {
            if (request->method() == drogon::Get && !path.starts_with("/api/") &&
                !path.ends_with(".rss"))
                return drogon::HttpResponse::newRedirectionResponse("/login");
            return refuse(drogon::k401Unauthorized, "authentication required");
        }

        const bool admin = user->role == tf::domain::UserRole::Admin;
        if (is_admin_path(path) && !admin)
            return refuse(drogon::k403Forbidden, "administrator access required");

        if (!read_only && request->getHeader("X-FS-CSRF") != derive_csrf_nonce(session_id))
            return refuse(drogon::k403Forbidden,
                          "CSRF token missing or invalid; reload the page and try again");

        static constexpr std::array<std::string_view, 3> before_password = {
            "/first-password", "/api/profile/password", "/api/auth/logout"};
        if (user->must_change_password &&
            std::find(before_password.begin(), before_password.end(), path) == before_password.end())
        {
            if (request->method() == drogon::Get && !path.starts_with("/api/") && !path.ends_with(".rss"))
                return drogon::HttpResponse::newRedirectionResponse("/first-password");
            return refuse(drogon::k403Forbidden, "choose a new password first");
        }

        request->attributes()->insert("tf_user_id", user->id);
        request->attributes()->insert("tf_user_role", std::string(admin ? "Admin" : "User"));
        request->attributes()->insert("tf_username", user->username);
        request->attributes()->insert("fs_session_id", session_id);
        return nullptr;
    }

    static drogon::HttpResponsePtr refuse(drogon::HttpStatusCode status, const char* message)
    {
        Json::Value error;
        error["error"] = message;
        return SharedControllerBase::create_json_response(error, status);
    }
};

} // namespace tf::infrastructure::web
