#pragma once

#include <drogon/HttpController.h>
#include <drogon/utils/Utilities.h>
#include "templates.hpp"
#include "../torrent_name.hpp"
#include "../../application/transfer_scheduler.hpp"
#include "../../application/authentication_service.hpp"
#include "../../application/transfer_source.hpp"
#include "../../domain/transfer.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>

namespace tf::infrastructure::web
{

// Shared controller base that provides common functionality across all controllers
class SharedControllerBase
{
public:
    // Shared template engine instance for all controllers
    static tf::infrastructure::web::TemplateEngine& get_template_engine()
    {
        static tf::infrastructure::web::TemplateEngine template_engine;
        return template_engine;
    }

    // Shared response creation function
    static drogon::HttpResponsePtr create_response(const std::string& html)
    {
        auto response = drogon::HttpResponse::newHttpResponse();
        response->setBody(html);
        response->setContentTypeString("text/html; charset=utf-8");
        return response;
    }

    // Shared authentication check: looks for tf_user_id in request attributes
    // (set by SecurityGate) or falls back to cookie-based lookup.
    static bool is_authenticated(const drogon::HttpRequestPtr& request)
    {
        auto attrs = request->attributes();
        if (attrs && attrs->find("tf_user_id"))
        {
            return true;
        }

        // Fallback: check session cookie directly against a global auth service.
        // This handles cases where middleware attributes don't propagate
        // (e.g., in test environments or when middleware order varies).
        auto session_cookie = request->getCookie("fs_session");
        if (!session_cookie.empty())
        {
            auto* auth_service = get_auth_service();
            if (auth_service)
            {
                auto user = auth_service->authenticate_session(session_cookie);
                if (user.has_value())
                {
                    // Cache the result in attributes for subsequent checks
                    request->attributes()->insert("tf_user_id", user->id);
                    return true;
                }
            }
        }

        return false;
    }

    // Shared user ID extraction function
    static std::string get_user_id(const drogon::HttpRequestPtr& request)
    {
        auto attrs = request->attributes();
        if (attrs && attrs->find("tf_user_id"))
        {
            return attrs->get<std::string>("tf_user_id");
        }

        // Fallback: try cookie-based lookup
        auto session_cookie = request->getCookie("fs_session");
        if (!session_cookie.empty())
        {
            auto* auth_service = get_auth_service();
            if (auth_service)
            {
                auto user = auth_service->authenticate_session(session_cookie);
                if (user.has_value())
                {
                    request->attributes()->insert("tf_user_id", user->id);
                    return user->id;
                }
            }
        }

        return "";
    }

    // SameSite=Lax keeps other sites from sending the session with their own
    // POSTs or WebSocket connections.
    static drogon::Cookie session_cookie(const drogon::HttpRequestPtr& request, const std::string& session_id)
    {
        drogon::Cookie cookie("fs_session", session_id);
        cookie.setPath("/");
        cookie.setHttpOnly(true);
        cookie.setSameSite(drogon::Cookie::SameSite::kLax);
        cookie.setSecure(is_https(request));
        return cookie;
    }

    // Whether the browser uses HTTPS, directly or through a reverse proxy
    static bool is_https(const drogon::HttpRequestPtr& request)
    {
        return request->isOnSecureConnection() || request->getHeader("X-Forwarded-Proto") == "https";
    }

    // Shared redirect function for unauthenticated users
    static void redirect_to_login(const drogon::HttpRequestPtr&,
                                  std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        auto response = drogon::HttpResponse::newHttpResponse();
        response->setStatusCode(drogon::k302Found);
        response->addHeader("Location", "/login");
        callback(response);
    }

    // Name of the signed-in user, for the navigation bar
    static std::string current_username(const drogon::HttpRequestPtr& request)
    {
        const auto attributes = request->attributes();
        return attributes && attributes->find("tf_username") ? attributes->get<std::string>("tf_username") : "";
    }

    // Same units as formatBytes() in the page script
    static std::string human_size(std::int64_t bytes)
    {
        static constexpr const char* units[] = {"B", "KB", "MB", "GB", "TB"};
        double value = static_cast<double>(std::max<std::int64_t>(0, bytes));
        int unit = 0;
        while (value >= 1024 && unit < 4) { value /= 1024; ++unit; }
        char text[32];
        std::snprintf(text, sizeof text, "%.*f %s", unit ? 1 : 0, value, units[unit]);
        return text;
    }

    static std::string format_time(std::int64_t unix_seconds)
    {
        if (unix_seconds <= 0) return "";
        const auto time = static_cast<std::time_t>(unix_seconds);
        std::tm utc{};
        gmtime_r(&time, &utc);
        char text[32];
        std::strftime(text, sizeof text, "%Y-%m-%d %H:%M UTC", &utc);
        return text;
    }

    // The name of what was downloaded, or one derived from the source
    static std::string transfer_name(const tf::domain::Transfer& transfer, tf::application::TransferScheduler* scheduler = nullptr)
    {
        // Links to torrents do not tell the name, but the torrent does once it is loaded.
        if (scheduler && !transfer.source.starts_with('/') &&
            tf::application::classify_source(transfer.source) == tf::application::SourceType::BitTorrent)
            if (const auto path = std::filesystem::path(scheduler->stored_path(transfer)); path.has_filename()) return path.filename().string();
        if (transfer.status == tf::domain::TransferStatus::Completed && !transfer.output_path.empty())
        {
            std::filesystem::path path(transfer.output_path);
            if (!path.has_filename()) path = path.parent_path();
            if (path.has_filename()) return path.filename().string();
        }
        return display_name(transfer.source);
    }

    // How much a user stores, such as "1.5 GB of 50 GB".
    using StorageUsed = std::function<std::int64_t(const std::string& user_id)>;
    static std::string storage_text(const tf::domain::User& user, const StorageUsed& used)
    {
        if (!used) return {};
        char text[64];
        const double gigabytes = static_cast<double>(used(user.id)) / (1024.0 * 1024 * 1024);
        if (user.storage_limit_gb > 0) std::snprintf(text, sizeof text, "%.1f GB of %d GB", gigabytes, user.storage_limit_gb);
        else std::snprintf(text, sizeof text, "%.1f GB", gigabytes);
        return text;
    }

    // Derive a human-friendly display name from a source URL/magnet/path
    static std::string display_name(const std::string& source)
    {
        // Magnet links: try to extract dn= (display name) parameter
        if (source.size() > 7 && source.compare(0, 7, "magnet:") == 0)
        {
            auto pos = source.find("&dn=");
            if (pos == std::string::npos) pos = source.find("?dn=");
            if (pos != std::string::npos)
            {
                auto start = pos + 4;  // skip "&dn=" or "?dn="
                auto end = source.find('&', start);
                std::string name = (end != std::string::npos)
                    ? source.substr(start, end - start)
                    : source.substr(start);
                if (!name.empty()) return drogon::utils::urlDecode(name);
            }
            // Fallback: show short hash
            auto xt_pos = source.find("btih:");
            if (xt_pos != std::string::npos)
            {
                auto hash_start = xt_pos + 5;
                auto hash_end = source.find('&', hash_start);
                std::string hash = (hash_end != std::string::npos)
                    ? source.substr(hash_start, hash_end - hash_start)
                    : source.substr(hash_start);
                if (hash.size() > 16) hash = hash.substr(0, 16);
                return "BT: " + hash;
            }
            return "Magnet link";
        }

        // eD2k links
        if (source.size() > 5 && source.compare(0, 5, "ed2k:") == 0)
        {
            // ed2k://|file|name|size|hash|/
            const auto kind = source.find('|');
            const auto start = kind == std::string::npos ? kind : source.find('|', kind + 1);
            const auto end = start == std::string::npos ? start : source.find('|', start + 1);
            if (end != std::string::npos && end > start + 1)
                return drogon::utils::urlDecode(source.substr(start + 1, end - start - 1));
            return "eD2k link";
        }

        if (source.starts_with('/') && source.ends_with(".nzb")) return tf::application::nzb_title(source);

        if (source.starts_with('/') && source.ends_with(".torrent"))
            if (const auto name = tf::infrastructure::torrent_name(source); !name.empty()) return name;

        // File paths: show basename
        if (source.size() > 0 && source[0] == '/')
        {
            auto pos = source.rfind('/');
            if (pos != std::string::npos && pos + 1 < source.size())
                return source.substr(pos + 1);
            return source;
        }

        // YouTube URLs: show the video ID
        if (tf::application::classify_source(source) == tf::application::SourceType::YouTube)
            for (const std::string marker : {"?v=", "&v=", "youtu.be/", "/shorts/", "/embed/", "/live/"})
                if (const auto pos = source.find(marker); pos != std::string::npos)
                {
                    const auto start = pos + marker.size();
                    const auto video = source.substr(start, source.find_first_of("?&/#", start) - start);
                    if (!video.empty()) return "YouTube: " + video;
                }

        // HTTP/HTTPS URLs: show the last path component
        auto slash_pos = source.rfind('/');
        if (slash_pos != std::string::npos && slash_pos + 1 < source.size())
        {
            std::string name = source.substr(slash_pos + 1);
            // Strip query string
            auto qpos = name.find('?');
            if (qpos != std::string::npos) name = name.substr(0, qpos);
            if (!name.empty()) return name;
        }

        // Fallback: truncate to 60 chars
        if (source.size() > 60)
        {
            std::size_t end = 57;
            while (end > 0 && (static_cast<unsigned char>(source[end]) & 0xC0) == 0x80) --end;  // Whole characters only
            return source.substr(0, end) + "...";
        }
        return source;
    }

    // Shared status conversion function
    static const char* status_to_string(tf::domain::TransferStatus status)
    {
        switch (status)
        {
            case tf::domain::TransferStatus::Queued: return "Queued";
            case tf::domain::TransferStatus::Running: return "Running";
            case tf::domain::TransferStatus::Paused: return "Paused";
            case tf::domain::TransferStatus::Completed: return "Completed";
            case tf::domain::TransferStatus::Failed: return "Failed";
            default: return "Unknown";
        }
    }

    // Shared JSON response creation function
    static drogon::HttpResponsePtr create_json_response(const Json::Value& json_value)
    {
        return drogon::HttpResponse::newHttpJsonResponse(json_value);
    }

    // Shared JSON response creation with status code
    static drogon::HttpResponsePtr create_json_response(const Json::Value& json_value,
                                                         drogon::HttpStatusCode status)
    {
        auto response = drogon::HttpResponse::newHttpJsonResponse(json_value);
        response->setStatusCode(status);
        return response;
    }

    // Global auth service pointer for fallback authentication.
    // Set during application startup in main.cpp or test fixture setup.
    static void set_auth_service(tf::application::AuthenticationService* service)
    {
        get_auth_service_ptr() = service;
    }

    static tf::application::AuthenticationService*& get_auth_service_ptr()
    {
        static tf::application::AuthenticationService* ptr = nullptr;
        return ptr;
    }

    static tf::application::AuthenticationService* get_auth_service()
    {
        return get_auth_service_ptr();
    }
};

// Derive the CSRF token for a session. The hash is one-way, so the token, which
// is embedded in pages, reveals nothing about the HttpOnly session cookie.
inline std::string derive_csrf_nonce(const std::string& session_id)
{
    return "csrf:" + drogon::utils::getSha256("tf-csrf:" + session_id);
}

// CSRF token for the request's session, for embedding in the page.
inline std::string extract_csrf_token(const drogon::HttpRequestPtr& request)
{
    // SecurityGate records the session it accepted. This differs from the
    // cookie when a remember-me token has just created a new session.
    const auto attributes = request->attributes();
    const auto session_id = attributes && attributes->find("fs_session_id")
        ? attributes->get<std::string>("fs_session_id")
        : request->getCookie("fs_session");
    return session_id.empty() ? "" : derive_csrf_nonce(session_id);
}

} // namespace tf::infrastructure::web
