#pragma once

#include "shared_controller_base.hpp"
#include "../../application/transfer_service.hpp"

#include <libtorrent/create_torrent.hpp>
#include <libtorrent/bencode.hpp>
#include <libtorrent/torrent_info.hpp>
#include <libtorrent/hex.hpp>
#include <libtorrent/bdecode.hpp>
#include <drogon/HttpController.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <chrono>
#include <random>

namespace tf::infrastructure::web
{
namespace lt = libtorrent;

class MakeTorrentController : public drogon::HttpController<MakeTorrentController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(MakeTorrentController::maker_page, "/maketorrent", drogon::Get);
    ADD_METHOD_TO(MakeTorrentController::generate, "/api/maketorrent", drogon::Post);
    ADD_METHOD_TO(MakeTorrentController::download, "/api/maketorrent/download", drogon::Get);
    METHOD_LIST_END

    explicit MakeTorrentController(tf::application::TransferService& transfers,
        std::filesystem::path root, std::filesystem::path uploads)
        : transfers_(transfers), root_(std::filesystem::weakly_canonical(root)),
          uploads_(std::move(uploads)) {}

    static int auto_piece_length(std::int64_t size)
    {
        int length = 256 * 1024;
        while (length < 4 * 1024 * 1024 && size / length > 2048)
            length *= 2;
        return length;
    }

    struct Result
    {
        std::string data;
        std::string name;
        std::string hash;
        std::int64_t size{};
        int pieces{};
        int piece_length{};
    };

    static Result create(const std::filesystem::path& path, int piece_length,
                         const std::string& tracker, bool private_flag,
                         const std::vector<std::string>& seeds)
    {
        std::error_code ec;
        const bool directory = std::filesystem::is_directory(path, ec);
        if (ec || (!directory && !std::filesystem::is_regular_file(path)))
            throw std::runtime_error("path must be a regular file or directory");

        // list_files includes the top-level basename in the torrent file tree.
        auto files = lt::list_files(path.string());
        if (files.empty()) throw std::runtime_error("no files to include");
        std::int64_t total = 0;
        for (const auto& file : files) total += file.size;
        if (total <= 0) throw std::runtime_error("the source contains no data");
        if (piece_length == 0) piece_length = auto_piece_length(total);
        lt::create_torrent creator(std::move(files), piece_length, lt::create_torrent::v1_only);
        creator.set_priv(private_flag);
        if (!tracker.empty()) creator.add_tracker(tracker);
        for (const auto& seed : seeds) creator.add_url_seed(seed);
        creator.set_comment("Created by FetchStation");
        lt::set_piece_hashes(creator, path.parent_path().string());
        auto entry = creator.generate();
        Result result;
        lt::bencode(std::back_inserter(result.data), entry);
        lt::error_code error;
        lt::bdecode_node decoded;
        lt::bdecode(result.data.data(), result.data.data() + result.data.size(), decoded, error);
        if (error) throw std::runtime_error(error.message());
        lt::torrent_info info(decoded.dict_find_dict("info"), error, lt::load_torrent_limits{}, lt::from_info_section);
        if (error) throw std::runtime_error(error.message());
        result.name = info.name();
        result.hash = lt::aux::to_hex(lt::span<char const>(info.info_hash().data(), 20));
        result.size = info.total_size();
        result.pieces = info.num_pieces();
        result.piece_length = info.piece_length();
        return result;
    }

    void maker_page(const drogon::HttpRequestPtr& request,
                    std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            SharedControllerBase::redirect_to_login(request, std::move(callback));
            return;
        }
        const auto content = TemplateEngine::render("make_torrent");
        callback(SharedControllerBase::create_response(TemplateEngine::page_template(
            "Make Torrent", content, "maketorrent", SharedControllerBase::current_username(request), extract_csrf_token(request))));
    }

    void generate(const drogon::HttpRequestPtr& request,
                  std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            respond(callback, "authentication required", drogon::k401Unauthorized);
            return;
        }
        auto body = request->getJsonObject();
        if (!body || !(*body)["path"].isString() || !(*body)["piece_length"].isInt() ||
            !(*body)["tracker_url"].isString() || !(*body)["private"].isBool() ||
            !(*body)["web_seeds"].isArray() || !(*body)["add_as_transfer"].isBool())
        {
            respond(callback, "invalid request", drogon::k400BadRequest);
            return;
        }
        const int piece = (*body)["piece_length"].asInt();
        if (piece != 0 && piece != 262144 && piece != 524288 &&
            piece != 1048576 && piece != 2097152 && piece != 4194304)
        {
            respond(callback, "invalid piece length", drogon::k400BadRequest);
            return;
        }
        std::vector<std::string> seeds;
        for (const auto& seed : (*body)["web_seeds"])
        {
            if (!seed.isString() || (seed.asString().rfind("https://", 0) != 0 &&
                                     seed.asString().rfind("http://", 0) != 0))
            {
                respond(callback, "invalid web seed URL", drogon::k400BadRequest);
                return;
            }
            seeds.push_back(seed.asString());
        }
        try
        {
            const auto path = std::filesystem::canonical((*body)["path"].asString());
            auto parent = root_.begin();
            auto child = path.begin();
            for (; parent != root_.end(); ++parent, ++child)
                if (child == path.end() || *child != *parent)
                {
                    respond(callback, "path outside download root", drogon::k403Forbidden);
                    return;
                }
            auto result = create(path, piece, (*body)["tracker_url"].asString(),
                                 (*body)["private"].asBool(), seeds);
            std::filesystem::create_directories(uploads_);
            std::string id;
            {
                std::random_device random;
                static constexpr char hex[] = "0123456789abcdef";
                for (int i = 0; i < 32; ++i) id += hex[random() % 16];
            }
            const auto filename = uploads_ / (id + ".torrent");
            {
                std::ofstream output(filename, std::ios::binary);
                output.write(result.data.data(), static_cast<std::streamsize>(result.data.size()));
                if (!output) throw std::runtime_error("unable to save torrent");
            }
            Json::Value response;
            response["name"] = result.name;
            response["size"] = Json::Int64(result.size);
            response["pieces"] = result.pieces;
            response["piece_length"] = result.piece_length;
            response["info_hash"] = result.hash;
            response["download_url"] = "/api/maketorrent/download?id=" + id;
            if ((*body)["add_as_transfer"].asBool())
            {
                auto transfer = transfers_.create(SharedControllerBase::get_user_id(request),
                                                  filename.string(), path.parent_path().string());
                if (!transfer) throw std::runtime_error("unable to queue transfer");
                response["transfer_id"] = transfer->id;
            }
            {
                std::lock_guard lock(mutex_);
                cleanup();
                downloads_[id] = {filename, SharedControllerBase::get_user_id(request),
                                  std::chrono::steady_clock::now(), (*body)["add_as_transfer"].asBool()};
            }
            callback(SharedControllerBase::create_json_response(response));
        }
        catch (const std::exception& error)
        {
            respond(callback, error.what(), drogon::k400BadRequest);
        }
    }

    void download(const drogon::HttpRequestPtr& request,
                  std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            respond(callback, "authentication required", drogon::k401Unauthorized);
            return;
        }
        std::filesystem::path path;
        bool retained = false;
        {
            std::lock_guard lock(mutex_);
            cleanup();
            auto it = downloads_.find(request->getParameter("id"));
            if (it == downloads_.end() || it->second.owner != SharedControllerBase::get_user_id(request))
            {
                respond(callback, "torrent not found", drogon::k404NotFound);
                return;
            }
            path = it->second.path;
            retained = it->second.retained;
            downloads_.erase(it);
        }
        std::ifstream file(path, std::ios::binary);
        if (!file)
        {
            respond(callback, "torrent not found", drogon::k404NotFound);
            return;
        }
        const std::string data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        auto response = drogon::HttpResponse::newHttpResponse();
        response->setContentTypeCode(drogon::CT_APPLICATION_OCTET_STREAM);
        response->addHeader("Content-Disposition", "attachment; filename=\"created.torrent\"");
        response->setBody(data);
        if (!retained) std::filesystem::remove(path);
        callback(response);
    }

private:
    struct Download
    {
        std::filesystem::path path;
        std::string owner;
        std::chrono::steady_clock::time_point created;
        bool retained{};
    };

    void cleanup()
    {
        const auto now = std::chrono::steady_clock::now();
        for (auto it = downloads_.begin(); it != downloads_.end();)
        {
            if (now - it->second.created > std::chrono::hours(1))
            {
                if (!it->second.retained) std::filesystem::remove(it->second.path);
                it = downloads_.erase(it);
            }
            else ++it;
        }
    }

    static void respond(const std::function<void(const drogon::HttpResponsePtr&)>& callback,
                        const std::string& message, drogon::HttpStatusCode code)
    {
        Json::Value body;
        body["error"] = message;
        callback(SharedControllerBase::create_json_response(body, code));
    }

    tf::application::TransferService& transfers_;
    std::filesystem::path root_;
    std::filesystem::path uploads_;
    std::mutex mutex_;
    std::unordered_map<std::string, Download> downloads_;
};
}