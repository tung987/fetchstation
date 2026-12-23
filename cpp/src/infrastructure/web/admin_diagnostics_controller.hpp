#pragma once

#include <chrono>
#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "../linux_process_collector.hpp"
#include "../../application/admin_settings.hpp"
#include <signal.h>
#include <cerrno>
#include <limits>
#include "../../domain/user.hpp"
#include <curl/curlver.h>
#include <libtorrent/version.hpp>
#include <sqlite3.h>
#include <filesystem>
#include <fstream>
#include <deque>
#include <sstream>
#include <algorithm>
#include <version>

namespace tf::infrastructure::web
{

// Administrative diagnostics. Template rendering currently has no output cache.
class AdminDiagnosticsController
    : public drogon::HttpController<AdminDiagnosticsController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(AdminDiagnosticsController::flush_cache, "/api/admin/cache/flush", drogon::Post);
    ADD_METHOD_TO(AdminDiagnosticsController::list_logs, "/api/admin/logs", drogon::Get);
    ADD_METHOD_TO(AdminDiagnosticsController::read_log, "/api/admin/logs/{1}", drogon::Get);
    ADD_METHOD_TO(AdminDiagnosticsController::system_check, "/api/admin/check", drogon::Get);
    ADD_METHOD_TO(AdminDiagnosticsController::list_processes, "/api/admin/processes", drogon::Get);
    ADD_METHOD_TO(AdminDiagnosticsController::kill_process, "/api/admin/processes/{1}/kill", drogon::Post);
    METHOD_LIST_END

    explicit AdminDiagnosticsController(
        std::filesystem::path log_directory = "/var/lib/fetchstation/logs",
        std::filesystem::path download_directory = "/downloads",
        std::filesystem::path temporary_directory = "/tmp",
        tf::application::AdminSettings* settings = nullptr,
        std::filesystem::path proc_root = "/proc")
        : log_directory_(std::move(log_directory)),
          download_directory_(std::move(download_directory)),
          temporary_directory_(std::move(temporary_directory)),
          settings_(settings), collector_(std::move(proc_root)) {}

    // Changed files are noticed anyway; this drops everything that was read.
    static void invalidate_template_cache() { WebFiles::flush(); }

    static bool safe_log_name(const std::string& name)
    {
        return !name.empty() && name != "." && name != ".." &&
               name.find('/') == std::string::npos &&
               name.find('\\') == std::string::npos &&
               name.find('\0') == std::string::npos;
    }

    static std::string tail_lines(std::istream& input, size_t limit = 1000)
    {
        std::deque<std::string> lines;
        std::string line;
        while (std::getline(input, line))
        {
            lines.push_back(line);
            if (lines.size() > limit) lines.pop_front();
        }
        std::string result;
        for (const auto& entry : lines) result += entry + "\n";
        return result;
    }

    std::vector<std::string> configured_process_names() const
    {
        if (!settings_) return {};
        std::vector<std::string> names;
        for (const auto& name : settings_->get("transfer")["process_names"])
            names.push_back(name.asString());
        return names;
    }

    void list_processes(const drogon::HttpRequestPtr& request,
                        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request)) return forbidden(callback);
        Json::Value result;
        result["processes"] = collector_.list(configured_process_names());
        callback(SharedControllerBase::create_json_response(result));
    }

    void kill_process(const drogon::HttpRequestPtr& request,
                      std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                      std::string pid_text)
    {
        if (!authorized(request)) return forbidden(callback);
        auto fail = [&](drogon::HttpStatusCode code, const std::string& message)
        {
            Json::Value result;
            result["error"] = message;
            callback(SharedControllerBase::create_json_response(result, code));
        };
        if (!tf::infrastructure::LinuxProcessCollector::valid_pid(pid_text))
            return fail(drogon::k400BadRequest, "Invalid PID");
        unsigned long long number = 0;
        try { number = std::stoull(pid_text); }
        catch (const std::exception&) { return fail(drogon::k400BadRequest, "Invalid PID"); }
        if (number > static_cast<unsigned long long>(std::numeric_limits<pid_t>::max()))
            return fail(drogon::k400BadRequest, "Invalid PID");
        if (!collector_.allowed_process(pid_text, configured_process_names()))
            return fail(drogon::k404NotFound, "Engine process not found");
        if (::kill(static_cast<pid_t>(number), SIGTERM) != 0)
            return fail(errno == ESRCH ? drogon::k404NotFound : drogon::k403Forbidden,
                        "Unable to terminate process");
        Json::Value result;
        result["success"] = true;
        callback(SharedControllerBase::create_json_response(result));
    }

    void flush_cache(const drogon::HttpRequestPtr& request,
                     std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request)) return forbidden(callback);
        invalidate_template_cache();
        Json::Value result;
        result["success"] = true;
        result["message"] = "Template cache flushed successfully";
        callback(SharedControllerBase::create_json_response(result));
    }

    void list_logs(const drogon::HttpRequestPtr& request,
                   std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request)) return forbidden(callback);
        Json::Value result;
        result["files"] = Json::arrayValue;
        result["logs"] = Json::arrayValue;  // The same files, with their size and date
        std::error_code ec;
        std::filesystem::directory_iterator it(log_directory_, ec);
        if (ec)
        {
            result["error"] = "Log directory unavailable";
            callback(SharedControllerBase::create_json_response(result, drogon::k404NotFound));
            return;
        }
        for (const auto& entry : it)
        {
            if (safe_log_name(entry.path().filename().string()) &&
                entry.is_regular_file(ec) && !entry.is_symlink(ec))
            {
                const auto name = entry.path().filename().string();
                result["files"].append(name);
                Json::Value log;
                log["name"] = name;
                log["size"] = Json::UInt64(entry.file_size(ec));
                const auto written = entry.last_write_time(ec);
                log["modified"] = Json::Int64(std::chrono::duration_cast<std::chrono::milliseconds>(
                    (written - decltype(written)::clock::now() + std::chrono::system_clock::now()).time_since_epoch()).count());
                if (!ec) result["logs"].append(log);
            }
            ec.clear();
        }
        callback(SharedControllerBase::create_json_response(result));
    }

    void read_log(const drogon::HttpRequestPtr& request,
                  std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                  std::string name)
    {
        if (!authorized(request)) return forbidden(callback);
        if (!safe_log_name(name))
        {
            Json::Value error;
            error["error"] = "Invalid log filename";
            callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
            return;
        }
        const auto path = log_directory_ / name;
        std::error_code ec;
        // Reject symbolic links, including links escaping the configured directory.
        if (std::filesystem::is_symlink(std::filesystem::symlink_status(path, ec)) ||
            !std::filesystem::is_regular_file(path, ec))
        {
            Json::Value error;
            error["error"] = "Log file not found";
            callback(SharedControllerBase::create_json_response(error, drogon::k404NotFound));
            return;
        }
        std::ifstream file(path);
        if (!file)
        {
            Json::Value error;
            error["error"] = "Log file is unreadable";
            callback(SharedControllerBase::create_json_response(error, drogon::k403Forbidden));
            return;
        }
        Json::Value result;
        result["name"] = name;
        result["content"] = tail_lines(file);
        callback(SharedControllerBase::create_json_response(result));
    }

    void system_check(const drogon::HttpRequestPtr& request,
                      std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authorized(request)) return forbidden(callback);
        Json::Value result;
        result["checks"] = Json::arrayValue;
        auto add = [&](const std::string& name, bool passed, const std::string& detail)
        {
            Json::Value check;
            check["name"] = name;
            check["passed"] = passed;
            check["detail"] = detail;
            result["checks"].append(check);
        };
        add("C++20 standard library", __cplusplus >= 202002L,
            "Compiler C++ standard: " + std::to_string(__cplusplus));
#ifdef __cpp_lib_filesystem
        add("Filesystem library", __cpp_lib_filesystem >= 201703L, "std::filesystem");
#else
        add("Filesystem library", false, "Feature macro unavailable");
#endif
        add("SQLite", sqlite3_libversion_number() >= 3000000, sqlite3_libversion());
        add("libtorrent", LIBTORRENT_VERSION_MAJOR >= 1,
            std::to_string(LIBTORRENT_VERSION_MAJOR) + "." + std::to_string(LIBTORRENT_VERSION_MINOR));
        add("libcurl", LIBCURL_VERSION_MAJOR >= 7, LIBCURL_VERSION);
        check_directory(add, "Download directory", download_directory_);
        check_directory(add, "Temporary directory", temporary_directory_);
        check_directory(add, "Log directory", log_directory_);
        callback(SharedControllerBase::create_json_response(result));
    }

private:
    std::filesystem::path log_directory_;
    std::filesystem::path download_directory_;
    std::filesystem::path temporary_directory_;
    tf::application::AdminSettings* settings_;
    tf::infrastructure::LinuxProcessCollector collector_;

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

    static void forbidden(std::function<void(const drogon::HttpResponsePtr&)>& callback)
    {
        Json::Value error;
        error["error"] = "Administrator access required";
        callback(SharedControllerBase::create_json_response(error, drogon::k403Forbidden));
    }

    template<typename Add>
    static void check_directory(Add& add, const std::string& name,
                                const std::filesystem::path& directory)
    {
        std::error_code ec;
        const bool exists = std::filesystem::is_directory(directory, ec);
        bool writable = false;
        if (exists)
        {
            const auto permissions = std::filesystem::status(directory, ec).permissions();
            const auto mask = std::filesystem::perms::owner_write |
                              std::filesystem::perms::group_write |
                              std::filesystem::perms::others_write;
            writable = !ec && (permissions & mask) != std::filesystem::perms::none;
        }
        add(name + " writable", exists && writable, directory.string());
        const auto space = std::filesystem::space(directory, ec);
        add(name + " disk space", !ec && space.available > 0,
            ec ? "Unavailable" : std::to_string(space.available) + " bytes available");
    }
};

} // namespace tf::infrastructure::web