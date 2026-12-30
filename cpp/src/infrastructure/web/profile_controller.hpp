#pragma once

#include <drogon/HttpController.h>
#include <algorithm>
#include <vector>
#include "shared_controller_base.hpp"
#include "../../application/user_repository.hpp"
#include "../../application/transfer_repository.hpp"
#include "../../application/admin_settings.hpp"
#include "../../application/password_hasher.hpp"
#include <algorithm>
#include "../../application/transfer_profile_repository.hpp"
#include "../../application/user_cookie_repository.hpp"
#include "../../application/user_settings_repository.hpp"

namespace tf::infrastructure::web
{

class ProfileController : public drogon::HttpController<ProfileController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(ProfileController::page, "/profile", drogon::Get);
    ADD_METHOD_TO(ProfileController::first_password_page, "/first-password", drogon::Get);
    ADD_METHOD_TO(ProfileController::data, "/api/profile", drogon::Get);
    ADD_METHOD_TO(ProfileController::change_password, "/api/profile/password", drogon::Put);
    ADD_METHOD_TO(ProfileController::change_username, "/api/profile/username", drogon::Put);
    ADD_METHOD_TO(ProfileController::get_display, "/api/profile/display", drogon::Get);
    ADD_METHOD_TO(ProfileController::put_display, "/api/profile/display", drogon::Put);
    METHOD_LIST_END

    ProfileController(tf::application::UserRepository& users,
                      tf::application::TransferRepository& transfers,
                      tf::application::PasswordHasher& hasher,
                      tf::application::TransferProfileRepository* profiles = nullptr,
                      tf::application::UserCookieRepository* cookies = nullptr,
                      tf::application::UserSettingsRepository* settings = nullptr,
                      tf::application::AdminSettings* admin_settings = nullptr)
        : admin_settings_(admin_settings), users_(users), transfers_(transfers), hasher_(hasher), profiles_(profiles), cookies_(cookies), settings_(settings) {}

    void page(const drogon::HttpRequestPtr& req,
              std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(req))
        {
            SharedControllerBase::redirect_to_login(req, std::move(callback));
            return;
        }
        auto user = selected_user(req);
        if (!user)
        {
            callback(SharedControllerBase::create_json_response(error("profile not found"), drogon::k404NotFound));
            return;
        }
        const bool self = user->id == SharedControllerBase::get_user_id(req);
        const auto info = profile_data(*user);
        Json::Value data;
        data["self"] = self;
        data["username"] = user->username;
        data["role"] = info["role"];
        data["email"] = user->email;
        data["storage"] = SharedControllerBase::storage_text(*user, storage_used_);
        data["counts"] = Json::arrayValue;
        for (const auto* status : {"active", "queued", "paused", "completed", "failed"})
        {
            Json::Value row;
            row["status"] = status;
            row["count"] = info["transfer_counts"][status].asInt();
            data["counts"].append(row);
        }
        data["has_profiles"] = profiles_ != nullptr;
        data["profiles"] = Json::arrayValue;
        if (profiles_)
            for (const auto& profile : profiles_->list_by_user(user->id))
            {
                Json::Value row;
                row["id"] = profile.id;
                row["name"] = profile.name;
                row["destination"] = profile.destination;
                data["profiles"].append(row);
            }
        data["has_cookies"] = cookies_ != nullptr;
        data["cookies"] = Json::arrayValue;
        if (cookies_)
            for (const auto& cookie : cookies_->list_by_user(user->id))
            {
                Json::Value row;
                row["id"] = cookie.id;
                row["name"] = cookie.name;
                row["domain"] = cookie.domain;
                data["cookies"].append(row);
            }
        callback(SharedControllerBase::create_response(TemplateEngine::page_template(
            "Profile", TemplateEngine::render("profile", data), "profile", user->username, extract_csrf_token(req))));
    }

    void configure_storage(SharedControllerBase::StorageUsed used) { storage_used_ = std::move(used); }

    void data(const drogon::HttpRequestPtr& req,
              std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(req))
        {
            callback(SharedControllerBase::create_json_response(error("unauthorized"), drogon::k401Unauthorized));
            return;
        }
        auto user = selected_user(req);
        if (!user)
        {
            callback(SharedControllerBase::create_json_response(error("profile not found"), drogon::k404NotFound));
            return;
        }
        callback(SharedControllerBase::create_json_response(profile_data(*user)));
    }

    // Where the initial account has to go before anything else
    void first_password_page(const drogon::HttpRequestPtr& req,
                             std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        const auto user = users_.find_by_id(SharedControllerBase::get_user_id(req));
        if (!user || !user->must_change_password)
        {
            callback(drogon::HttpResponse::newRedirectionResponse("/profile"));
            return;
        }
        Json::Value data;
        data["username"] = user->username;
        data["csrf_token"] = derive_csrf_nonce(req->attributes()->get<std::string>("fs_session_id"));
        data["minimum_length"] = static_cast<Json::UInt64>(kMinimumLength);
        auto response = SharedControllerBase::create_response(TemplateEngine::base_template(
            "FetchStation - Choose a password", TemplateEngine::render("first_password", data)));
        response->addHeader("Cache-Control", "no-store");
        callback(response);
    }

    void change_password(const drogon::HttpRequestPtr& req,
                         std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(req))
        {
            callback(SharedControllerBase::create_json_response(error("unauthorized"), drogon::k401Unauthorized));
            return;
        }
        auto body = req->getJsonObject();
        auto user = users_.find_by_id(SharedControllerBase::get_user_id(req));
        // Whoever must replace the initial password has just signed in with it.
        const bool first = user && user->must_change_password;
        if (!body || (!first && !(*body)["current_password"].isString()) ||
            !(*body)["new_password"].isString() || (*body)["new_password"].asString().empty())
        {
            callback(SharedControllerBase::create_json_response(error("invalid password request"), drogon::k400BadRequest));
            return;
        }
        const auto new_password = (*body)["new_password"].asString();
        if (first && (new_password.size() < kMinimumLength || hasher_.verify(new_password, user->password_hash)))
        {
            callback(SharedControllerBase::create_json_response(
                error("choose another password with at least " + std::to_string(kMinimumLength) + " characters"),
                drogon::k400BadRequest));
            return;
        }
        if (!user || (!first && !hasher_.verify((*body)["current_password"].asString(), user->password_hash)))
        {
            callback(SharedControllerBase::create_json_response(error("incorrect current password"), drogon::k403Forbidden));
            return;
        }
        user->password_hash = hasher_.hash(new_password);
        user->must_change_password = false;
        users_.save(*user);
        // Anyone could have signed in with the initial password before.
        if (auto* sessions = SharedControllerBase::get_auth_service(); first && sessions)
            sessions->end_other_sessions(user->id, req->attributes()->get<std::string>("fs_session_id"));
        Json::Value result;
        result["success"] = true;
        callback(SharedControllerBase::create_json_response(result));
    }

    // The account keeps its id, and with it everything that belongs to it.
    void change_username(const drogon::HttpRequestPtr& req,
                         std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        const auto refuse = [&](const char* text, drogon::HttpStatusCode code) {
            callback(SharedControllerBase::create_json_response(error(text), code));
        };
        if (!SharedControllerBase::is_authenticated(req)) return refuse("unauthorized", drogon::k401Unauthorized);
        const auto body = req->getJsonObject();
        if (!body || !body->isObject() || !(*body)["username"].isString() || !(*body)["current_password"].isString())
            return refuse("username and current_password required", drogon::k400BadRequest);
        const auto username = (*body)["username"].asString();
        if (!valid_username(username))
            return refuse("Use 1 to 64 characters, without slashes and without spaces at the ends.", drogon::k400BadRequest);
        const auto user = users_.find_by_id(SharedControllerBase::get_user_id(req));
        if (!user || !hasher_.verify((*body)["current_password"].asString(), user->password_hash))
            return refuse("The current password is not right.", drogon::k403Forbidden);
        if (!users_.rename(user->id, username)) return refuse("Somebody else has that username.", drogon::k409Conflict);
        Json::Value result;
        result["username"] = username;
        callback(SharedControllerBase::create_json_response(result));
    }

    void get_display(const drogon::HttpRequestPtr& req,
                     std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(req))
        {
            callback(SharedControllerBase::create_json_response(error("unauthorized"), drogon::k401Unauthorized));
            return;
        }
        const auto id = SharedControllerBase::get_user_id(req);
        const auto settings = settings_ ? settings_->find_by_user_id(id) : std::nullopt;
        const auto defaults = settings ? tf::domain::UserSettings{} : default_display();
        const auto& s = settings ? *settings : defaults;
        Json::Value result;
        result["rows_per_page"] = s.rows_per_page;
        result["date_format"] = s.date_format;
        result["theme"] = s.theme;
        result["language"] = s.language;
        Json::Value columns(Json::arrayValue);
        std::string remaining = s.hidden_columns;
        size_t start = 0;
        while (start < remaining.size())
        {
            const auto end = remaining.find(',', start);
            columns.append(remaining.substr(start, end == std::string::npos ? end : end - start));
            if (end == std::string::npos) break;
            start = end + 1;
        }
        result["hidden_columns"] = columns;
        callback(SharedControllerBase::create_json_response(result));
    }

    // What users see until they save preferences of their own.
    tf::domain::UserSettings default_display() const
    {
        tf::domain::UserSettings result;
        if (!admin_settings_) return result;
        const int rows = admin_settings_->get("webapp")["items_per_page"].asInt();
        if (rows == 10 || rows == 25 || rows == 50 || rows == 100) result.rows_per_page = rows;
        const auto index = admin_settings_->get("index");
        for (const auto* column : {"name", "size", "progress", "speed", "peers", "status", "actions"})
        {
            const auto& visible = index["visible_columns"];
            if (std::any_of(visible.begin(), visible.end(), [&](const auto& name) { return name.asString() == column; })) continue;
            result.hidden_columns += (result.hidden_columns.empty() ? "" : ",") + std::string(column);
        }
        return result;
    }

    void put_display(const drogon::HttpRequestPtr& req,
                     std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(req))
        {
            callback(SharedControllerBase::create_json_response(error("unauthorized"), drogon::k401Unauthorized));
            return;
        }
        const auto body = req->getJsonObject();
        const auto& b = body ? *body : Json::Value();
        const int rows = b["rows_per_page"].asInt();
        const std::string date = b["date_format"].asString();
        const std::string theme = b["theme"].asString();
        const std::string language = b["language"].asString();
        const auto& columns = b["hidden_columns"];
        const std::vector<std::string> allowed = {"indicator", "select", "name", "size", "progress", "speed", "peers", "details", "status", "actions"};
        bool valid = (rows == 10 || rows == 25 || rows == 50 || rows == 100) &&
            (date == "relative" || date == "absolute" || date == "iso") &&
            (theme == "dark" || theme == "light" || theme == "auto") && language == "en" && columns.isArray();
        std::string hidden;
        if (valid) for (const auto& column : columns)
        {
            if (!column.isString() || std::find(allowed.begin(), allowed.end(), column.asString()) == allowed.end())
            { valid = false; break; }
            if (!hidden.empty()) hidden += ',';
            hidden += column.asString();
        }
        if (!valid || !settings_)
        {
            callback(SharedControllerBase::create_json_response(error("invalid display settings"), drogon::k400BadRequest));
            return;
        }
        const auto id = SharedControllerBase::get_user_id(req);
        auto settings = settings_->find_by_user_id(id).value_or(tf::domain::UserSettings{});
        settings.user_id = id;
        settings.rows_per_page = rows;
        settings.date_format = date;
        settings.hidden_columns = hidden;
        settings.theme = theme;
        settings.language = language;
        settings_->save(settings);
        Json::Value result;
        result["success"] = true;
        callback(SharedControllerBase::create_json_response(result));
    }

    SharedControllerBase::StorageUsed storage_used_;

    Json::Value profile_data(const tf::domain::User& user)
    {
        Json::Value result;
        result["username"] = user.username;
        result["role"] = user.role == tf::domain::UserRole::Admin ? "Admin" : "User";
        result["email"] = user.email;
        result["transfer_counts"]["active"] = 0;
        result["transfer_counts"]["queued"] = 0;
        result["transfer_counts"]["paused"] = 0;
        result["transfer_counts"]["completed"] = 0;
        result["transfer_counts"]["failed"] = 0;
        for (const auto& transfer : transfers_.list())
        {
            if (transfer.owner_user_id != user.id) continue;
            const char* name = nullptr;
            switch (transfer.status)
            {
                case tf::domain::TransferStatus::Running: name = "active"; break;
                case tf::domain::TransferStatus::Queued: name = "queued"; break;
                case tf::domain::TransferStatus::Paused: name = "paused"; break;
                case tf::domain::TransferStatus::Completed: name = "completed"; break;
                case tf::domain::TransferStatus::Failed: name = "failed"; break;
            }
            if (name) result["transfer_counts"][name] = result["transfer_counts"][name].asInt() + 1;
        }
        return result;
    }

private:
    // It can also be the name of a home folder.
    static bool valid_username(const std::string& name)
    {
        return !name.empty() && name.size() <= 64 && name != "." && name != ".." && name.front() != ' ' && name.back() != ' ' &&
            std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127 || c == '/' || c == '\\'; });
    }

    static constexpr std::size_t kMinimumLength = 8;  // Of the first password

    tf::application::AdminSettings* admin_settings_;
    tf::application::UserRepository& users_;
    tf::application::TransferRepository& transfers_;
    tf::application::PasswordHasher& hasher_;
    tf::application::TransferProfileRepository* profiles_;
    tf::application::UserCookieRepository* cookies_;
    tf::application::UserSettingsRepository* settings_;

    static Json::Value error(const std::string& message)
    {
        Json::Value result;
        result["error"] = message;
        return result;
    }

    std::optional<tf::domain::User> selected_user(const drogon::HttpRequestPtr& req)
    {
        const auto current = users_.find_by_id(SharedControllerBase::get_user_id(req));
        if (!current) return std::nullopt;
        const auto requested = req->getParameter("user");
        if (requested.empty() || requested == current->id) return current;
        if (current->role != tf::domain::UserRole::Admin) return std::nullopt;
        return users_.find_by_id(requested);
    }
};

} // namespace tf::infrastructure::web
