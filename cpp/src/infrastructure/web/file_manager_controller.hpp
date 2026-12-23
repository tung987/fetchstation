#pragma once

#include "directory_browser_controller.hpp"
#include "shared_controller_base.hpp"
#include "../../application/transfer_repository.hpp"
#include "../../application/user_repository.hpp"

#include <drogon/HttpController.h>
#include <filesystem>
#include <fstream>
#include <array>
#include <charconv>
#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <zlib.h>

namespace tf::infrastructure::web
{

class FileManagerController : public drogon::HttpController<FileManagerController, false>
{
public:
    using Callback = std::function<void(const drogon::HttpResponsePtr&)>;
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(FileManagerController::download, "/api/files/download", drogon::Get);
    ADD_METHOD_TO(FileManagerController::stream, "/api/files/stream", drogon::Get);
    ADD_METHOD_TO(FileManagerController::remove_file, "/api/files/delete", drogon::Post);
    ADD_METHOD_TO(FileManagerController::sfv_check, "/api/files/sfv-check", drogon::Post);
    METHOD_LIST_END

    FileManagerController(std::filesystem::path root,
                          tf::application::TransferRepository& transfers,
                          tf::application::UserRepository& users)
        : root_(std::filesystem::absolute(std::move(root))),
          transfers_(transfers), users_(users) {}

    struct SfvEntry
    {
        std::string name;
        uint32_t expected;
    };

    static std::vector<SfvEntry> parse_sfv(std::istream& input)
    {
        std::vector<SfvEntry> entries;
        std::string line;
        while (std::getline(input, line))
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto first = line.find_first_not_of(" \t");
            if (first == std::string::npos || line[first] == ';') continue;
            const auto last = line.find_last_not_of(" \t");
            const auto separator = line.find_last_of(" \t", last);
            if (separator == std::string::npos || separator <= first) throw std::invalid_argument("invalid SFV entry");
            const auto name = line.substr(first, separator - first);
            const auto checksum = line.substr(separator + 1, last - separator);
            if (name.empty() || checksum.size() != 8) throw std::invalid_argument("invalid SFV checksum");
            uint32_t crc = 0;
            const auto [end, error] = std::from_chars(checksum.data(), checksum.data() + checksum.size(), crc, 16);
            if (error != std::errc{} || end != checksum.data() + checksum.size())
                throw std::invalid_argument("invalid SFV checksum");
            entries.push_back({name, crc});
        }
        return entries;
    }

    static std::optional<uint32_t> file_crc32(const std::filesystem::path& path)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file) return std::nullopt;
        std::array<char, 65536> buffer{};
        uLong crc = crc32(0L, Z_NULL, 0);
        while (file)
        {
            file.read(buffer.data(), buffer.size());
            const auto count = file.gcount();
            if (count > 0) crc = crc32(crc, reinterpret_cast<const Bytef*>(buffer.data()), static_cast<uInt>(count));
        }
        if (file.bad()) return std::nullopt;
        return static_cast<uint32_t>(crc);
    }

    void download(const drogon::HttpRequestPtr& req, Callback&& cb)
    {
        serve(req, std::move(cb), false);
    }

    void stream(const drogon::HttpRequestPtr& req, Callback&& cb)
    {
        serve(req, std::move(cb), true);
    }

    void remove_file(const drogon::HttpRequestPtr& req, Callback&& cb)
    {
        const auto json = req->getJsonObject();
        if (!json || !(*json)["path"].isString())
        {
            error(cb, drogon::k400BadRequest, "path required");
            return;
        }
        std::filesystem::path path;
        const auto transfer_id = (*json).get("transfer", "").asString();
        if (!authorized(req, transfer_id, (*json)["path"].asString(), path))
        {
            error(cb, drogon::k403Forbidden, "file access denied");
            return;
        }
        std::error_code ec;
        if (!std::filesystem::exists(path, ec))
        {
            error(cb, drogon::k404NotFound, "path not found");
            return;
        }
        const bool directory = std::filesystem::is_directory(path, ec);
        if (directory && (!(*json).get("recursive", false).asBool() || path == std::filesystem::weakly_canonical(root_)))
        {
            error(cb, drogon::k400BadRequest, "directory requires recursive confirmation");
            return;
        }
        if (ec || std::filesystem::is_symlink(path))
        {
            error(cb, drogon::k403Forbidden, "invalid file");
            return;
        }
        if (directory) std::filesystem::remove_all(path, ec);
        else std::filesystem::remove(path, ec);
        if (ec)
        {
            error(cb, drogon::k400BadRequest, ec.message());
            return;
        }
        for (auto transfer : transfers_.list())
        {
            std::filesystem::path primary;
            if (DirectoryBrowserController::resolve(root_, transfer.destination, primary) &&
                (primary == path || (directory && primary.string().starts_with(path.string() + "/"))))
                transfers_.update_status(transfer.id, tf::domain::TransferStatus::Failed);
        }
        Json::Value result;
        result["success"] = true;
        cb(SharedControllerBase::create_json_response(result));
    }

    void sfv_check(const drogon::HttpRequestPtr& req, Callback&& cb)
    {
        const auto json = req->getJsonObject();
        if (!json)
        {
            error(cb, drogon::k400BadRequest, "JSON required");
            return;
        }
        const auto transfer_id = (*json).get("transfer", "").asString();
        auto requested = (*json).get("sfv_path", "").asString();
        if (requested.empty() && (*json)["path"].isString())
        {
            std::filesystem::path dir;
            if (!authorized(req, transfer_id, (*json)["path"].asString(), dir) ||
                !std::filesystem::is_directory(dir))
            {
                error(cb, drogon::k403Forbidden, "directory access denied");
                return;
            }
            for (const auto& entry : std::filesystem::directory_iterator(dir))
                if (entry.path().extension() == ".sfv") { requested = entry.path().string(); break; }
        }
        std::filesystem::path sfv;
        if (!authorized(req, transfer_id, requested, sfv))
        {
            error(cb, drogon::k403Forbidden, "SFV access denied");
            return;
        }
        if (sfv.extension() != ".sfv" || !std::filesystem::is_regular_file(sfv))
        {
            error(cb, drogon::k400BadRequest, "not an SFV file");
            return;
        }
        std::error_code ec;
        if (std::filesystem::file_size(sfv, ec) > 1024 * 1024 || ec)
        {
            error(cb, drogon::k400BadRequest, "SFV too large");
            return;
        }
        std::ifstream input(sfv);
        if (!input) { error(cb, drogon::k404NotFound, "SFV unreadable"); return; }
        Json::Value results(Json::arrayValue);
        try
        {
            for (const auto& entry : parse_sfv(input))
            {
                std::filesystem::path target;
                if (!authorized(req, transfer_id, (sfv.parent_path() / entry.name).string(), target))
                    throw std::invalid_argument("unsafe SFV filename");
                Json::Value item;
                item["file"] = entry.name;
                item["expected_crc"] = hex(entry.expected);
                const auto actual = std::filesystem::is_regular_file(target) ? file_crc32(target) : std::nullopt;
                item["actual_crc"] = actual ? hex(*actual) : "";
                item["status"] = !actual ? "missing" : *actual == entry.expected ? "ok" : "fail";
                results.append(item);
            }
        }
        catch (const std::invalid_argument& ex)
        {
            error(cb, drogon::k400BadRequest, ex.what());
            return;
        }
        cb(SharedControllerBase::create_json_response(results));
    }

private:
    std::filesystem::path root_;
    tf::application::TransferRepository& transfers_;
    tf::application::UserRepository& users_;

    static std::string hex(uint32_t value)
    {
        std::ostringstream out;
        out << std::uppercase << std::hex << std::setw(8) << std::setfill('0') << value;
        return out.str();
    }

    static void error(const Callback& cb, drogon::HttpStatusCode status, const std::string& message)
    {
        Json::Value json;
        json["error"] = message;
        cb(SharedControllerBase::create_json_response(json, status));
    }

    bool authorized(const drogon::HttpRequestPtr& req, const std::string& transfer_id,
                    const std::string& value, std::filesystem::path& path)
    {
        if (!SharedControllerBase::is_authenticated(req) || value.empty()) return false;
        if (!DirectoryBrowserController::resolve(root_, value, path))
        {
            const auto absolute = std::filesystem::path(value);
            const auto base = std::filesystem::weakly_canonical(root_);
            if (!absolute.is_absolute() || !DirectoryBrowserController::resolve(
                    root_, absolute.lexically_relative(base).generic_string(), path)) return false;
        }
        if (path == std::filesystem::weakly_canonical(root_)) return false;
        const auto user = users_.find_by_id(SharedControllerBase::get_user_id(req));
        if (!user) return false;
        if (user->role == tf::domain::UserRole::Admin) return true;
        if (transfer_id.empty()) return false;
        const auto transfer = transfers_.find_by_id(transfer_id);
        if (!transfer || transfer->owner_user_id != user->id) return false;
        std::filesystem::path destination;
        if (!DirectoryBrowserController::resolve(root_, transfer->destination, destination)) return false;
        if (path == destination) return true;
        const auto relative = path.lexically_relative(destination);
        return std::filesystem::is_directory(destination) &&
               !relative.empty() && *relative.begin() != "..";
    }

    static std::string mime(const std::filesystem::path& path)
    {
        auto extension = path.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        if (extension == ".mp4") return "video/mp4";
        if (extension == ".webm") return "video/webm";
        if (extension == ".mkv") return "video/x-matroska";
        if (extension == ".avi") return "video/x-msvideo";
        if (extension == ".mov") return "video/quicktime";
        if (extension == ".wmv") return "video/x-ms-wmv";
        if (extension == ".mp3") return "audio/mpeg";
        if (extension == ".flac") return "audio/flac";
        if (extension == ".aac") return "audio/aac";
        if (extension == ".m4a") return "audio/mp4";
        if (extension == ".ogg") return "audio/ogg";
        if (extension == ".wav") return "audio/wav";
        return "application/octet-stream";
    }

    void serve(const drogon::HttpRequestPtr& req, Callback&& cb, bool inline_content)
    {
        std::filesystem::path path;
        if (!authorized(req, req->getParameter("transfer"), req->getParameter("path"), path))
        {
            error(cb, drogon::k403Forbidden, "file access denied");
            return;
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec))
        {
            error(cb, drogon::k404NotFound, "file not found");
            return;
        }
        const auto size = std::filesystem::file_size(path, ec);
        if (ec) { error(cb, drogon::k404NotFound, "file unreadable"); return; }
        auto response = drogon::HttpResponse::newFileResponse(path.string(), "", drogon::CT_CUSTOM,
            inline_content ? mime(path) : "application/octet-stream");
        response->addHeader("Accept-Ranges", "bytes");
        std::string filename = path.filename().string();
        std::replace_if(filename.begin(), filename.end(), [](unsigned char c) {
            return c == '"' || c == '\\' || c == '\r' || c == '\n' || c < 32;
        }, '_');
        response->addHeader("Content-Disposition", std::string(inline_content ? "inline" : "attachment") +
                            "; filename=\"" + filename + "\"");
        if (inline_content && !req->getHeader("range").empty())
        {
            const auto range = req->getHeader("range");
            const auto dash = range.find('-');
            if (!range.starts_with("bytes=") || dash == std::string::npos || dash < 6 || size == 0)
            {
                error(cb, drogon::k416RequestedRangeNotSatisfiable, "invalid range");
                return;
            }
            uint64_t start = 0, end = size - 1;
            const auto left = range.substr(6, dash - 6);
            const auto right = range.substr(dash + 1);
            auto parse = [](const std::string& text, uint64_t& output) {
                if (text.empty()) return false;
                const auto [last, ec] = std::from_chars(text.data(), text.data() + text.size(), output);
                return ec == std::errc{} && last == text.data() + text.size();
            };
            if (left.empty())
            {
                uint64_t suffix = 0;
                if (!parse(right, suffix) || suffix == 0) { error(cb, drogon::k416RequestedRangeNotSatisfiable, "invalid range"); return; }
                start = suffix >= size ? 0 : size - suffix;
            }
            else
            {
                if (!parse(left, start) || (!right.empty() && !parse(right, end)) || start >= size || end < start)
                {
                    error(cb, drogon::k416RequestedRangeNotSatisfiable, "invalid range");
                    return;
                }
                end = std::min<uint64_t>(end, size - 1);
            }
            // Sent from the file: players ask for all the rest of it, which may be gigabytes.
            response = drogon::HttpResponse::newFileResponse(path.string(), start, end - start + 1, false, "",
                                                             drogon::CT_CUSTOM, mime(path));
            response->setStatusCode(drogon::k206PartialContent);
            response->addHeader("Content-Disposition", "inline");
            response->addHeader("Accept-Ranges", "bytes");
            response->addHeader("Content-Range", "bytes " + std::to_string(start) + "-" +
                                std::to_string(end) + "/" + std::to_string(size));
        }
        cb(response);
    }
};

} // namespace tf::infrastructure::web