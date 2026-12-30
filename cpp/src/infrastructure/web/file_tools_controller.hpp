#pragma once

#include "directory_browser_controller.hpp"
#include "shared_controller_base.hpp"
#include "../../application/file_copier.hpp"
#include "../../application/transfer_repository.hpp"
#include "../../application/transfer_scheduler.hpp"
#include "../../application/user_repository.hpp"

#include <drogon/HttpController.h>
#include <filesystem>
#include <fstream>
#include <vector>
#include <algorithm>
#include <cctype>
#include <sys/wait.h>
#include <unistd.h>

namespace tf::infrastructure::web
{

class FileToolsController : public drogon::HttpController<FileToolsController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(FileToolsController::move_page, "/tools/move", drogon::Get);
    ADD_METHOD_TO(FileToolsController::rename_page, "/tools/rename", drogon::Get);
    ADD_METHOD_TO(FileToolsController::uncomp_page, "/tools/uncomp", drogon::Get);
    ADD_METHOD_TO(FileToolsController::nfo_page, "/tools/nfo", drogon::Get);
    ADD_METHOD_TO(FileToolsController::move, "/api/tools/move", drogon::Post);
    ADD_METHOD_TO(FileToolsController::rename, "/api/tools/rename", drogon::Post);
    ADD_METHOD_TO(FileToolsController::uncomp, "/api/tools/uncomp", drogon::Post);
    ADD_METHOD_TO(FileToolsController::nfo, "/api/tools/nfo", drogon::Get);
    ADD_METHOD_TO(FileToolsController::folders, "/api/tools/folders", drogon::Get);
    ADD_METHOD_TO(FileToolsController::new_folder, "/api/tools/folder", drogon::Post);
    ADD_METHOD_TO(FileToolsController::copy, "/api/tools/copy", drogon::Post);
    ADD_METHOD_TO(FileToolsController::copies, "/api/tools/copies", drogon::Get);
    ADD_METHOD_TO(FileToolsController::cancel_copy, "/api/tools/copies/cancel", drogon::Post);
    METHOD_LIST_END

    FileToolsController(std::filesystem::path root,
                        tf::application::TransferRepository& transfers,
                        tf::application::UserRepository& users,
                        tf::application::TransferScheduler* scheduler = nullptr,
                        tf::application::FileCopier* copier = nullptr)
        : root_(std::filesystem::absolute(std::move(root))),
          transfers_(transfers), users_(users), scheduler_(scheduler), copier_(copier) {}

    // Whether a file or folder may get this name.
    static bool valid_name(const std::string& name)
    {
        return !name.empty() && name != "." && name != ".." && !name.starts_with(".tf-") &&  // Hidden, as partial files are
               std::none_of(name.begin(), name.end(), [](unsigned char c) { return c == '/' || c < 32 || c == 127; });
    }

    // The folders in a folder, to choose one from.
    void folders(const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    {
        std::filesystem::path folder;
        if (!allow_folder(req, cb, req->getParameter("path"), folder)) return;
        std::vector<std::string> names;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(folder, std::filesystem::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec))
        {
            std::error_code ignored;
            const auto name = it->path().filename().string();
            if (it->is_directory(ignored) && !it->is_symlink(ignored) && !name.starts_with(".tf-")) names.push_back(name);
        }
        std::sort(names.begin(), names.end());
        Json::Value result;
        result["folders"] = Json::arrayValue;
        for (const auto& name : names) result["folders"].append(name);
        cb(SharedControllerBase::create_json_response(result));
    }

    // Starts copying files and folders into a folder. `copies` tells how far it is.
    void copy(const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    {
        const auto body = req->getJsonObject();
        const bool complete = body && body->isObject() && (*body)["folder"].isString() && (*body)["sources"].isArray() &&
            !(*body)["sources"].empty() && (*body)["sources"].size() <= 10000;
        std::filesystem::path folder;
        if (!allow_folder(req, cb, complete ? (*body)["folder"].asString() : "", folder)) return;
        if (!complete || !copier_) { error(cb, drogon::k400BadRequest, "sources and folder required"); return; }
        std::vector<std::filesystem::path> sources;
        const auto top = std::filesystem::weakly_canonical(root_);
        for (const auto& item : (*body)["sources"])
        {
            std::filesystem::path source;
            if (!item.isString() || !DirectoryBrowserController::resolve(root_, item.asString(), source) || source == top)
            {
                error(cb, drogon::k403Forbidden, "file access denied");
                return;
            }
            if (!std::filesystem::is_directory(source) && !std::filesystem::is_regular_file(source))
            {
                error(cb, drogon::k404NotFound, "It is no longer there. Reload the page.");
                return;
            }
            sources.push_back(std::move(source));
        }
        Json::Value result;
        result["id"] = Json::UInt64(copier_->add(std::move(sources), folder));
        cb(SharedControllerBase::create_json_response(result));
    }

    void copies(const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    {
        std::filesystem::path folder;
        if (!allow_folder(req, cb, "", folder)) return;
        static constexpr const char* states[] = {"waiting", "copying", "done", "cancelled"};
        Json::Value result(Json::arrayValue);
        if (copier_)
            for (const auto& job : copier_->list())
            {
                Json::Value item;
                item["id"] = Json::UInt64(job.id);
                item["name"] = job.name;
                const auto place = std::filesystem::path(job.folder).lexically_relative(folder);
                item["folder"] = place == "." ? "" : place.generic_string();
                item["items"] = Json::UInt64(job.items);
                item["copied"] = Json::UInt64(job.copied);
                item["total_bytes"] = Json::Int64(job.total);
                item["done_bytes"] = Json::Int64(job.done);
                item["rate"] = job.rate;
                item["state"] = states[static_cast<int>(job.state)];
                item["problems"] = Json::arrayValue;
                for (const auto& problem : job.problems) item["problems"].append(problem);
                result.append(item);
            }
        cb(SharedControllerBase::create_json_response(result));
    }

    // Stops one, or takes one that has ended off the list.
    void cancel_copy(const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    {
        std::filesystem::path folder;
        if (!allow_folder(req, cb, "", folder)) return;
        const auto body = req->getJsonObject();
        if (!body || !body->isObject() || !(*body)["id"].isUInt64()) { error(cb, drogon::k400BadRequest, "id required"); return; }
        if (!copier_ || !copier_->cancel((*body)["id"].asUInt64())) { error(cb, drogon::k404NotFound, "This copy is no longer listed."); return; }
        Json::Value result;
        result["success"] = true;
        cb(SharedControllerBase::create_json_response(result));
    }

    void new_folder(const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    {
        const auto body = req->getJsonObject();
        const bool complete = body && body->isObject() && (*body)["path"].isString() && (*body)["name"].isString();
        std::filesystem::path folder;
        if (!allow_folder(req, cb, complete ? (*body)["path"].asString() : "", folder)) return;
        if (!complete || !valid_name((*body)["name"].asString()))
        {
            error(cb, drogon::k400BadRequest, "Use another name, without a slash.");
            return;
        }
        std::error_code ec;
        if (!std::filesystem::create_directory(folder / (*body)["name"].asString(), ec))
        {
            error(cb, drogon::k409Conflict, tf::application::FileMover::explain(ec ? ec : std::make_error_code(std::errc::file_exists)));
            return;
        }
        Json::Value result;
        result["success"] = true;
        cb(SharedControllerBase::create_json_response(result));
    }

    static bool resolve(const std::filesystem::path& root, const std::string& value,
                        std::filesystem::path& result)
    {
        if (value.empty()) return false;
        const auto input = std::filesystem::path(value);
        if (input.is_absolute())
        {
            std::error_code ec;
            const auto base = std::filesystem::weakly_canonical(root, ec);
            if (ec) return false;
            const auto relative = input.lexically_relative(base);
            if (relative.empty() || *relative.begin() == "..") return false;
            return DirectoryBrowserController::resolve(base, relative.generic_string(), result);
        }
        return DirectoryBrowserController::resolve(root, value, result);
    }

    void move_page(const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb) { page(req, std::move(cb), "move"); }
    void rename_page(const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb) { page(req, std::move(cb), "rename"); }
    void uncomp_page(const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb) { page(req, std::move(cb), "uncomp"); }
    void nfo_page(const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb) { page(req, std::move(cb), "nfo"); }

    void move(const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    {
        operate(req, std::move(cb), "move");
    }
    void rename(const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    {
        operate(req, std::move(cb), "rename");
    }
    void uncomp(const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    {
        operate(req, std::move(cb), "uncomp");
    }

    void nfo(const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& cb)
    {
        if (!SharedControllerBase::is_authenticated(req)) { error(cb, drogon::k401Unauthorized, "authentication required"); return; }
        std::filesystem::path file;
        if (!authorized(req, req->getParameter("transfer"), req->getParameter("path"), file))
        {
            error(cb, drogon::k403Forbidden, "file access denied");
            return;
        }
        if (!is_nfo(file) || !std::filesystem::is_regular_file(file))
        {
            error(cb, drogon::k400BadRequest, "not an NFO file");
            return;
        }
        std::error_code ec;
        if (std::filesystem::file_size(file, ec) > 1024 * 1024 || ec)
        {
            error(cb, drogon::k400BadRequest, "NFO too large");
            return;
        }
        std::ifstream stream(file, std::ios::binary);
        if (!stream) { error(cb, drogon::k404NotFound, "cannot read file"); return; }
        std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        text = clean_nfo(text);
        auto response = drogon::HttpResponse::newHttpResponse();
        response->setContentTypeCode(drogon::CT_TEXT_PLAIN);
        response->setBody(text);
        cb(response);
    }

private:
    using Callback = std::function<void(const drogon::HttpResponsePtr&)>;
    std::filesystem::path root_;
    tf::application::TransferRepository& transfers_;
    tf::application::UserRepository& users_;
    tf::application::TransferScheduler* scheduler_;
    tf::application::FileCopier* copier_;

    bool is_admin(const drogon::HttpRequestPtr& req)
    {
        const auto user = users_.find_by_id(SharedControllerBase::get_user_id(req));
        return user && user->role == tf::domain::UserRole::Admin;
    }

    // An existing folder below the download folder, or that folder itself, for administrators.
    bool allow_folder(const drogon::HttpRequestPtr& req, const Callback& cb, const std::string& path, std::filesystem::path& folder)
    {
        if (!SharedControllerBase::is_authenticated(req)) error(cb, drogon::k401Unauthorized, "authentication required");
        else if (!is_admin(req) || !DirectoryBrowserController::resolve(root_, path, folder)) error(cb, drogon::k403Forbidden, "file access denied");
        else if (!std::filesystem::is_directory(folder)) error(cb, drogon::k404NotFound, "That folder does not exist.");
        else return true;
        return false;
    }

    static void error(const Callback& cb, drogon::HttpStatusCode status, const std::string& message)
    {
        Json::Value body;
        body["error"] = message;
        cb(SharedControllerBase::create_json_response(body, status));
    }

    static bool is_nfo(const std::filesystem::path& path)
    {
        auto ext = path.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        return ext == ".nfo";
    }

    static std::string archive_type(const std::filesystem::path& path)
    {
        auto name = path.filename().string();
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        if (name.ends_with(".tar.gz") || name.ends_with(".tgz")) return "tar";
        if (name.ends_with(".zip")) return "zip";
        return "";
    }

    static std::string clean_nfo(const std::string& input)
    {
        std::string output;
        for (size_t i = 0; i < input.size(); ++i)
        {
            auto c = static_cast<unsigned char>(input[i]);
            if (c == 0x1b)
            {
                if (i + 1 < input.size() && input[i + 1] == '[')
                {
                    i += 2;
                    while (i < input.size() && !(input[i] >= '@' && input[i] <= '~')) ++i;
                }
                continue;
            }
            if (c < 0x80) { if (c == '\n' || c == '\r' || c == '\t' || c >= 32) output += char(c); }
            else if (c >= 0xc2 && c <= 0xf4)
            {
                const size_t length = c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
                bool valid = i + length <= input.size();
                for (size_t j = 1; valid && j < length; ++j)
                    valid = (static_cast<unsigned char>(input[i + j]) & 0xc0) == 0x80;
                if (valid) { output.append(input, i, length); i += length - 1; }
                else { output += "\xef\xbf\xbd"; }
            }
            else if (c >= 0x80 && c <= 0xbf) { output += "\xc2"; output += char(c); }
            else { output += "\xc3"; output += char(c - 64); }
        }
        return output;
    }

    bool authorized(const drogon::HttpRequestPtr& request, const std::string& transfer_id,
                    const std::string& value, std::filesystem::path& file)
    {
        if (!resolve(root_, value, file)) return false;
        const auto user = users_.find_by_id(SharedControllerBase::get_user_id(request));
        if (!user) return false;
        const bool admin = user->role == tf::domain::UserRole::Admin;
        if (!transfer_id.empty())
        {
            const auto transfer = transfers_.find_by_id(transfer_id);
            if (!transfer || (transfer->owner_user_id != user->id && !admin) ||
                transfer->status != tf::domain::TransferStatus::Completed) return false;
            std::filesystem::path destination;
            if (!resolve(root_, transfer->destination, destination)) return false;
            if (file == destination) return true;
            const auto relative = file.lexically_relative(destination);
            return !relative.empty() && *relative.begin() != ".." &&
                   std::filesystem::is_directory(destination);
        }
        // Unassociated paths are only available to administrators.
        return admin;
    }

    static int extract(const std::string& type, const std::filesystem::path& source,
                       const std::filesystem::path& destination)
    {
        if (type != "zip" && type != "tar") return -1;

        // Validate and extract with Python's archive readers, rejecting links,
        // special files, absolute paths and traversal before writing anything.
        // No shell is involved and archive entry names are never commands.
        static constexpr const char* script = R"PY(
import os
import pathlib
import stat
import sys
import tarfile
import zipfile

kind, archive, destination = sys.argv[1:]
root = pathlib.Path(destination).resolve(strict=True)

def checked(name):
    path = pathlib.PurePosixPath(name)
    if not name or name in ('.', './') or path.is_absolute() or '..' in path.parts or '\\' in name:
        raise ValueError("unsafe archive member")
    target = root.joinpath(*path.parts)
    if not target.resolve().is_relative_to(root):
        raise ValueError("archive member escapes destination")
    if target.is_symlink():
        raise ValueError("archive member targets a symbolic link")
    return target

def validate_entries(entries):
    seen = set()
    total = 0
    for name, size in entries:
        target = checked(name)
        if target in seen:
            raise ValueError("duplicate archive member")
        seen.add(target)
        total += size
        if total > 1024 * 1024 * 1024:
            raise ValueError("archive expands beyond size limit")

if kind == 'zip':
    with zipfile.ZipFile(archive) as contents:
        entries = contents.infolist()
        if len(entries) > 100000:
            raise ValueError("too many archive members")
        validate_entries((entry.filename, entry.file_size) for entry in entries)
        for entry in entries:
            target = checked(entry.filename)
            mode = entry.external_attr >> 16
            if mode and stat.S_IFMT(mode) not in (0, stat.S_IFREG, stat.S_IFDIR):
                raise ValueError("unsupported archive member type")
        for entry in entries:
            target = checked(entry.filename)
            if entry.is_dir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                if target.exists():
                    raise ValueError("destination entry already exists")
                with contents.open(entry) as source, target.open('xb') as output:
                    import shutil
                    shutil.copyfileobj(source, output)
elif kind == 'tar':
    with tarfile.open(archive, mode='r:gz') as contents:
        entries = contents.getmembers()
        if len(entries) > 100000:
            raise ValueError("too many archive members")
        validate_entries((entry.name, entry.size) for entry in entries)
        for entry in entries:
            checked(entry.name)
            if not (entry.isfile() or entry.isdir()):
                raise ValueError("unsupported archive member type")
        for entry in entries:
            target = checked(entry.name)
            if entry.isdir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                if target.exists():
                    raise ValueError("destination entry already exists")
                with contents.extractfile(entry) as source, target.open('xb') as output:
                    import shutil
                    shutil.copyfileobj(source, output)
else:
    raise ValueError("unsupported archive type")
)PY";

        pid_t pid = fork();
        if (pid < 0) return -1;
        if (pid == 0)
        {
            execlp("python3", "python3", "-c", script, type.c_str(),
                   source.c_str(), destination.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }
        int status = 0;
        if (waitpid(pid, &status, 0) < 0) return -1;
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }

    void operate(const drogon::HttpRequestPtr& req, Callback&& cb, const std::string& action)
    {
        if (!SharedControllerBase::is_authenticated(req)) { error(cb, drogon::k401Unauthorized, "authentication required"); return; }
        const auto body = req->getJsonObject();
        if (!body) { error(cb, drogon::k400BadRequest, "JSON body required"); return; }
        const auto& json = *body;
        const std::string key = action == "uncomp" ? "archive_path" : "source";
        if (!json[key].isString() || !json["transfer"].isString())
        {
            error(cb, drogon::k400BadRequest, "source and transfer required");
            return;
        }
        std::filesystem::path source;
        if (!authorized(req, json["transfer"].asString(), json[key].asString(), source))
        {
            error(cb, drogon::k403Forbidden, "file access denied");
            return;
        }
        // Folders are for administrators, as others may share theirs. The download folder itself stays.
        const bool folder = action != "uncomp" && std::filesystem::is_directory(source);
        if (folder && (!is_admin(req) || source == std::filesystem::weakly_canonical(root_)))
        {
            error(cb, drogon::k403Forbidden, "This folder cannot be moved or renamed.");
            return;
        }
        if (!folder && !std::filesystem::is_regular_file(source))
        {
            error(cb, drogon::k404NotFound, "It is no longer there. Reload the page.");
            return;
        }
        std::filesystem::path target;
        if (action == "rename")
        {
            if (!json["new_name"].isString())
            {
                error(cb, drogon::k400BadRequest, "new_name required");
                return;
            }
            const auto name = json["new_name"].asString();
            if (!valid_name(name))
            {
                error(cb, drogon::k400BadRequest, "Use another name, without a slash.");
                return;
            }
            if (!authorized(req, json["transfer"].asString(), (source.parent_path() / name).string(), target))
            {
                error(cb, drogon::k403Forbidden, "Choose a folder inside Downloads.");
                return;
            }
        }
        else
        {
            if (!json["destination"].isString() ||
                !resolve(root_, json["destination"].asString(), target))
            {
                error(cb, drogon::k403Forbidden, "Choose a folder inside Downloads.");
                return;
            }
            if (action == "uncomp" &&
                !authorized(req, json["transfer"].asString(), target.string(), target))
            {
                error(cb, drogon::k403Forbidden, "You cannot extract to that folder.");
                return;
            }
        }
        if (action == "uncomp")
        {
            const auto type = archive_type(source);
            if (type.empty() || !std::filesystem::is_directory(target))
            {
                error(cb, drogon::k400BadRequest, "That folder does not exist.");
                return;
            }
            if (type != "zip" && type != "tar")
            {
                error(cb, drogon::k400BadRequest, "archive format not supported by safe extractor");
                return;
            }
            const int result = extract(type, source, target);
            if (result == 127)
            {
                error(cb, drogon::k500InternalServerError, "python3, which extracts archives, is not installed on the server");
                return;
            }
            if (result != 0)
            {
                error(cb, drogon::k400BadRequest, "The archive is damaged or unsafe, or some of its files are already in that folder.");
                return;
            }
        }
        else
        {
            if (action == "move" && !std::filesystem::is_directory(target.parent_path()))
            {
                error(cb, drogon::k400BadRequest, "That folder does not exist.");
                return;
            }
            const auto problem = scheduler_ ? scheduler_->move_files(source, target)
                : tf::application::FileMover::explain(tf::application::FileMover::rename(source, target));
            if (!problem.empty()) { error(cb, drogon::k409Conflict, problem); return; }
        }
        Json::Value result;
        result["success"] = true;
        result["path"] = target.string();
        cb(SharedControllerBase::create_json_response(result));
    }

    // What each of the pages shows about its file
    void describe(Json::Value& data, const std::filesystem::path& source, const std::string& transfer) const
    {
        const auto root = std::filesystem::weakly_canonical(root_);
        const auto folder = source.parent_path().lexically_relative(root);
        data["root"] = root.string();
        data["path"] = source.string();
        data["name"] = source.filename().string();
        data["folder"] = folder == "." ? "" : folder.generic_string();
        data["folder_link"] = folder == "." ? "" : DirectoryBrowserController::encode(folder.generic_string());
        data["kind"] = DirectoryBrowserController::kind_of(source.filename().string());
        data["transfer"] = transfer;
    }

    void page(const drogon::HttpRequestPtr& req, Callback&& cb, const std::string& action)
    {
        if (!SharedControllerBase::is_authenticated(req))
        {
            SharedControllerBase::redirect_to_login(req, std::move(cb));
            return;
        }
        std::filesystem::path source;
        const auto transfer = req->getParameter("transfer");
        const auto file = req->getParameter("file");
        if (!authorized(req, transfer, file, source) || !std::filesystem::is_regular_file(source))
        {
            error(cb, drogon::k403Forbidden, "file access denied");
            return;
        }
        std::error_code ec;
        const auto size = std::filesystem::file_size(source, ec);
        if (ec) { error(cb, drogon::k404NotFound, "file not found"); return; }
        if (action == "nfo")
        {
            if (!is_nfo(source)) { error(cb, drogon::k400BadRequest, "not an NFO"); return; }
            std::ifstream input(source, std::ios::binary);
            std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            if (content.size() > 1024 * 1024) { error(cb, drogon::k400BadRequest, "NFO too large"); return; }
            Json::Value data;
            describe(data, source, transfer);
            data["text"] = clean_nfo(content);
            cb(SharedControllerBase::create_response(TemplateEngine::page_template(
                "View NFO", TemplateEngine::render("nfo", data), "files", SharedControllerBase::current_username(req),
                extract_csrf_token(req))));
            return;
        }
        if (action == "uncomp" && archive_type(source).empty())
        {
            error(cb, drogon::k400BadRequest, "unsupported archive");
            return;
        }
        const std::string heading = action == "move" ? "Move" : action == "rename" ? "Rename" : "Extract";
        Json::Value data;
        data["heading"] = heading;
        data["action"] = action;
        describe(data, source, transfer);
        data["is_rename"] = action == "rename";
        data["is_move"] = action == "move";
        data["size"] = Json::UInt64(size);
        data["size_text"] = SharedControllerBase::human_size(size);
        data["initial"] = action == "rename" ? source.filename().string() : source.parent_path().string();
        data["path_field"] = action == "uncomp" ? "archive_path" : "source";
        data["value_field"] = action == "rename" ? "new_name" : "destination";
        cb(SharedControllerBase::create_response(TemplateEngine::page_template(
            heading + " File", TemplateEngine::render("file_tool", data), "files", SharedControllerBase::current_username(req),
            extract_csrf_token(req))));
    }
};

} // namespace tf::infrastructure::web
