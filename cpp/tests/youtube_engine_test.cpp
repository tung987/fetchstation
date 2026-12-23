#include <gtest/gtest.h>

#include "../src/infrastructure/engines/youtube_engine.hpp"
#include "../src/infrastructure/events/in_memory_event_bus.hpp"
#include "engine_test_support.hpp"

#include <sys/stat.h>

using namespace tf::domain;
using namespace tf::infrastructure::engines;
using namespace tf::infrastructure::events;
using namespace tf::test;

namespace
{
// Stands in for YouTube: a watch page, the player API and two streams.
class YoutubeEngineTest : public ::testing::Test
{
protected:
    YoutubeEngineTest() : server([this](const Request& request) { return respond(request); })
    {
        // Stands in for ffmpeg: writes both inputs one after the other.
        std::ofstream(ffmpeg) << "#!/bin/sh\nwhile [ $# -gt 1 ]; do\n[ \"$1\" = -i ] && inputs=\"$inputs $2\"\nshift\ndone\ncat $inputs > \"$1\"\n";
        ::chmod(ffmpeg.c_str(), 0755);
    }

    Response respond(const Request& request)
    {
        if (request.target.starts_with("/watch")) return {200, R"(<script>{"visitorData":"Visitor%3D%3D"}</script>)"};
        if (request.target.starts_with("/youtubei/v1/player")) return {200, player()};
        if (stream_status != 200) return {stream_status, "refused"};
        return HttpServer::file(request, request.target == "/video" ? "VIDEO" : "AUDIO");
    }

    std::string player() const
    {
        if (!unplayable.empty()) return R"({"playabilityStatus":{"status":"ERROR","reason":")" + unplayable + "\"}}";
        return R"({"playabilityStatus":{"status":"OK"},"videoDetails":{"title":"A/B: test"},"streamingData":{"adaptiveFormats":[
            {"url":")" + server.url("/small") + R"(","mimeType":"video/mp4; codecs=\"avc1\"","height":144,"bitrate":1},
            {"url":")" + server.url("/video") + R"(","mimeType":"video/mp4; codecs=\"avc1\"","height":720,"bitrate":5},
            {"url":")" + server.url("/audio") + R"(","mimeType":"audio/mp4; codecs=\"mp4a\"","bitrate":128}]}})";
    }

    TransferStatus download()
    {
        Transfer transfer;
        transfer.id = "yt";
        transfer.source = "https://www.youtube.com/watch?v=jNQXAC9IVRw";
        transfer.destination = directory.path.string() + "/";
        engine.start(transfer);
        return wait_for_end(engine, "yt");
    }

    TemporaryDirectory directory, tools;
    const std::string ffmpeg = (tools.path / "ffmpeg").string();
    std::string unplayable;
    int stream_status{200};
    HttpServer server;
    InMemoryEventBus bus;
    YoutubeEngine engine{bus, server.url(), ffmpeg};
};
} // namespace

TEST_F(YoutubeEngineTest, DownloadsAndJoinsTheBestStreams)
{
    ASSERT_EQ(download(), TransferStatus::Completed) << engine.error("yt");
    ASSERT_EQ(directory.files().size(), 1u);
    EXPECT_EQ(std::filesystem::path(*engine.output_path("yt")).extension(), ".mp4");
    EXPECT_EQ(read_file(*engine.output_path("yt")), "VIDEOAUDIO");
}

TEST_F(YoutubeEngineTest, ReportsWhyAVideoIsUnavailable)
{
    unplayable = "This video is private";
    ASSERT_EQ(download(), TransferStatus::Failed);
    EXPECT_NE(engine.error("yt").find("This video is private"), std::string::npos);
    EXPECT_TRUE(directory.files().empty() || directory.files().front().starts_with(".tf-yt."));
}

TEST_F(YoutubeEngineTest, ReportsWhenYouTubeRefusesTheDownload)
{
    stream_status = 403;
    ASSERT_EQ(download(), TransferStatus::Failed);
    EXPECT_NE(engine.error("yt").find("YouTube refused"), std::string::npos);
}

TEST(YoutubeVideoId, IsFoundInEveryLinkForm)
{
    for (const auto* url : {"https://www.youtube.com/watch?v=jNQXAC9IVRw", "https://youtu.be/jNQXAC9IVRw?t=3",
                            "https://m.youtube.com/watch?list=x&v=jNQXAC9IVRw", "https://www.youtube.com/shorts/jNQXAC9IVRw",
                            "https://www.youtube-nocookie.com/embed/jNQXAC9IVRw"})
        EXPECT_EQ(YoutubeEngine::extract_video_id(url), "jNQXAC9IVRw") << url;
    EXPECT_EQ(YoutubeEngine::extract_video_id("https://www.youtube.com/@channel"), "");
    EXPECT_EQ(YoutubeEngine::extract_video_id("https://www.youtube.com/watch?v=short"), "");
}
