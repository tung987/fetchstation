#pragma once

#include "../../application/youtube_engine.hpp"
#include "worker_engine.hpp"

#include <json/json.h>
#include <spawn.h>
#include <sys/wait.h>

#include <csignal>
#include <regex>
#include <sstream>

extern char** environ;

namespace tf::infrastructure::engines
{

// Downloads YouTube videos through the InnerTube player API, using clients that
// receive direct stream links and so need no JavaScript evaluation. Video and
// audio arrive as separate streams, which ffmpeg joins without re-encoding.
//
// YouTube can require proof that a request comes from a real browser or app.
// This engine does not try to get around that: such videos fail with a message.
class YoutubeEngine final : public WorkerEngine<tf::application::YouTubeEngine>
{
public:
    explicit YoutubeEngine(tf::application::EventBus& event_bus,
                           std::string base_url = "https://www.youtube.com",
                           std::string ffmpeg = "ffmpeg")
        : WorkerEngine(event_bus), base_url_(std::move(base_url)), ffmpeg_(std::move(ffmpeg)) {}

    ~YoutubeEngine() override { stop_all(); }

    static std::string extract_video_id(const std::string& url)
    {
        static const std::regex pattern(
            R"((?:youtu\.be/|youtube(?:-nocookie)?\.com/(?:(?:embed|shorts|live|v)/|(?:watch)?\?(?:[^#]*&)?v=))([A-Za-z0-9_-]{11})(?![A-Za-z0-9_-]))");
        std::smatch match;
        return std::regex_search(url, match, pattern) ? match[1].str() : "";
    }

    struct Streams { std::string video, audio; };  // audio is empty if video already contains it

    // Choose the highest resolution MP4 video, preferring H.264 for playback
    // support, and the best AAC audio.
    static std::optional<Streams> select_streams(const Json::Value& player)
    {
        const auto& data = player["streamingData"];
        const auto text = [](const Json::Value& format, const char* key) {
            return format[key].isString() ? format[key].asString() : std::string{};
        };
        const auto number = [](const Json::Value& format, const char* key) {
            return format[key].isNumeric() ? format[key].asInt64() : 0;
        };
        Streams best;
        std::tuple<std::int64_t, bool, std::int64_t> best_video{-1, false, 0};
        std::pair<bool, std::int64_t> best_audio{false, -1};
        for (const auto& format : data["adaptiveFormats"])
        {
            const auto url = text(format, "url"), type = text(format, "mimeType");
            if (url.empty()) continue;
            if (type.starts_with("video/mp4"))
            {
                const std::tuple rank{number(format, "height"), type.find("avc1") != std::string::npos, number(format, "bitrate")};
                if (rank > best_video) { best_video = rank; best.video = url; }
            }
            else if (type.starts_with("audio/mp4"))
            {
                const auto& track = format["audioTrack"];
                const bool original = !track.isObject() || track["audioIsDefault"].asBool();
                const std::pair rank{original, number(format, "bitrate")};
                if (rank > best_audio) { best_audio = rank; best.audio = url; }
            }
        }
        if (!best.video.empty() && !best.audio.empty()) return best;
        std::int64_t height = -1;
        Streams combined;
        for (const auto& format : data["formats"])
            if (!text(format, "url").empty() && number(format, "height") > height)
            {
                height = number(format, "height");
                combined.video = text(format, "url");
            }
        return height >= 0 ? std::optional(combined) : std::nullopt;
    }

protected:
    void run(Job& job) override
    {
        const auto video_id = extract_video_id(job.transfer.source);
        if (video_id.empty()) throw std::runtime_error("This link does not point to a YouTube video");
        job.set_state("finding streams");

        std::string reason = "YouTube offered no downloadable streams for this video";
        const auto visitor = visitor_data(job, video_id);
        for (const auto& client : clients())
        {
            Json::Value player;
            try { player = request_player(job, client, video_id, visitor); }
            catch (const DownloadStopped&) { throw; }
            catch (const std::exception& error) { reason = std::string("YouTube request failed: ") + error.what(); continue; }

            const auto& playability = player["playabilityStatus"];
            if (playability["status"].asString() != "OK")
            {
                if (playability["reason"].isString()) reason = "YouTube: " + playability["reason"].asString();
                continue;
            }
            const auto streams = select_streams(player);
            if (!streams) continue;
            try
            {
                download(job, client, *streams, player["videoDetails"]["title"].asString() + ".mp4");
                return;
            }
            catch (const HttpStatusError& error)
            {
                if (error.status != 403) throw;
                reason = "YouTube refused the download. It limits this video to verified browser sessions";
            }
        }
        throw std::runtime_error(reason);
    }

private:
    struct Client
    {
        std::string id, name, version, user_agent;
        std::vector<std::pair<std::string, std::string>> context;
    };

    static const std::vector<Client>& clients()
    {
        static const std::vector<Client> list{
            {"28", "ANDROID_VR", "1.65.10",
             "com.google.android.apps.youtube.vr.oculus/1.65.10 (Linux; U; Android 12L; eureka-user Build/SQ3A.220605.009.A1) gzip",
             {{"deviceMake", "Oculus"}, {"deviceModel", "Quest 3"}, {"androidSdkVersion", "32"}, {"osName", "Android"}, {"osVersion", "12L"}}},
            {"5", "IOS", "21.02.3",
             "com.google.ios.youtube/21.02.3 (iPhone16,2; U; CPU iOS 18_3_2 like Mac OS X;)",
             {{"deviceMake", "Apple"}, {"deviceModel", "iPhone16,2"}, {"osName", "iPhone"}, {"osVersion", "18.3.2.22D82"}}}};
        return list;
    }

    // The anonymous visitor identifier every watch page carries.
    std::string visitor_data(Job& job, const std::string& video_id)
    {
        try
        {
            HttpRequest request;
            request.url = base_url_ + "/watch?v=" + video_id;
            request.user_agent = "Mozilla/5.0";
            request.headers = {"Accept-Language: en"};
            const auto page = HttpClient::fetch(request, job.control.stop);
            constexpr std::string_view key = "\"visitorData\":\"";
            const auto start = page.find(key);
            if (start == std::string::npos) return {};
            const auto end = page.find('"', start + key.size());
            return parse(page.substr(start + key.size() - 1, end - start - key.size() + 2)).asString();
        }
        catch (const DownloadStopped&) { throw; }
        catch (const std::exception&) { return {}; }  // Optional; some videos work without it
    }

    Json::Value request_player(Job& job, const Client& client, const std::string& video_id, const std::string& visitor)
    {
        Json::Value body;
        body["videoId"] = video_id;
        body["contentCheckOk"] = true;
        body["racyCheckOk"] = true;
        auto& context = body["context"]["client"];
        context["clientName"] = client.name;
        context["clientVersion"] = client.version;
        context["hl"] = "en";
        for (const auto& [key, value] : client.context) context[key] = value;
        if (!visitor.empty()) context["visitorData"] = visitor;

        HttpRequest request;
        request.url = base_url_ + "/youtubei/v1/player?prettyPrint=false";
        request.user_agent = client.user_agent;
        request.headers = {"Content-Type: application/json", "X-YouTube-Client-Name: " + client.id,
                           "X-YouTube-Client-Version: " + client.version};
        if (!visitor.empty()) request.headers.push_back("X-Goog-Visitor-Id: " + visitor);
        Json::StreamWriterBuilder writer;
        writer["indentation"] = "";
        request.post_body = Json::writeString(writer, body);
        return parse(HttpClient::fetch(request, job.control.stop));
    }

    static Json::Value parse(const std::string& text)
    {
        Json::Value value;
        std::string errors;
        std::istringstream stream(text);
        Json::CharReaderBuilder reader;
        reader["strictRoot"] = false;
        if (!Json::parseFromStream(reader, stream, &value, &errors)) throw std::runtime_error("unexpected response");
        return value;
    }

    void download(Job& job, const Client& client, const Streams& streams, const std::string& name)
    {
        job.set_state("downloading");
        job.control.total = 0;
        HttpRequest request;
        request.user_agent = client.user_agent;
        // Partial files are kept per client: their streams can differ.
        const auto video = partial_path(job.transfer, client.name + ".video");
        request.url = streams.video;
        HttpClient::download(request, video, job.control);
        if (streams.audio.empty()) return finish(job, video, name);

        const auto audio = partial_path(job.transfer, client.name + ".audio");
        request.url = streams.audio;
        HttpClient::download(request, audio, job.control, static_cast<std::int64_t>(std::filesystem::file_size(video)));

        job.set_state("joining audio and video");
        const auto joined = partial_path(job.transfer, "joined");
        join(job, video, audio, joined);
        finish(job, joined, name);
        std::error_code ignored;
        std::filesystem::remove(video, ignored);
        std::filesystem::remove(audio, ignored);
    }

    void join(Job& job, const std::string& video, const std::string& audio, const std::string& output)
    {
        std::vector<std::string> arguments{ffmpeg_, "-nostdin", "-y", "-loglevel", "error", "-i", video, "-i", audio,
                                           "-map", "0:v:0", "-map", "1:a:0", "-c", "copy", "-movflags", "+faststart", "-f", "mp4", output};
        std::vector<char*> argv;
        for (auto& argument : arguments) argv.push_back(argument.data());
        argv.push_back(nullptr);

        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        for (int descriptor : {0, 1, 2})
            posix_spawn_file_actions_addopen(&actions, descriptor, "/dev/null", O_RDWR, 0);
        pid_t child = 0;
        const int failed = posix_spawnp(&child, ffmpeg_.c_str(), &actions, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&actions);
        if (failed) throw std::runtime_error("ffmpeg is required to join YouTube audio and video, and could not be started");

        int status = 0;
        while (::waitpid(child, &status, WNOHANG) == 0)
        {
            if (job.control.stop)
            {
                ::kill(child, SIGKILL);
                ::waitpid(child, &status, 0);
                throw DownloadStopped();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
            throw std::runtime_error("ffmpeg could not join the audio and video streams");
    }

    std::string base_url_, ffmpeg_;
};

} // namespace tf::infrastructure::engines
