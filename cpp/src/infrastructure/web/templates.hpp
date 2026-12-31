#pragma once

#include "html_templates.hpp"
#include "../../application/transfer_source.hpp"

#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include <algorithm>
#include <json/json.h>
#include <sstream>

namespace tf::infrastructure::web
{

class TemplateEngine
{
public:
    static constexpr const char* version = FS_VERSION;

    // The HTML itself is in web/templates; see html_templates.hpp.
    static std::string render(const std::string& name, const Json::Value& data = Json::objectValue)
    {
        return HtmlTemplates::render(name, data);
    }

    // ── Shell without nav (login, prototypes) ────────────────────────────
    static std::string base_template(
        const std::string& title,
        const std::string& content)
    {
        Json::Value data;
        data["title"] = with_site_name(title);
        data["content"] = content;
        return render("plain", data);
    }

    // The site's name in titles and the navigation bar
    static std::string site_name()
    {
        std::lock_guard lock(site_name_mutex());
        return stored_site_name();
    }

    static void set_site_name(const std::string& name)
    {
        std::lock_guard lock(site_name_mutex());
        stored_site_name() = name.empty() ? "FetchStation" : name;
    }

    // ── Full page with nav bar ───────────────────────────────────────────
    static std::string page_template(
        const std::string& title,
        const std::string& content,
        const std::string& active_page = "",
        const std::string& username = "",
        const std::string& csrf_token = "",
        const std::string& page_end = "")  // HTML for the end of the body
    {
        Json::Value data;
        data["title"] = with_site_name(title);
        data["content"] = content;
        data["on_" + active_page] = true;
        data["username"] = username;
        data["csrf_token"] = csrf_token;
        data["page_end"] = page_end;
        data["site_name"] = site_name();
        data["version"] = version;
        return render("layout", data);
    }

    // ── Login page ───────────────────────────────────────────────────────
    static std::string login_template(
        const std::string& username_placeholder = "admin",
        const std::string& password_placeholder = "")
    {
        Json::Value data;
        data["username_placeholder"] = username_placeholder;
        data["password_placeholder"] = password_placeholder;
        return base_template("FetchStation — Login", render("login", data));
    }

    // ── Dashboard (table + add panel) ────────────────────────────────────
    // What a row of the transfer list tells besides the full name
    struct TransferDetails
    {
        std::string title;              // The readable one, or empty for the full name
        std::vector<std::string> tags;  // Such as "1080p"
        std::string kind;               // Such as "Torrent"
        std::string added, added_text;  // For the page script, and for people without it
        std::string folder;             // Below the download folder
    };

    static std::string dashboard_template(
        const std::vector<std::string>& transfer_ids,
        const std::vector<std::string>& sources,
        const std::vector<std::string>& destinations,
        const std::vector<std::string>& statuses,
        const std::string& username = "",
        const std::string& csrf_token = "",
        const std::string& stats_data = "{}",
        int finished_completed = 0,  // Finished transfers that are not in the table
        int finished_failed = 0,
        const std::string& page_end = "",
        const std::vector<std::string>& reasons = {},  // Why transfers wait, if they do
        const std::vector<std::string>& folders = {},  // Where the Files page shows them
        const std::string& free_space = "",
        const std::vector<TransferDetails>& details = {},
        int slots = 0)  // How many run at once, or 0 for any number
    {
        int active = 0, queued = 0, paused = 0, completed = finished_completed, failed = finished_failed, seeding = 0;
        Json::Value data;
        data["transfers"] = Json::arrayValue;
        for (size_t i = 0; i < transfer_ids.size(); ++i)
        {
            auto transfer = status_flags(statuses[i]);
            const auto status = transfer["status_class"].asString();
            if (status == "running") ++active;
            else if (status == "queued") ++queued;
            else if (status == "paused") ++paused;
            else if (status == "completed" || status == "seeding") ++completed;
            else if (status == "failed") ++failed;
            if (status == "seeding") ++seeding;
            transfer["folder"] = i < folders.size() ? folders[i] : "/dir";
            transfer["id"] = transfer_ids[i];
            transfer["name"] = sources[i];  // The page shortens it to fit
            if (i < reasons.size()) transfer["reason"] = reasons[i];
            transfer["title"] = sources[i];
            if (i < details.size())
            {
                const auto& more = details[i];
                if (!more.title.empty()) transfer["title"] = more.title;
                transfer["has_tags"] = !more.tags.empty();
                transfer["tags"] = Json::arrayValue;
                for (const auto& tag : more.tags) transfer["tags"].append(tag);
                transfer["kind"] = more.kind;
                transfer["added"] = more.added;
                transfer["added_text"] = more.added_text;
                transfer["destination"] = more.folder;
            }
            data["transfers"].append(transfer);
        }
        data["slots"] = slots;
        data["active"] = active;
        data["queued"] = queued;
        data["paused"] = paused;
        data["completed"] = completed;
        data["failed"] = failed;
        data["seeding"] = seeding;
        data["listed"] = static_cast<int>(transfer_ids.size());
        data["free_space"] = free_space;
        data["finished_completed"] = finished_completed;
        data["finished_failed"] = finished_failed;
        data["has_finished"] = finished_completed + finished_failed > 0;
        data["stats_data"] = stats_data;
        return page_template("FetchStation — Transfers", render("dashboard", data), "transfers", username, csrf_token, page_end);
    }

    // ── Transfer detail page ─────────────────────────────────────────────
    static std::string transfer_detail_template(
        const std::string& id,
        const std::string& name,
        const std::string& link,  // Where it comes from: a link, or the path of an uploaded file
        const std::string& status,
        const TransferDetails& details = {},
        const std::string& username = "",
        const std::string& csrf_token = "",
        const std::string& error_message = "",
        const std::string& folder = "/dir",  // Where the Files page shows it
        const std::string& stats_data = "{}")
    {
        auto data = status_flags(status);
        data["id"] = id;
        data["name"] = name;
        data["title"] = details.title.empty() ? name : details.title;
        data["has_full_name"] = !details.title.empty() && details.title != name;
        data["has_tags"] = !details.tags.empty();
        data["tags"] = Json::arrayValue;
        for (const auto& tag : details.tags) data["tags"].append(tag);
        data["kind"] = details.kind;
        data["added"] = details.added;
        data["added_text"] = details.added_text;
        data["destination"] = details.folder.empty() ? "Download folder" : details.folder;
        data["folder"] = folder;
        data["error_message"] = error_message;
        data["stats_data"] = stats_data;
        const bool torrent = tf::application::classify_source(link) == tf::application::SourceType::BitTorrent;
        const bool remote = tf::application::is_remote_source(link);
        data["is_torrent"] = torrent;
        data["has_metadata"] = torrent && !remote;
        if (remote) data["link"] = link;
        return page_template("FetchStation — Transfer " + data["title"].asString(), render("transfer_detail", data),
                             "transfers", username, csrf_token);
    }

    // ── Admin page ───────────────────────────────────────────────────────
    static std::string admin_settings_template(const std::string& csrf_token = "", const std::string& username = "")
    {
        return page_template("FetchStation - Settings", render("settings"), "settings", username, csrf_token);
    }

    static std::string admin_template(
        const std::string& users_json,
        const std::string& protocols_json,
        const std::string& rss_feeds_json,
        const std::string& watch_dirs_json,
        const std::string& csrf_token = "",
        const std::string& username = "")
    {
        Json::Value data;
        data["version"] = version;
        data["users"] = parse_list(users_json);
        for (auto& user : data["users"])
        {
            user["name"] = user.get("username", "");
            user["email"] = user.get("email", "");
            user["id"] = user.get("id", "");
            user["storage_limit_gb"] = user.get("storage_limit_gb", 0);
            user["storage"] = user.get("storage", "");
            const auto role = user.get("role", "User").asString();
            user["role"] = role;
            user["is_user"] = role == "User";
            user["is_self"] = !username.empty() && user["name"].asString() == username;
            user["is_admin"] = role == "Admin";
        }
        data["protocols"] = parse_list(protocols_json);
        data["rss_feeds"] = parse_list(rss_feeds_json);
        data["watch_dirs"] = parse_list(watch_dirs_json);
        return page_template("FetchStation — Admin", render("admin", data), "admin", username, csrf_token);
    }

private:
    static std::mutex& site_name_mutex() { static std::mutex mutex; return mutex; }
    static std::string& stored_site_name() { static std::string name = "FetchStation"; return name; }

    // Titles are written with the default name first.
    static std::string with_site_name(const std::string& title)
    {
        constexpr std::string_view standard = "FetchStation";
        return title.starts_with(standard) ? site_name() + title.substr(standard.size()) : title;
    }

    static std::string lower(const std::string& s)
    {
        std::string r = s;
        std::transform(r.begin(), r.end(), r.begin(),
                       [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
        return r;
    }

    // What the buttons of a transfer depend on
    static Json::Value status_flags(const std::string& status)
    {
        const auto name = lower(status);
        Json::Value flags;
        flags["status"] = status;
        flags["status_class"] = name;
        flags["is_running"] = name == "running";
        flags["is_paused"] = name == "paused";
        flags["is_queued"] = name == "queued";
        flags["is_seeding"] = name == "seeding";
        flags["can_restart"] = name != "seeding" && name != "running" && name != "paused" && name != "queued";
        flags["can_wipe"] = name == "completed" || name == "failed";
        return flags;
    }

    static Json::Value parse_list(const std::string& text)
    {
        Json::Value list;
        std::string error;
        std::istringstream input(text);
        if (!Json::parseFromStream(Json::CharReaderBuilder(), input, &list, &error) || !list.isArray())
            return Json::arrayValue;
        return list;
    }
};

} // namespace tf::infrastructure::web