#include "infrastructure/web/admin_diagnostics_controller.hpp"
#include <unistd.h>
#include <sstream>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>

#include "infrastructure/web/templates.hpp"
#include "infrastructure/web/dashboard_controller.hpp"
#include "infrastructure/web/make_torrent_controller.hpp"
#include <libtorrent/bdecode.hpp>
#include <filesystem>
#include <fstream>
#include "infrastructure/web/file_manager_controller.hpp"
#include "infrastructure/web/static_assets.hpp"
#include "infrastructure/web/event_websocket_controller.hpp"
#include "infrastructure/web/shared_controller_base.hpp"
#include "domain/transfer.hpp"
#include "infrastructure/system_stats_collector.hpp"

// Tests for the template engine and static asset serving.
// These verify that templates produce real HTML content and that
// static assets contain expected CSS/JS structures.

using namespace tf::infrastructure::web;

TEST(MakeTorrent, CreatesSingleFileWithTrackerAndPieceLength)
{
    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path() / "tf-maker-single";
    fs::create_directories(root);
    { std::ofstream file(root / "sample.bin", std::ios::binary); file << std::string(300000, 'a'); }
    auto result = MakeTorrentController::create(root / "sample.bin", 262144,
        "https://tracker.example/announce", true, {"https://seed.example/sample.bin"});
    libtorrent::bdecode_node decoded;
    libtorrent::error_code error;
    libtorrent::bdecode(result.data.data(), result.data.data() + result.data.size(), decoded, error);
    EXPECT_FALSE(error);
    EXPECT_EQ(decoded.dict_find_string_value("announce"), "https://tracker.example/announce");
    EXPECT_EQ(decoded.dict_find_dict("info").dict_find_int_value("private"), 1);
    EXPECT_EQ(result.piece_length, 262144);
    EXPECT_EQ(result.size, 300000);
    EXPECT_EQ(result.pieces, 2);
    EXPECT_EQ(result.hash.size(), 40u);
    fs::remove_all(root);
}

TEST(MakeTorrent, CreatesDirectoryTorrent)
{
    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path() / "tf-maker-directory";
    fs::create_directories(root);
    { std::ofstream file(root / "one.txt"); file << "one"; }
    { std::ofstream file(root / "two.txt"); file << "two"; }
    auto result = MakeTorrentController::create(root, 0, "", false, {});
    libtorrent::bdecode_node decoded;
    libtorrent::error_code error;
    libtorrent::bdecode(result.data.data(), result.data.data() + result.data.size(), decoded, error);
    EXPECT_FALSE(error);
    EXPECT_EQ(decoded.dict_find_dict("info").dict_find_list("files").list_size(), 2);
    EXPECT_EQ(result.size, 6);
    EXPECT_EQ(result.piece_length, 262144);
    fs::remove_all(root);
}

TEST(SystemStatsCollector, ParsesLinuxCpuCounters)
{
    const auto cpu = tf::infrastructure::SystemStatsCollector::parse_cpu(
        "cpu  100 20 30 400 10 5 3 2 0 0");
    EXPECT_EQ(cpu["total"].asUInt64(), 570u);
    EXPECT_EQ(cpu["idle"].asUInt64(), 410u);
}

TEST(SystemStatsCollector, ParsesLinuxMemoryInformation)
{
    const auto memory = tf::infrastructure::SystemStatsCollector::parse_memory(
        "MemTotal: 1000 kB\nMemFree: 100 kB\nMemAvailable: 250 kB\n");
    EXPECT_EQ(memory["total_bytes"].asUInt64(), 1024000u);
    EXPECT_EQ(memory["available_bytes"].asUInt64(), 256000u);
    EXPECT_DOUBLE_EQ(memory["percent"].asDouble(), 75.0);
}

namespace
{
// A web root of its own, so that a test can write templates
struct TemporaryWebRoot
{
    std::filesystem::path path = std::filesystem::temp_directory_path() / ("tf-web-root-test-" + std::to_string(::getpid()));
    TemporaryWebRoot()
    {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path / "templates");
        write("layout", "");
        tf::infrastructure::web::WebFiles::set_root(path);
    }
    ~TemporaryWebRoot()
    {
        tf::infrastructure::web::WebFiles::set_root("");
        std::filesystem::remove_all(path);
    }
    void write(const std::string& name, const std::string& text) const
    {
        std::ofstream(path / "templates" / (name + ".html")) << text;
    }
};
}

TEST(HtmlTemplates, FillsInValuesListsAndPartials)
{
    const TemporaryWebRoot web;
    web.write("part", "[{{name}}]");
    web.write("page", "{{name}} {{{name}}} {{json name}}"
                      "{{#items}}({{label}} of {{name}}{{^last}},{{/last}}){{/items}}{{^items}}none{{/items}}"
                      "{{#zero}}no{{/zero}}{{#words}}<{{.}}>{{/words}} {{> part}} const a = {b: {}}; ${{x: 1}}");
    Json::Value data;
    data["name"] = "<a href='x'>&\"";
    data["zero"] = 0;
    data["words"].append("one");
    data["words"].append("two");
    for (const bool last : {false, true})
    {
        Json::Value item;
        item["label"] = last ? 2 : 1;
        item["last"] = last;
        data["items"].append(item);
    }
    const std::string safe = "&lt;a href=&#39;x&#39;&gt;&amp;&quot;";
    EXPECT_EQ(tf::infrastructure::web::HtmlTemplates::render("page", data),
              safe + " <a href='x'>&\" \"\\u003ca href='x'>&\\\"\"(1 of " + safe + ",)(2 of " + safe + ")<one><two> [" +
              safe + "] const a = {b: {}}; ${{x: 1}}");
}

TEST(HtmlTemplates, ReportsMistakesAndNoticesChanges)
{
    using tf::infrastructure::web::HtmlTemplates;
    const TemporaryWebRoot web;
    web.write("missing", "{{typo}}");
    web.write("open", "{{#a}}");
    web.write("closed", "{{/a}}");
    for (const auto* name : {"missing", "open", "closed", "no_such_file"})
        EXPECT_THROW(HtmlTemplates::render(name, Json::objectValue), std::runtime_error) << name;

    web.write("page", "old");
    EXPECT_EQ(HtmlTemplates::render("page", Json::objectValue), "old");
    web.write("page", "new");
    std::filesystem::last_write_time(web.path / "templates/page.html",
                                     std::filesystem::file_time_type::clock::now() + std::chrono::seconds(5));
    EXPECT_EQ(HtmlTemplates::render("page", Json::objectValue), "new");
    EXPECT_THROW(tf::infrastructure::web::WebFiles::set_root("/no/such/place"), std::runtime_error);
}

TEST(TemplateEngine, AdminTemplateKeepsAwkwardAddressesOutOfScripts)
{
    const auto html = TemplateEngine::admin_template("[]", "[]",
        R"([{"url":"http://a/?x=');alert(1)//&y=\"z"}])", R"([{"path":"/tmp/it's"}])");
    EXPECT_NE(html.find("data-url=\"http://a/?x=&#39;);alert(1)//&amp;y=&quot;z\""), std::string::npos);
    EXPECT_NE(html.find("data-path=\"/tmp/it&#39;s\""), std::string::npos);
}

TEST(TemplateEngine, BaseTemplateProducesHtml)
{
    std::string html = TemplateEngine::base_template("Test Title", "<p>Hello</p>");

    EXPECT_NE(html.find("<!DOCTYPE html>"), std::string::npos);
    EXPECT_NE(html.find("<title>Test Title</title>"), std::string::npos);
    EXPECT_NE(html.find("<p>Hello</p>"), std::string::npos);
    EXPECT_NE(html.find("/css/style.css"), std::string::npos);
}

TEST(TemplateEngine, LoginTemplateHasForm)
{
    std::string html = TemplateEngine::login_template("Enter username", "Enter password");

    EXPECT_NE(html.find("<!DOCTYPE html>"), std::string::npos);
    EXPECT_NE(html.find("FetchStation"), std::string::npos);
    EXPECT_NE(html.find("<form"), std::string::npos);
    EXPECT_NE(html.find("name=\"username\""), std::string::npos);
    EXPECT_NE(html.find("name=\"password\""), std::string::npos);
    EXPECT_NE(html.find("type=\"submit\""), std::string::npos);
    EXPECT_NE(html.find("Enter username"), std::string::npos);
    EXPECT_NE(html.find("Enter password"), std::string::npos);
}

TEST(TemplateEngine, DashboardTemplateShowsTransfers)
{
    std::vector<std::string> ids = {"t1", "t2"};
    std::vector<std::string> sources = {"magnet:?xt=urn:btih:abc", "https://example.com/file.zip"};
    std::vector<std::string> dests = {"/downloads", "/downloads"};
    std::vector<std::string> statuses = {"Running", "Queued"};

    std::string html = TemplateEngine::dashboard_template(ids, sources, dests, statuses);

    EXPECT_NE(html.find("Transfers"), std::string::npos);
    EXPECT_NE(html.find("t1"), std::string::npos);
    EXPECT_NE(html.find("t2"), std::string::npos);
    EXPECT_NE(html.find("Running"), std::string::npos);
    EXPECT_NE(html.find("Queued"), std::string::npos);
    EXPECT_NE(html.find("data-stat=\"running\">1<"), std::string::npos);
    EXPECT_NE(html.find("data-stat=\"queued\">1<"), std::string::npos);
    EXPECT_NE(html.find("/js/sse-client.js"), std::string::npos);
}

TEST(TemplateEngine, DashboardSaysWhyATransferWaits)
{
    const auto html = TemplateEngine::dashboard_template({"t1", "t2"}, {"a", "b"}, {"/downloads", "/downloads"},
        {"Paused", "Paused"}, "", "", "{}", 0, 0, "", {"Not enough <space>", ""});
    EXPECT_NE(html.find("<small class=\"wait-reason\">Not enough &lt;space&gt;</small>"), std::string::npos);
    EXPECT_EQ(html.find("wait-reason", html.find("wait-reason") + 1), std::string::npos);
}

TEST(TemplateEngine, DashboardFiltersAndFreeSpace)
{
    const auto html = TemplateEngine::dashboard_template(
        {"t1", "t2"}, {"source1", "source2"}, {"/downloads", "/downloads"},
        {"Running", "Seeding"}, "", "", "{}", 0, 0, "", {}, {"/dir?path=Films", "/dir"}, "30.0 TB");

    EXPECT_NE(html.find("data-status=\"running\" data-folder=\"/dir?path=Films\""), std::string::npos);
    EXPECT_NE(html.find("data-status=\"seeding\" data-folder=\"/dir\""), std::string::npos);
    EXPECT_NE(html.find("data-stat=\"all\">2<"), std::string::npos);
    EXPECT_NE(html.find("data-stat=\"seeding\">1<"), std::string::npos);
    EXPECT_NE(html.find("data-filter=\"paused\" aria-pressed=\"false\" hidden"), std::string::npos);
    EXPECT_NE(html.find("<b>30.0 TB</b> free"), std::string::npos);
    EXPECT_NE(html.find("id=\"toggle-auto-refresh\""), std::string::npos);
    EXPECT_NE(html.find("Auto-refresh: On"), std::string::npos);
}

TEST(StaticAssets, DashboardRefreshAndFilterFeatures)
{
    tf::infrastructure::web::StaticAssetServer assets;
    const auto js = assets.serve_sse_client();

    EXPECT_NE(js.find("stats.num_seeds"), std::string::npos);
    EXPECT_NE(js.find("stats.eta_seconds"), std::string::npos);
    EXPECT_NE(js.find("STATUS_AFTER_EVENT[event.type]"), std::string::npos);
    EXPECT_NE(js.find("showWaitReason(transferId, badge, status)"), std::string::npos);
    EXPECT_NE(js.find("applyTransferFilter()"), std::string::npos);
    EXPECT_NE(js.find("sessionStorage.setItem(filterKey"), std::string::npos);
    EXPECT_NE(js.find("localStorage.setItem(autoRefreshKey"), std::string::npos);
    EXPECT_NE(js.find("setInterval(() =>"), std::string::npos);
    EXPECT_NE(js.find("}, 10000)"), std::string::npos);
    EXPECT_NE(js.find("clearInterval(dashboardRefreshTimer)"), std::string::npos);
}

TEST(TemplateEngine, DashboardTemplateEmptyTransfers)
{
    std::string html = TemplateEngine::dashboard_template({}, {}, {}, {});

    EXPECT_NE(html.find("Transfers"), std::string::npos);
    EXPECT_NE(html.find("data-stat=\"running\">0<"), std::string::npos);
    EXPECT_NE(html.find("data-stat=\"queued\">0<"), std::string::npos);
    EXPECT_NE(html.find("data-stat=\"completed\" data-not-listed=\"0\">0<"), std::string::npos);
}

TEST(TemplateEngine, AdminTemplateShowsUsers)
{
    std::string users_json = R"([{"username":"admin","role":"Admin"},{"username":"user1","role":"User"}])";
    std::string protocols_json = R"([{"name":"BitTorrent","enabled":true}])";
    std::string rss_json = R"([])";
    std::string watch_json = R"([])";

    std::string html = TemplateEngine::admin_template(users_json, protocols_json, rss_json, watch_json);

    EXPECT_NE(html.find("Administration"), std::string::npos);
    EXPECT_NE(html.find("admin"), std::string::npos);
    EXPECT_NE(html.find("user1"), std::string::npos);
    EXPECT_NE(html.find("BitTorrent"), std::string::npos);

    html = TemplateEngine::admin_template(R"([{"username":"ann","storage_limit_gb":50,"storage":"1.5 GB of 50 GB"}])", "[]", "[]", "[]");
    EXPECT_NE(html.find("data-storage-limit=\"50\""), std::string::npos);
    EXPECT_NE(html.find("1.5 GB of 50 GB"), std::string::npos);
}

TEST(TemplateEngine, TransferDetailShowsStatusAndPartsOfOneTransfer)
{
    TemplateEngine::TransferDetails details{"Night Train (2021)", {"1080p"}, "Torrent", "2026-01-01T12:00Z", "2026-01-01 12:00", "Movies"};
    const std::string html = TemplateEngine::transfer_detail_template(
        "transfer-123", "Night.Train.2021.1080p", "magnet:?xt=urn:btih:abc&dn=Night", "Running", details,
        "alice", "csrf-token", "", "/dir?path=Movies", R"({"state":"downloading"})");

    for (const char* tab : {"overview", "files", "peers", "settings", "log"})
    {
        EXPECT_NE(html.find(std::string("data-tab=\"") + tab + "\""), std::string::npos) << tab;
        EXPECT_NE(html.find(std::string("id=\"") + tab + "\" class=\"tab-section"), std::string::npos) << tab;
    }
    for (const char* text : {"data-transfer-id=\"transfer-123\"", "data-status=\"running\"", "title=\"Night.Train.2021.1080p\">Night Train (2021)</h1>",
                             "<span>1080p</span>", "href=\"/dir?path=Movies\">Movies</a>", "magnet:?xt=urn:btih:abc&amp;dn=Night",
                             "2026-01-01 12:00", "{\"state\":\"downloading\"}", "id=\"transfer-settings\"", "max-download-rate",
                             "max-upload-rate", "max-connections", "seed-ratio-limit", "completion-activity"})
        EXPECT_NE(html.find(text), std::string::npos) << text;

    // Other downloads have no peers, and only one limit
    details.kind = "Direct download";
    const std::string web = TemplateEngine::transfer_detail_template("id", "a.zip", "https://example.com/a.zip", "Completed", details);
    for (const char* text : {"data-tab=\"peers\"", "max-upload-rate", "max-connections", "seed-ratio-limit", "stop_seeding"})
        EXPECT_EQ(web.find(text), std::string::npos) << text;
    EXPECT_NE(web.find("max-download-rate"), std::string::npos);
}

TEST(StaticAssets, TransferTabsHaveStylesAndLazyLoadingFunctions)
{
    StaticAssetServer server;
    const auto css = server.serve_css();
    const auto js = server.serve_sse_client();
    for (const char* selector : {".tab-nav", ".tab-link.active", ".tab-section.active",
                                 ".progress-bar-container", ".progress-bar-fill",
                                 ".stats-grid", ".stat-card", ".settings-form",
                                 ".detail-head", ".trend-plot", ".checksums"})
        EXPECT_NE(css.find(selector), std::string::npos) << selector;
    for (const char* function : {"function switchTab(", "function loadTabData(",
                                  "function formatBytes(", "function formatSpeed(",
                                  "function drawTrend(", "function updatePeersPanel(",
                                  "function updateFilesPanel(", "function updateLogPanel(",
                                  "function saveSettings("})
        EXPECT_NE(js.find(function), std::string::npos) << function;
}

TEST(StaticAssets, CssContainsDesignSystem)
{
    StaticAssetServer server;
    std::string css = server.serve_css();

    EXPECT_NE(css.find(".nav-bar"), std::string::npos);
    EXPECT_NE(css.find(".transfer-table"), std::string::npos);
    EXPECT_NE(css.find(".status-badge"), std::string::npos);
    EXPECT_NE(css.find(".login-container"), std::string::npos);
    EXPECT_NE(css.find(".btn-primary"), std::string::npos);
    EXPECT_NE(css.find(".add-panel"), std::string::npos);
    EXPECT_NE(css.find(".admin-section"), std::string::npos);
    EXPECT_NE(css.find(".sse-dot"), std::string::npos);
}

TEST(StaticAssets, JsSseClientHasEventSource)
{
    StaticAssetServer server;
    std::string js = server.serve_sse_client();

    EXPECT_NE(js.find("TransferEventStream"), std::string::npos);
    EXPECT_NE(js.find("EventSource"), std::string::npos);
    EXPECT_NE(js.find("connect()"), std::string::npos);
    EXPECT_NE(js.find("subscribe(callback)"), std::string::npos);
    EXPECT_NE(js.find("/api/events"), std::string::npos);
    EXPECT_NE(js.find("status-badge"), std::string::npos);
}

TEST(SharedControllerBase, StatusToString)
{
    EXPECT_STREQ(SharedControllerBase::status_to_string(tf::domain::TransferStatus::Queued), "Queued");
    EXPECT_STREQ(SharedControllerBase::status_to_string(tf::domain::TransferStatus::Running), "Running");
    EXPECT_STREQ(SharedControllerBase::status_to_string(tf::domain::TransferStatus::Paused), "Paused");
    EXPECT_STREQ(SharedControllerBase::status_to_string(tf::domain::TransferStatus::Completed), "Completed");
    EXPECT_STREQ(SharedControllerBase::status_to_string(tf::domain::TransferStatus::Failed), "Failed");
}

TEST(SharedControllerBase, TemplateEngineSingleton)
{
    auto& engine1 = SharedControllerBase::get_template_engine();
    auto& engine2 = SharedControllerBase::get_template_engine();
    EXPECT_EQ(&engine1, &engine2);
}
TEST(StaticAssets, WebSocketClientReconnectsAndFallsBackToSse)
{
    StaticAssetServer assets;
    const auto js = assets.serve_sse_client();
    EXPECT_NE(js.find("new WebSocket("), std::string::npos);
    EXPECT_NE(js.find("tf-ws-path"), std::string::npos);
    EXPECT_NE(js.find("new EventSource(this.endpoint)"), std::string::npos);
    EXPECT_NE(js.find("Math.min(1000 * 2 ** this.reconnectAttempts, 30000)"),
              std::string::npos);
    EXPECT_NE(js.find("case 'transfer_event'"), std::string::npos);
}

TEST(TemplateEngine, WebSocketEndpointIsAdvertisedOnAuthenticatedPages)
{
    const auto html = TemplateEngine::page_template("Transfers", "<p>Test</p>");
    EXPECT_NE(html.find("name=\"tf-ws-path\" content=\"/ws\""),
              std::string::npos);
}


TEST(WebSocketClientState, SubscriptionsFilterTransferEvents)
{
    WebSocketClientState state;

    // An empty subscription set receives all transfer events.
    EXPECT_TRUE(state.accepts("transfer-a"));
    EXPECT_TRUE(state.accepts("transfer-b"));

    state.subscribe("transfer-a");
    EXPECT_TRUE(state.accepts("transfer-a"));
    EXPECT_FALSE(state.accepts("transfer-b"));

    state.subscribe("transfer-b");
    EXPECT_TRUE(state.accepts("transfer-a"));
    EXPECT_TRUE(state.accepts("transfer-b"));

    state.unsubscribe("transfer-a");
    EXPECT_FALSE(state.accepts("transfer-a"));
    EXPECT_TRUE(state.accepts("transfer-b"));

    state.unsubscribe("transfer-b");
    EXPECT_TRUE(state.accepts("transfer-a"));
    EXPECT_TRUE(state.accepts("transfer-b"));
}

TEST(WebSocketClientState, DuplicateSubscriptionsAreIdempotent)
{
    WebSocketClientState state;

    state.subscribe("transfer-a");
    state.subscribe("transfer-a");
    EXPECT_EQ(state.subscribed_transfers.size(), 1u);

    state.unsubscribe("transfer-a");
    EXPECT_TRUE(state.subscribed_transfers.empty());

    state.unsubscribe("transfer-a");
    EXPECT_TRUE(state.subscribed_transfers.empty());
}

#include <fstream>
#include <filesystem>
#include <sstream>

TEST(FileManagerSfv, ParsesCommentsWhitespaceAndFilenamesWithSpaces)
{
    std::istringstream input("; comment\n\nhello.txt 3610A686\r\nmy movie.mkv 00000000\n");
    const auto entries = FileManagerController::parse_sfv(input);
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0].name, "hello.txt");
    EXPECT_EQ(entries[0].expected, 0x3610A686u);
    EXPECT_EQ(entries[1].name, "my movie.mkv");
    EXPECT_EQ(entries[1].expected, 0u);
}

TEST(FileManagerSfv, RejectsInvalidAndCorruptLines)
{
    for (const char* bad : {"hello.txt\n", "hello.txt GGGGGGGG\n",
                             "hello.txt 1234\n", "hello.txt 123456789\n",
                             "hello.txt FFFFFFFZ\n"})
    {
        std::istringstream input(bad);
        EXPECT_THROW(FileManagerController::parse_sfv(input), std::invalid_argument);
    }
}

TEST(FileManagerSfv, CalculatesKnownCrc32AndReportsMissingFile)
{
    const auto path = std::filesystem::temp_directory_path() / "tf-file-manager-crc-test.txt";
    {
        std::ofstream output(path, std::ios::binary);
        output << "hello";
    }
    ASSERT_EQ(FileManagerController::file_crc32(path), 0x3610A686u);
    std::filesystem::remove(path);
    EXPECT_FALSE(FileManagerController::file_crc32(path).has_value());
}

TEST(TemplateEngine, TorrentUploadSupportsMultipleFiles)
{
    const auto html = TemplateEngine::dashboard_template({}, {}, {}, {});
    EXPECT_NE(html.find("id=\"torrent-file-input\""), std::string::npos);
    EXPECT_NE(html.find("multiple class=\"upload-input\""), std::string::npos);
}

TEST(TemplateEngine, MetadataDownloadOnlyForBitTorrentSources)
{
    // The page shows a readable name, so the link itself decides.
    for (const std::string link : {"magnet:?xt=urn:btih:abc", "/tmp/example.torrent"})
    {
        const auto html = TemplateEngine::transfer_detail_template(
            "torrent-1", "Example", link, "Queued");
        EXPECT_NE(html.find("data-torrent"), std::string::npos) << "its files have priorities";
        // Only an uploaded file can be given back.
        EXPECT_EQ(html.find("/api/transfers/torrent-1/metadata") != std::string::npos, link.starts_with("/")) << link;
    }
    const auto html = TemplateEngine::transfer_detail_template(
        "http-1", "file.zip", "https://example.org/file.zip", "Queued");
    EXPECT_EQ(html.find("/metadata"), std::string::npos);
    EXPECT_EQ(html.find("data-torrent"), std::string::npos);
}

TEST(StaticAssets, TorrentUploadProcessesEachFileSeparately)
{
    StaticAssetServer server;
    const auto js = server.serve_sse_client();
    EXPECT_NE(js.find("Array.from(dropped || fileInput?.files || [])"), std::string::npos);
    EXPECT_NE(js.find("for (const file of files)"), std::string::npos);
    EXPECT_NE(js.find("formData.append('torrent_file', file)"), std::string::npos);
    EXPECT_NE(js.find("results.join(' | ')"), std::string::npos);
}


TEST(AdminDiagnostics, RejectsTraversalAndUnsafeLogNames)
{
    using tf::infrastructure::web::AdminDiagnosticsController;
    EXPECT_TRUE(AdminDiagnosticsController::safe_log_name("server.log"));
    EXPECT_TRUE(AdminDiagnosticsController::safe_log_name("server log.1"));
    for (const auto* name : {"", ".", "..", "../secret", "sub/file", "sub\\\\file"})
        EXPECT_FALSE(AdminDiagnosticsController::safe_log_name(name)) << name;
}

TEST(AdminDiagnostics, LogViewerKeepsOnlyLastThousandLines)
{
    using tf::infrastructure::web::AdminDiagnosticsController;
    std::stringstream input;
    for (int i = 0; i < 1200; ++i)
        input << "entry-" << i << '\n';
    const auto output = AdminDiagnosticsController::tail_lines(input);
    EXPECT_EQ(output.find("entry-199\n"), std::string::npos);
    EXPECT_EQ(output.find("entry-200\n"), 0u);
    EXPECT_NE(output.find("entry-1199\n"), std::string::npos);
    EXPECT_EQ(std::count(output.begin(), output.end(), '\n'), 1000);
}

TEST(AdminDiagnostics, FlushHookCanBeInvoked)
{
    tf::infrastructure::web::AdminDiagnosticsController::invalidate_template_cache();
    SUCCEED();
}

TEST(AdminProcesses, RejectsUnsafePid)
{
    using tf::infrastructure::LinuxProcessCollector;
    EXPECT_TRUE(LinuxProcessCollector::valid_pid("123"));
    for (const auto* pid : {"", "0", "../123", "1/2", "-42", "12abc"})
        EXPECT_FALSE(LinuxProcessCollector::valid_pid(pid)) << pid;
}

TEST(AdminProcesses, ListsOnlyConfiguredProcessesFromMockProc)
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("tf-proc-test-" + std::to_string(::getpid()));
    fs::create_directories(root / "123");
    fs::create_directories(root / "456");
    {
        std::ofstream(root / "uptime") << "1000.0 0.0\n";
        std::ofstream(root / "meminfo") << "MemTotal: 100000 kB\n";
        auto write_stat = [&](const char* pid, const char* name) {
            std::ofstream out(root / pid / "stat");
            out << pid << " (" << name << ") S";
            for (int i = 4; i <= 52; ++i)
                out << ' ' << (i == 14 ? 100 : i == 22 ? 100 : i == 24 ? 10 : 0);
            out << '\n';
        };
        write_stat("123", "rtorrent");
        write_stat("456", "other");
    }
    tf::infrastructure::LinuxProcessCollector collector(root);
    const auto processes = collector.list({"rtorrent"});
    ASSERT_EQ(processes.size(), 1u);
    EXPECT_EQ(processes[0]["pid"].asUInt(), 123u);
    EXPECT_EQ(processes[0]["name"].asString(), "rtorrent");
    EXPECT_TRUE(processes[0]["cpu_percent"].isNumeric());
    EXPECT_TRUE(processes[0]["memory_percent"].isNumeric());
    EXPECT_TRUE(processes[0]["elapsed_seconds"].isNumeric());
    EXPECT_FALSE(collector.allowed_process("456", {"rtorrent"}));
    EXPECT_TRUE(collector.allowed_process("123", {"rtorrent"}));
    fs::remove_all(root);
}


TEST(TemplateEngine, DetailPageExplainsFailures)
{
    using tf::infrastructure::web::TemplateEngine;
    EXPECT_NE(TemplateEngine::transfer_detail_template("id", "a", "https://a", "Failed", {}, "u", "", "disk <full>").find("disk &lt;full&gt;"), std::string::npos);
    EXPECT_NE(TemplateEngine::transfer_detail_template("id", "a", "https://a", "Running").find("id=\"detail-problem\" hidden"), std::string::npos);
}

TEST(TemplateEngine, AdminPageShowsWhichProtocolsAreEnabled)
{
    const auto html = TemplateEngine::admin_template("[]",
        R"([{"enabled":true,"name":"YouTube"},{"enabled":false,"name":"eD2k"}])", "[]", "[]");
    EXPECT_NE(html.find(">YouTube</span><span class=\"badge badge-success\">On<"), std::string::npos);
    EXPECT_NE(html.find(">eD2k</span><span class=\"badge badge-neutral\">Off<"), std::string::npos);
}

TEST(TemplateEngine, DashboardCountsFinishedTransfersThatItDoesNotList)
{
    const auto html = TemplateEngine::dashboard_template({}, {}, {}, {}, "", "", "{}", 3, 1);
    EXPECT_NE(html.find("data-stat=\"completed\" data-not-listed=\"3\">3<"), std::string::npos);
    EXPECT_NE(html.find("data-stat=\"failed\" data-not-listed=\"1\">1<"), std::string::npos);
    EXPECT_NE(html.find("No active transfers"), std::string::npos);
}

TEST(TemplateEngine, DashboardShowsSeedingTransfers)
{
    const auto html = TemplateEngine::dashboard_template({"seed1"}, {"Film"}, {"/downloads"}, {"Seeding"}, "", "", "{}", 2, 0);
    EXPECT_NE(html.find("status-badge status-seeding\">Seeding<"), std::string::npos);
    EXPECT_NE(html.find("data-stat=\"completed\" data-not-listed=\"2\">3<"), std::string::npos);
    EXPECT_EQ(html.find("No active transfers"), std::string::npos);
}

TEST(DashboardController, LinksToTheFolderOfATransfer)
{
    const auto root = std::filesystem::temp_directory_path() / ("fs-folder-link-" + std::to_string(::getpid()));
    std::filesystem::create_directories(root / "Films" / "A & B");
    const auto link = &tf::infrastructure::web::DashboardController::folder_link;
    tf::domain::Transfer transfer;
    transfer.destination = (root / "Films").string();
    EXPECT_EQ(link(root, transfer), "/dir?path=Films");
    transfer.output_path = (root / "Films" / "A & B").string();
    EXPECT_EQ(link(root, transfer), "/dir?path=Films/A%20%26%20B");
    transfer.output_path = (root / "Films" / "film.mkv").string();
    EXPECT_EQ(link(root, transfer), "/dir?path=Films");
    transfer.output_path.clear();
    transfer.destination = root.string();
    EXPECT_EQ(link(root, transfer), "/dir");
    transfer.destination = "/etc";
    EXPECT_EQ(link(root, transfer), "/dir");
    std::filesystem::remove_all(root);
}

TEST(TemplateEngine, DashboardKeepsLongNamesWhole)
{
    std::string name;
    for (int i = 0; i < 50; ++i) name += "\u5f71";
    const auto html = TemplateEngine::dashboard_template({"t1"}, {name}, {"/downloads"}, {"Running"});
    EXPECT_NE(html.find(">" + name + "</a>"), std::string::npos);
    EXPECT_EQ(SharedControllerBase::display_name("a" + name), "a" + name.substr(0, 54) + "...");  // Cut between characters
}

TEST(TemplateEngine, DashboardTellsMoreAboutATransfer)
{
    TemplateEngine::TransferDetails details{"Paper Plane (2026)", {"1080p", "<b>"}, "Torrent", "2026-01-02T03:04Z", "2026-01-02 03:04 UTC", "Films/New"};
    const auto html = TemplateEngine::dashboard_template({"t1", "t2"}, {"Paper.Plane.2026.1080p", "plain.iso"}, {"/d", "/d"},
        {"Running", "Queued"}, "", "", "{}", 0, 0, "", {}, {}, "", {details, {}}, 3);
    EXPECT_NE(html.find("title=\"Paper.Plane.2026.1080p\">Paper Plane (2026)</a>"), std::string::npos);
    EXPECT_NE(html.find("<span>1080p</span><span>&lt;b&gt;</span>"), std::string::npos);
    EXPECT_NE(html.find("<time data-timestamp=\"2026-01-02T03:04Z\">2026-01-02 03:04 UTC</time>"), std::string::npos);
    EXPECT_NE(html.find("<span>In Films/New</span>"), std::string::npos);
    EXPECT_NE(html.find("data-slots=\"3\""), std::string::npos);
    EXPECT_NE(html.find("title=\"plain.iso\">plain.iso</a>"), std::string::npos);
    EXPECT_EQ(html.find("tag-cell", html.find("tag-cell") + 1), std::string::npos);
}

TEST(DashboardController, DescribesTransfers)
{
    using tf::infrastructure::web::DashboardController;
    const auto root = std::filesystem::temp_directory_path() / ("fs-details-" + std::to_string(::getpid()));
    std::filesystem::create_directories(root / "Films");
    tf::domain::Transfer transfer;
    transfer.source = "magnet:?xt=urn:btih:abc";
    transfer.destination = (root / "Films").string();
    transfer.created_at = std::chrono::system_clock::time_point(std::chrono::seconds(1767323045));
    auto details = DashboardController::details_of(root, transfer, "Paper.Plane.2026.1080p.BluRay-GRP");
    EXPECT_EQ(details.title, "Paper Plane (2026)");
    EXPECT_EQ(details.tags, (std::vector<std::string>{"1080p", "Blu-ray"}));
    EXPECT_EQ(details.kind, "Torrent");
    EXPECT_EQ(details.added, "2026-01-02T03:04Z");
    EXPECT_EQ(details.folder, "Films");
    EXPECT_EQ(DashboardController::folder_name(root, root.string()), "");
    EXPECT_EQ(DashboardController::folder_name(root, "/etc"), "");

    // Two that would look the same keep their full names, a third does not
    std::vector all{details, details, DashboardController::details_of(root, transfer, "Paper.Plane.2026.720p.WEBRip-GRP")};
    DashboardController::tell_apart(all);
    EXPECT_EQ(all[0].title, "");
    EXPECT_EQ(all[1].title, "");
    EXPECT_EQ(all[2].title, "Paper Plane (2026)");
    std::filesystem::remove_all(root);
}

TEST(ReleaseTitle, ReadsNamesOfFilmsAndSeries)
{
    using tf::infrastructure::ReleaseTitleReader;
    using Tags = std::vector<std::string>;
    const auto check = [](std::string_view name, const std::string& title, const Tags& tags) {
        const auto result = ReleaseTitleReader::read(name);
        ASSERT_TRUE(result.has_value()) << name;
        EXPECT_EQ(result->title, title) << name;
        EXPECT_EQ(result->tags, tags) << name;
    };
    check("【example.com】星河列车[简繁英字幕].Star.River.Train.2026.1080p.BluRay.x264.Atmos-GRP", "星河列车 Star River Train (2026)",
          {"1080p", "Blu-ray", "H.264", "Dolby Atmos", "简繁英字幕"});
    check("The.Dark.Web.2018.2160p.UHD.BluRay.x265.10bit.HDR10+.DTS-HD.MA.5.1-GRP", "The Dark Web (2018)",
          {"4K", "Blu-ray", "H.265", "10-bit", "HDR10+", "DTS-HD"});
    check("1917.2019.1080p.WEB-DL.DDP5.1.H.264.mkv", "1917 (2019)", {"1080p", "WEB-DL", "Dolby Digital+", "H.264"});
    check("Blade.Runner.2049.2017.1080p", "Blade Runner 2049 (2017)", {"1080p"});
    check("Dr. Strangelove 1964 1080p", "Dr. Strangelove (1964)", {"1080p"});
    check("Film.2019.Extended.Cut.1080p", "Film (2019) Extended Cut", {"1080p"});
    check("S.W.A.T.2017.S01E02.Cuchillo.1080p.AMZN.WEB-DL", "S.W.A.T (2017) S01E02 Cuchillo", {"1080p", "WEB-DL"});
    check("Show.S01E01-E08.720p", "Show S01E01-E08", {"720p"});
    check("Late.Show.2024.05.12.1080p", "Late Show 2024-05-12", {"1080p"});
    check("[SubsPlease] Some Anime - 05 (1080p) [ABCD1234].mkv", "Some Anime - 05", {"1080p"});
    check("[Paper Plane] 2019 1080p", "Paper Plane (2019)", {"1080p"});
    check("片名.2026.第02集.1080p.WEB-DL", "片名 (2026) 第02集", {"1080p", "WEB-DL"});
}

TEST(ReleaseTitle, LeavesOtherNamesAlone)
{
    using tf::infrastructure::ReleaseTitleReader;
    for (const auto* name : {"", "ubuntu-24.04-desktop-amd64.iso", "holiday photos 2024.zip", "4K.Video.Downloader.2024.x64", "S01E02.mkv",
                             "[]", "【", "[", "......1080p", "BT: 1111111111111111",
                             // The part that tells them apart would be lost
                             "Film.2010.1080p.BluRay.CD1", "片名.2026.1080p.第02集", "[Group][Title][1080p][01]"})
        EXPECT_FALSE(ReleaseTitleReader::read(name).has_value()) << name;
    EXPECT_FALSE(ReleaseTitleReader::read(std::string(10000, 'a') + ".2020.1080p").has_value());
}

TEST(SharedControllerBase, NamesTransfersForPeople)
{
    const auto name = &SharedControllerBase::display_name;
    EXPECT_EQ(name("https://www.youtube.com/watch?v=jNQXAC9IVRw"), "YouTube: jNQXAC9IVRw");
    EXPECT_EQ(name("https://youtu.be/jNQXAC9IVRw?t=3"), "YouTube: jNQXAC9IVRw");
    EXPECT_EQ(name("ed2k://|file|My%20File.iso|123|0123456789ABCDEF0123456789ABCDEF|/"), "My File.iso");
    EXPECT_EQ(name("magnet:?xt=urn:btih:abc&dn=Big%20Buck%20Bunny&tr=x"), "Big Buck Bunny");
    EXPECT_EQ(name("https://example.com/files/a.zip?x=1"), "a.zip");

    tf::domain::Transfer transfer;
    transfer.source = "https://youtu.be/jNQXAC9IVRw";
    transfer.output_path = "/downloads/Me at the zoo.mp4";
    EXPECT_EQ(SharedControllerBase::transfer_name(transfer), "YouTube: jNQXAC9IVRw");
    transfer.status = tf::domain::TransferStatus::Completed;
    EXPECT_EQ(SharedControllerBase::transfer_name(transfer), "Me at the zoo.mp4");

    EXPECT_EQ(SharedControllerBase::human_size(0), "0 B");
    EXPECT_EQ(SharedControllerBase::human_size(10485760), "10.0 MB");
    EXPECT_EQ(SharedControllerBase::format_time(1735689600), "2025-01-01 00:00 UTC");
}
