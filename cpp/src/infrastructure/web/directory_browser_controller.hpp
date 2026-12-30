#pragma once

#include "../../application/transfer_scheduler.hpp"
#include "../../application/user_repository.hpp"
#include "shared_controller_base.hpp"
#include <drogon/HttpController.h>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace tf::infrastructure::web
{
class DirectoryBrowserController : public drogon::HttpController<DirectoryBrowserController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(DirectoryBrowserController::browse, "/dir", drogon::Get);
    METHOD_LIST_END

    DirectoryBrowserController(std::filesystem::path root, tf::application::UserRepository& users,
                               tf::application::TransferScheduler* scheduler = nullptr)
        : root_(std::filesystem::absolute(std::move(root))), users_(users), scheduler_(scheduler) {}

    // Percent-encode a path for a link, keeping its slashes.
    static std::string encode(const std::string& input)
    {
        static constexpr char digits[] = "0123456789ABCDEF";
        std::string result;
        for (unsigned char c : input)
        {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '/')
                result += static_cast<char>(c);
            else
            {
                result += '%';
                result += digits[c >> 4];
                result += digits[c & 15];
            }
        }
        return result;
    }

    // The sort of file, which picks its icon and actions
    static std::string kind_of(const std::string& name)
    {
        static const std::map<std::string, std::string> kinds{
            {".mp4", "video"}, {".mkv", "video"}, {".avi", "video"}, {".mov", "video"}, {".wmv", "video"}, {".webm", "video"},
            {".mp3", "audio"}, {".flac", "audio"}, {".aac", "audio"}, {".ogg", "audio"}, {".wav", "audio"}, {".m4a", "audio"},
            {".jpg", "image"}, {".jpeg", "image"}, {".png", "image"}, {".gif", "image"}, {".webp", "image"}, {".svg", "image"},
            {".zip", "archive"}, {".tgz", "archive"}, {".gz", "archive"}, {".rar", "archive"}, {".7z", "archive"},
            {".xz", "archive"}, {".iso", "archive"},
            {".txt", "text"}, {".nfo", "text"}, {".sfv", "text"}, {".srt", "text"}, {".md", "text"}, {".pdf", "text"}};
        const auto found = kinds.find(lower(std::filesystem::path(name).extension().string()));
        return found == kinds.end() ? "file" : found->second;
    }

    // Canonicalize both paths to prevent lexical traversal and symlink escapes.
    static bool resolve(const std::filesystem::path& root, const std::string& relative,
                        std::filesystem::path& result)
    {
        if (std::filesystem::path(relative).is_absolute()) return false;
        std::error_code ec;
        const auto base = std::filesystem::weakly_canonical(root, ec);
        if (ec) return false;
        result = std::filesystem::weakly_canonical(base / relative, ec);
        if (ec) return false;
        auto parent = base.begin();
        auto child = result.begin();
        for (; parent != base.end(); ++parent, ++child)
            if (child == result.end() || *parent != *child) return false;
        return true;
    }

    void browse(const drogon::HttpRequestPtr& request,
                std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            SharedControllerBase::redirect_to_login(request, std::move(callback));
            return;
        }
        const auto requested = request->getParameter("path");
        std::filesystem::path dir;
        if (!resolve(root_, requested, dir))
        {
            auto response = drogon::HttpResponse::newHttpResponse();
            response->setStatusCode(drogon::k403Forbidden);
            callback(response);
            return;
        }
        const auto user = users_.find_by_id(SharedControllerBase::get_user_id(request));
        const bool admin = user && user->role == tf::domain::UserRole::Admin;
        const auto base = std::filesystem::weakly_canonical(root_);
        // Others see only their own finished downloads and the folders above them.
        std::set<std::filesystem::path> own;
        if (!admin && user && scheduler_)
            for (const auto& file : scheduler_->stored_files(user->id))
                for (auto path = file.path; path != base && path.has_relative_path() && own.insert(path).second; path = path.parent_path()) {}
        const auto shown = [&](const std::filesystem::path& path) { return admin || own.contains(path); };
        std::error_code ec;
        if (!admin && dir != base && (!shown(dir) || !std::filesystem::is_directory(dir, ec)))
        {
            // The same answer whether it exists or not
            callback(drogon::HttpResponse::newRedirectionResponse("/dir"));
            return;
        }
        if (!std::filesystem::is_directory(dir, ec))
        {
            auto response = drogon::HttpResponse::newHttpResponse();
            response->setStatusCode(drogon::k404NotFound);
            callback(response);
            return;
        }
        const auto relative = dir.lexically_relative(base);
        Json::Value data;
        data["crumbs"] = Json::arrayValue;
        std::filesystem::path accumulated;
        for (const auto& component : relative)
        {
            if (component == ".") continue;
            accumulated /= component;
            Json::Value crumb;
            crumb["path"] = encode(accumulated.generic_string());
            crumb["name"] = component.string();
            data["crumbs"].append(crumb);
        }
        // Others reach their own files through their transfers.
        data["can_manage"] = admin;
        if (relative != ".")
        {
            data["has_parent"] = true;
            const auto parent = relative.parent_path();
            data["parent"] = encode(parent.generic_string());
        }
        std::uintmax_t total = 0;
        int folders = 0, files = 0;
        std::vector<std::filesystem::directory_entry> entries;
        for (std::filesystem::directory_iterator it(dir, std::filesystem::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec))
            // Skip partial files of transfers in progress
            if (!it->path().filename().string().starts_with(".tf-")) entries.push_back(*it);
        ec.clear();
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
            std::error_code ignored;
            const bool folder = a.is_directory(ignored);
            return folder != b.is_directory(ignored) ? folder : a.path().filename() < b.path().filename();
        });
        data["entries"] = Json::arrayValue;
        for (const auto& entry : entries)
        {
            std::filesystem::path checked;
            if (!resolve(base, entry.path().lexically_relative(base).generic_string(), checked) || !shown(checked))
                continue;
            std::error_code type_error;
            const bool folder = entry.is_directory(type_error);
            if (type_error || (!folder && !entry.is_regular_file(type_error)) || type_error)
                continue;
            const auto name = entry.path().filename().string();
            Json::Value row;
            row["name"] = name;
            row["path"] = encode(entry.path().lexically_relative(base).generic_string());
            row["is_folder"] = folder;
            std::uintmax_t bytes = 0;
            std::int64_t modified = 0;
            if (const auto written = entry.last_write_time(ec); !ec)
                modified = std::chrono::duration_cast<std::chrono::seconds>(
                    (written - decltype(written)::clock::now() + std::chrono::system_clock::now()).time_since_epoch()).count();
            ec.clear();
            if (folder)
            {
                size_t count = 0;
                std::error_code walk_error;
                for (std::filesystem::recursive_directory_iterator walk(
                         entry.path(), std::filesystem::directory_options::skip_permission_denied, walk_error), finish;
                     !walk_error && walk != finish; walk.increment(walk_error))
                {
                    std::filesystem::path safe;
                    if (!resolve(base, walk->path().lexically_relative(base).generic_string(), safe) || !shown(safe))
                    {
                        walk.disable_recursion_pending();
                        continue;
                    }
                    ++count;
                    if (walk->is_regular_file(walk_error))
                    {
                        const auto size = walk->file_size(walk_error);
                        if (!walk_error) bytes += size;
                    }
                    if (walk_error) walk_error.clear();
                }
                row["item_count"] = Json::UInt64(count);
                row["one_item"] = count == 1;
                row["kind"] = "folder";
                ++folders;
            }
            else
            {
                bytes = entry.file_size(ec);
                if (ec) { ec.clear(); continue; }
                const auto extension = lower(entry.path().extension().string());
                row["is_sfv"] = entry.path().extension() == ".sfv";  // The check reads no other spelling
                row["is_archive"] = extension == ".zip" || extension == ".tgz" ||
                    (extension == ".gz" && lower(entry.path().stem().extension().string()) == ".tar");
                row["is_nfo"] = extension == ".nfo";
                const auto kind = kind_of(name);
                row["is_media"] = kind == "video" || kind == "audio";
                row["kind"] = kind;
                ++files;
            }
            total += bytes;
            row["size"] = SharedControllerBase::human_size(bytes);
            row["bytes"] = Json::UInt64(bytes);
            row["modified"] = SharedControllerBase::format_time(modified);
            row["modified_at"] = Json::Int64(modified);
            data["entries"].append(row);
        }
        const auto count = [](int number, const char* noun) {
            return std::to_string(number) + " " + noun + (number == 1 ? "" : "s");
        };
        data["summary"] = (folders ? count(folders, "folder") + ", " : "") + count(files, "file") + ", " +
                          SharedControllerBase::human_size(total);
        data["here"] = relative == "." ? "" : relative.generic_string();
        data["selected"] = (base / relative).lexically_normal().string();
        callback(SharedControllerBase::create_response(TemplateEngine::page_template(
            "FetchStation - Files", TemplateEngine::render("files", data), "files", SharedControllerBase::current_username(request),
            extract_csrf_token(request))));
    }

private:
    static std::string lower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::tolower(c); });
        return text;
    }

    std::filesystem::path root_;
    tf::application::UserRepository& users_;
    tf::application::TransferScheduler* scheduler_;
};
}
