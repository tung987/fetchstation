#include <gtest/gtest.h>

#include "application/default_authentication_service.hpp"
#include "application/default_transfer_manager.hpp"
#include "application/default_transfer_service.hpp"
#include "application/in_memory_queue_manager.hpp"
#include "infrastructure/events/in_memory_event_bus.hpp"
#include "infrastructure/persistence/schema_manager.hpp"
#include "infrastructure/persistence/sqlite_activity_logger.hpp"
#include "infrastructure/web/activity_controller.hpp"
#include "infrastructure/persistence/sqlite_database.hpp"
#include "infrastructure/persistence/sqlite_session_repository.hpp"
#include "infrastructure/persistence/sqlite_transfer_repository.hpp"
#include "infrastructure/persistence/sqlite_stats_repository.hpp"
#include "infrastructure/web/stats_controller.hpp"
#include "infrastructure/web/server_monitor_controller.hpp"
#include "infrastructure/persistence/sqlite_user_repository.hpp"
#include "infrastructure/persistence/sqlite_user_settings_repository.hpp"
#include "infrastructure/security/argon2id_password_hasher.hpp"
#include "infrastructure/security/tls_certificate.hpp"
#include "infrastructure/web/auth_controller.hpp"
#include "infrastructure/web/profile_controller.hpp"
#include "infrastructure/web/user_cookie_controller.hpp"
#include "infrastructure/persistence/sqlite_user_cookie_repository.hpp"
#include "infrastructure/web/dashboard_controller.hpp"
#include "infrastructure/web/directory_browser_controller.hpp"
#include "infrastructure/web/file_tools_controller.hpp"
#include "infrastructure/web/file_manager_controller.hpp"
#include "infrastructure/web/event_stream_controller.hpp"
#include "infrastructure/web/health_controller.hpp"
#include "infrastructure/web/history_controller.hpp"
#include "infrastructure/web/message_controller.hpp"
#include "infrastructure/persistence/sqlite_message_repository.hpp"
#include "infrastructure/web/login_controller.hpp"
#include "infrastructure/web/security_gate.hpp"
#include "infrastructure/web/static_asset_controller.hpp"
#include "infrastructure/web/transfer_controller.hpp"
#include "infrastructure/web/transfer_detail_controller.hpp"
#include "infrastructure/web/rss_reader_controller.hpp"
#include "infrastructure/web/transfer_rss_controller.hpp"
#include "infrastructure/web/backup_controller.hpp"
#include "infrastructure/web/maintenance_controller.hpp"
#include "infrastructure/web/admin_diagnostics_controller.hpp"
#include "infrastructure/persistence/sqlite_remember_token_repository.hpp"
#include "infrastructure/persistence/sqlite_backup.hpp"
#include "infrastructure/persistence/sqlite_maintenance.hpp"
#include "infrastructure/persistence/sqlite_file_checksum_repository.hpp"
#include "application/file_checksum_service.hpp"
#include "infrastructure/web/admin_controller.hpp"
#include "infrastructure/web/admin_settings_controller.hpp"
#include "application/admin_settings.hpp"
#include "infrastructure/persistence/sqlite_admin_settings_repository.hpp"
#include "infrastructure/web/shared_controller_base.hpp"
#include "infrastructure/web/search_controller.hpp"
#include "infrastructure/web/make_torrent_controller.hpp"

#include <drogon/drogon.h>
#include <curl/curl.h>
#include <memory>
#include <filesystem>
#include <fstream>
#include <string>

// Integration tests that spin up a real Drogon server on a random port,
// make HTTP requests via libcurl, and verify response structure.

namespace
{


class MockTorrentSearchEngine : public tf::application::TorrentSearchEngine
{
public:
    std::string name() const override { return "Mock"; }

    std::vector<tf::application::SearchResult> search(
        const std::string& query) override
    {
        if (query == "many")
        {
            std::vector<tf::application::SearchResult> results(60, {"Known", "magnet:?xt=urn:btih:1", 1, 5, 1, "Mock"});
            results.insert(results.end(), 30, {"Unknown", "magnet:?xt=urn:btih:2", 0, -1, -1, "Mock"});
            return results;
        }
        if (query != "ubuntu") return {};
        return {
            {"Ubuntu slow", "magnet:?xt=urn:btih:1111111111111111111111111111111111111111",
             1024, 3, 2, "Mock"},
            {"Ubuntu fast", "magnet:?xt=urn:btih:2222222222222222222222222222222222222222",
             2048, 100, 5, "Mock"}
        };
    }
};

struct TestFixture
{
    std::unique_ptr<tf::infrastructure::persistence::SqliteDatabase> database;
    std::unique_ptr<tf::infrastructure::persistence::SqliteUserRepository> user_repo;
    std::unique_ptr<tf::infrastructure::persistence::SqliteAdminSettingsRepository> admin_settings_repo;
    std::unique_ptr<tf::application::AdminSettings> admin_settings;
    std::unique_ptr<tf::infrastructure::persistence::SqliteUserSettingsRepository> settings_repo;
    std::unique_ptr<tf::infrastructure::persistence::SqliteSessionRepository> session_repo;
    std::unique_ptr<tf::infrastructure::persistence::SqliteTransferRepository> transfer_repo;
    std::unique_ptr<tf::infrastructure::persistence::SqliteStatsRepository> stats_repo;
    std::unique_ptr<tf::infrastructure::persistence::SqliteMessageRepository> message_repo;
    std::unique_ptr<tf::infrastructure::persistence::SqliteUserCookieRepository> cookie_repo;
    std::unique_ptr<tf::infrastructure::persistence::SqliteActivityLogger> activity_logger;
    std::unique_ptr<tf::infrastructure::security::Argon2IdPasswordHasher> hasher;
    std::unique_ptr<tf::application::InMemoryQueueManager> queue;
    std::unique_ptr<tf::infrastructure::events::InMemoryEventBus> event_bus;
    std::unique_ptr<tf::application::DefaultTransferManager> transfer_manager;
    std::unique_ptr<tf::application::DefaultAuthenticationService> auth_service;
    std::unique_ptr<tf::application::DefaultTransferService> transfer_service;
    std::unique_ptr<tf::application::TransferScheduler> monitor_scheduler;
    std::unique_ptr<tf::application::FileCopier> copier;

    std::unique_ptr<tf::infrastructure::persistence::SqliteRememberTokenRepository> remember_tokens;
    std::unique_ptr<tf::infrastructure::persistence::SqliteBackup> backup_service;
    std::unique_ptr<tf::infrastructure::persistence::SqliteMaintenance> maintenance;
    std::unique_ptr<tf::infrastructure::persistence::SqliteFileChecksumRepository> checksum_cache;
    std::unique_ptr<tf::application::FileChecksumService> checksum_service;
    std::unique_ptr<tf::infrastructure::persistence::SqliteRssRepository> rss_repo;
    std::unique_ptr<tf::infrastructure::RssDownloader> rss_downloader;
    std::filesystem::path backup_directory;
    std::filesystem::path upload_directory;
    const std::filesystem::path download_directory = std::filesystem::temp_directory_path() / "tf-web-integration-downloads";
    std::unique_ptr<tf::application::TransferLogger> transfer_logger;
    std::string session_cookie;
    std::string csrf_token;

    void setup()
    {
        database = std::make_unique<tf::infrastructure::persistence::SqliteDatabase>(":memory:");
        tf::infrastructure::persistence::SchemaManager::initialize(*database);

        user_repo = std::make_unique<tf::infrastructure::persistence::SqliteUserRepository>(*database);
        admin_settings_repo = std::make_unique<tf::infrastructure::persistence::SqliteAdminSettingsRepository>(*database);
        admin_settings = std::make_unique<tf::application::AdminSettings>(*admin_settings_repo, tf::infrastructure::AppConfig{});
        settings_repo = std::make_unique<tf::infrastructure::persistence::SqliteUserSettingsRepository>(*database);
        session_repo = std::make_unique<tf::infrastructure::persistence::SqliteSessionRepository>(*database);
        transfer_repo = std::make_unique<tf::infrastructure::persistence::SqliteTransferRepository>(*database);
        stats_repo = std::make_unique<tf::infrastructure::persistence::SqliteStatsRepository>(*database);
        message_repo = std::make_unique<tf::infrastructure::persistence::SqliteMessageRepository>(*database);
        cookie_repo = std::make_unique<tf::infrastructure::persistence::SqliteUserCookieRepository>(*database);
        activity_logger = std::make_unique<tf::infrastructure::persistence::SqliteActivityLogger>(*database);
        hasher = std::make_unique<tf::infrastructure::security::Argon2IdPasswordHasher>();

        queue = std::make_unique<tf::application::InMemoryQueueManager>();
        event_bus = std::make_unique<tf::infrastructure::events::InMemoryEventBus>();
        transfer_manager = std::make_unique<tf::application::DefaultTransferManager>(
            *transfer_repo, *queue, *event_bus);
        remember_tokens = std::make_unique<tf::infrastructure::persistence::SqliteRememberTokenRepository>(*database);
        auth_service = std::make_unique<tf::application::DefaultAuthenticationService>(
            *user_repo, *session_repo, *hasher, remember_tokens.get());
        transfer_service = std::make_unique<tf::application::DefaultTransferService>(
            *transfer_manager, *transfer_repo);

        monitor_scheduler = std::make_unique<tf::application::TransferScheduler>(
            *queue, *transfer_manager, *event_bus, nullptr, nullptr, nullptr, nullptr);

        // Set global auth service for fallback authentication in controllers
        tf::infrastructure::web::SharedControllerBase::set_auth_service(auth_service.get());

        // Bootstrap admin user
        tf::domain::User admin;
        admin.id = "admin-test-001";
        admin.username = "admin";
        admin.password_hash = hasher->hash("secret");
        admin.role = tf::domain::UserRole::Admin;
        user_repo->save(admin);

        // Configure Drogon with controllers and middleware
        tf::infrastructure::web::SecurityGate::install(*auth_service);

        auto auth_ctrl = std::make_shared<tf::infrastructure::web::AuthController>(*auth_service, activity_logger.get());
        transfer_logger = std::make_unique<tf::application::TransferLogger>(
            std::filesystem::temp_directory_path() / "tf-web-integration-transfer-logs");
        backup_directory = std::filesystem::temp_directory_path() / "tf-web-integration-backups";
        upload_directory = std::filesystem::temp_directory_path() / "tf-web-integration-uploads";
        std::filesystem::create_directories(upload_directory);
        backup_service = std::make_unique<tf::infrastructure::persistence::SqliteBackup>(*database, backup_directory);
        maintenance = std::make_unique<tf::infrastructure::persistence::SqliteMaintenance>(*database);
        checksum_cache = std::make_unique<tf::infrastructure::persistence::SqliteFileChecksumRepository>(*database);
        checksum_service = std::make_unique<tf::application::FileChecksumService>(*checksum_cache);
        auto transfer_ctrl = std::make_shared<tf::infrastructure::web::TransferController>(
            *transfer_service, upload_directory.string(), nullptr, activity_logger.get(),
            transfer_logger.get(), maintenance.get(), checksum_service.get());
        std::filesystem::create_directories(download_directory);
        transfer_ctrl->configure(download_directory);
        auto dashboard_ctrl = std::make_shared<tf::infrastructure::web::DashboardController>(*transfer_service, *user_repo);
        auto transfer_detail_ctrl = std::make_shared<tf::infrastructure::web::TransferDetailController>(*transfer_service, *user_repo);
        auto event_stream_ctrl = std::make_shared<tf::infrastructure::web::EventStreamController>(*event_bus, *transfer_repo);
        auto login_ctrl = std::make_shared<tf::infrastructure::web::LoginController>();
        auto health_ctrl = std::make_shared<tf::infrastructure::web::HealthController>();
        auto admin_ctrl = std::make_shared<tf::infrastructure::web::AdminController>(*user_repo, *settings_repo, *hasher);
        auto static_asset_ctrl = std::make_shared<tf::infrastructure::web::StaticAssetController>();

        drogon::app().registerController(auth_ctrl);
        drogon::app().registerController(
            std::make_shared<tf::infrastructure::web::ActivityController>(*activity_logger, *user_repo));
        drogon::app().registerController(std::make_shared<tf::infrastructure::web::ProfileController>(*user_repo, *transfer_repo, *hasher, nullptr, cookie_repo.get(), settings_repo.get()));
        drogon::app().registerController(
            std::make_shared<tf::infrastructure::web::UserCookieController>(*cookie_repo, *user_repo));
        drogon::app().registerController(transfer_ctrl);
        std::vector<std::unique_ptr<tf::application::TorrentSearchEngine>> search_engines;
        search_engines.push_back(std::make_unique<MockTorrentSearchEngine>());
        drogon::app().registerController(
            std::make_shared<tf::infrastructure::web::SearchController>(
                std::move(search_engines), *transfer_service, *user_repo));
        drogon::app().registerController(std::make_shared<tf::infrastructure::web::MessageController>(*message_repo, *user_repo));
        drogon::app().registerController(std::make_shared<tf::infrastructure::web::HistoryController>(*transfer_repo, *user_repo));
        drogon::app().registerController(std::make_shared<tf::infrastructure::web::StatsController>(*stats_repo, *user_repo, *transfer_repo));
        drogon::app().registerController(dashboard_ctrl);
        drogon::app().registerController(std::make_shared<tf::infrastructure::web::DirectoryBrowserController>(std::filesystem::temp_directory_path() / "tf-dir-browser-integration", *user_repo, monitor_scheduler.get()));
        drogon::app().registerController(std::make_shared<tf::infrastructure::web::FileToolsController>(
            std::filesystem::temp_directory_path() / "tf-dir-browser-integration",
            *transfer_repo, *user_repo, monitor_scheduler.get(),
            (copier = std::make_unique<tf::application::FileCopier>(std::filesystem::temp_directory_path() / "tf-dir-browser-integration")).get()));
        drogon::app().registerController(std::make_shared<tf::infrastructure::web::FileManagerController>(
            std::filesystem::temp_directory_path() / "tf-dir-browser-integration",
            *transfer_repo, *user_repo, monitor_scheduler.get()));
        drogon::app().registerController(std::make_shared<tf::infrastructure::web::TransferRssController>(*transfer_service));
        rss_repo = std::make_unique<tf::infrastructure::persistence::SqliteRssRepository>(*database);
        rss_downloader = std::make_unique<tf::infrastructure::RssDownloader>(*rss_repo);
        drogon::app().registerController(std::make_shared<tf::infrastructure::web::RssReaderController>(
            *rss_repo, *rss_downloader, *transfer_service, *user_repo));
        drogon::app().registerController(transfer_detail_ctrl);
        drogon::app().registerController(event_stream_ctrl);
        drogon::app().registerController(login_ctrl);
        drogon::app().registerController(health_ctrl);
        drogon::app().registerController(admin_ctrl);
        drogon::app().registerController(std::make_shared<tf::infrastructure::web::BackupController>(*backup_service));
        drogon::app().registerController(std::make_shared<tf::infrastructure::web::MaintenanceController>(*maintenance, upload_directory));
        const auto diagnostics = std::make_shared<tf::infrastructure::web::AdminDiagnosticsController>();
        diagnostics->configure_ports([] {  // Neither needs a service on the internet
            return std::vector<tf::infrastructure::IncomingPort>{{"BitTorrent", 6881, true, "", true}, {"eD2k", 4662, false, "", false}};
        });
        drogon::app().registerController(diagnostics);

        drogon::app().registerController(std::make_shared<tf::infrastructure::web::AdminSettingsController>(*admin_settings));
        drogon::app().registerController(static_asset_ctrl);
        drogon::app().registerController(std::make_shared<tf::infrastructure::web::ServerMonitorController>(
            *transfer_repo, *user_repo, *monitor_scheduler, "/"));
        drogon::app().registerController(std::make_shared<tf::infrastructure::web::MakeTorrentController>(
            *transfer_service,
            std::filesystem::temp_directory_path() / "tf-make-torrent-root",
            std::filesystem::temp_directory_path() / "tf-make-torrent-uploads"));

        // Use a high port to avoid conflicts
        drogon::app().addListener("127.0.0.1", 18080);
        const auto tls = tf::infrastructure::security::TlsFiles::self_signed(
            std::filesystem::temp_directory_path() / "tf-web-integration-tls");
        drogon::app().addListener("127.0.0.1", 18443, true, tls.certificate.string(), tls.key.string());
    }

    void login()
    {
        CURL* curl = curl_easy_init();
        if (!curl) return;

        std::string body = R"({"username":"admin","password":"secret"})";
        struct curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, "Content-Type: application/json");

        std::string response_body;
        curl_easy_setopt(curl, CURLOPT_URL, "http://127.0.0.1:18080/api/auth/login");
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char* ptr, size_t size, size_t nmemb, void* userdata) -> size_t {
            auto* str = static_cast<std::string*>(userdata);
            str->append(ptr, size * nmemb);
            return size * nmemb;
        });
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_body);

        // Capture cookies
        struct curl_header_result {
            std::string* session_cookie;
        };

        curl_easy_perform(curl);

        // Extract session cookie from Set-Cookie header
        // Use a simple approach: parse the response for fs_session
        // Actually, let's use CURLOPT_COOKIEFILE and CURLOPT_COOKIEJAR
        // For simplicity, we'll extract from the JSON response body
        // The session_id is in the JSON response

        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        // Parse session_id from JSON response
        Json::CharReaderBuilder reader;
        Json::Value root;
        std::istringstream stream(response_body);
        Json::parseFromStream(reader, stream, &root, nullptr);

        if (root.isMember("session_id"))
        {
            session_cookie = root["session_id"].asString();
        }
        if (root.isMember("csrf_token"))
        {
            csrf_token = root["csrf_token"].asString();
        }
    }
};

// Helper: make a GET request and return response body + status code
struct HttpResponse
{
    long status_code;
    std::string body;
};

HttpResponse http_get(const std::string& path, const std::string& cookie = "")
{
    CURL* curl = curl_easy_init();
    std::string response_body;

    curl_easy_setopt(curl, CURLOPT_URL, ("http://127.0.0.1:18080" + path).c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char* ptr, size_t size, size_t nmemb, void* userdata) -> size_t {
        auto* str = static_cast<std::string*>(userdata);
        str->append(ptr, size * nmemb);
        return size * nmemb;
    });
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_body);

    if (!cookie.empty())
    {
        struct curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, ("Cookie: fs_session=" + cookie).c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    }

    long http_code = 0;
    curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    if (!cookie.empty())
    {
        // free headers — we need to track them
    }

    curl_easy_cleanup(curl);
    return {http_code, response_body};
}

HttpResponse http_post(const std::string& path, const std::string& body,
                       const std::string& cookie = "", const std::string& csrf = "")
{
    CURL* curl = curl_easy_init();
    std::string response_body;

    curl_easy_setopt(curl, CURLOPT_URL, ("http://127.0.0.1:18080" + path).c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    if (!cookie.empty())
    {
        headers = curl_slist_append(headers, ("Cookie: fs_session=" + cookie).c_str());
    }
    if (!csrf.empty())
    {
        headers = curl_slist_append(headers, ("X-FS-CSRF: " + csrf).c_str());
    }

    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char* ptr, size_t size, size_t nmemb, void* userdata) -> size_t {
        auto* str = static_cast<std::string*>(userdata);
        str->append(ptr, size * nmemb);
        return size * nmemb;
    });
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_body);

    long http_code = 0;
    curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return {http_code, response_body};
}

class WebIntegrationTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        fixture_ = std::make_unique<TestFixture>();
        fixture_->setup();

        // Start Drogon in a background thread
        drogon::app().setLogLevel(trantor::Logger::kError);
        run_thread_ = std::thread([]{ drogon::app().run(); });

        // Wait for server to be ready
        for (int i = 0; i < 50; ++i)
        {
            auto resp = http_get("/health");
            if (resp.status_code == 200) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        // Login to get session cookie
        fixture_->login();
    }

    void TearDown() override
    {
        drogon::app().quit();
        if (run_thread_.joinable()) run_thread_.join();
        const auto backup_dir = fixture_->backup_directory;
        const auto upload_dir = fixture_->upload_directory;
        fixture_.reset();
        std::filesystem::remove_all(backup_dir);
        std::filesystem::remove_all(upload_dir);
    }

    std::unique_ptr<TestFixture> fixture_;
    std::thread run_thread_;
};

TEST_F(WebIntegrationTest, CompletedTransferAppearsInHistoryNotDashboard)
{
    auto created = http_post("/api/transfers",
        R"({"source":"https://example.com/finished.zip","destination":"/downloads"})",
        fixture_->session_cookie, fixture_->csrf_token);
    ASSERT_EQ(created.status_code, 201);
    Json::Value json;
    Json::CharReaderBuilder reader;
    std::istringstream stream(created.body);
    ASSERT_TRUE(Json::parseFromStream(reader, stream, &json, nullptr));
    const auto id = json["id"].asString();
    fixture_->transfer_manager->update_status(id, tf::domain::TransferStatus::Completed);

    auto page = http_get("/history", fixture_->session_cookie);
    EXPECT_EQ(page.status_code, 200);
    EXPECT_NE(page.body.find("finished.zip"), std::string::npos);
    EXPECT_NE(page.body.find("Download again"), std::string::npos);
    EXPECT_NE(page.body.find(">example.com<"), std::string::npos);
    EXPECT_NE(page.body.find("#icon-archive"), std::string::npos);

    auto dashboard = http_get("/", fixture_->session_cookie);
    EXPECT_EQ(dashboard.status_code, 200);
    EXPECT_EQ(dashboard.body.find("data-transfer-id=\"" + id + "\""), std::string::npos);

    auto history = http_get("/api/transfers/history", fixture_->session_cookie);
    ASSERT_EQ(history.status_code, 200);
    std::istringstream history_stream(history.body);
    ASSERT_TRUE(Json::parseFromStream(reader, history_stream, &json, nullptr));
    ASSERT_TRUE(json.isArray());
    ASSERT_EQ(json.size(), 1u);
    EXPECT_EQ(json[0]["id"].asString(), id);
    EXPECT_EQ(json[0]["status"].asString(), "Completed");
    EXPECT_GT(json[0]["completed_at"].asInt64(), 0);
}

TEST_F(WebIntegrationTest, ClearsOnlyTheUsersFailedTransfers)
{
    const auto add = [&](const std::string& owner, tf::domain::TransferStatus status) {
        static int count = 0;
        tf::domain::Transfer transfer;
        transfer.id = "clearfailed" + std::to_string(++count);
        transfer.owner_user_id = owner;
        transfer.source = "https://example.com/clear.bin";
        transfer.destination = "/tmp";
        transfer.status = status;
        fixture_->transfer_repo->save(transfer);
        return transfer.id;
    };
    const auto me = fixture_->user_repo->find_by_username("admin")->id;
    using enum tf::domain::TransferStatus;
    const auto failed = add(me, Failed), completed = add(me, Completed), paused = add(me, Paused), other = add("someone-else", Failed);
    EXPECT_NE(http_get("/history", fixture_->session_cookie).body.find("id=\"clear-failed\""), std::string::npos);
    EXPECT_EQ(http_post("/api/transfers/history/clear-failed", "", "", "").status_code, 401);
    const auto response = http_post("/api/transfers/history/clear-failed", "", fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(response.status_code, 200) << response.body;
    EXPECT_FALSE(fixture_->transfer_manager->find_by_id(failed));
    const auto history = http_get("/history", fixture_->session_cookie).body;  // An administrator sees those of others
    EXPECT_NE(history.find("data-delete=\"" + completed + "\""), std::string::npos);
    EXPECT_NE(history.find("/transfers/" + other), std::string::npos);
    EXPECT_EQ(history.find("data-delete=\"" + other + "\""), std::string::npos);
    for (const auto& id : {completed, paused, other})
    {
        EXPECT_TRUE(fixture_->transfer_manager->find_by_id(id));
        fixture_->transfer_manager->delete_transfer(id);
    }
    EXPECT_EQ(http_get("/history", fixture_->session_cookie).body.find("id=\"clear-failed\""), std::string::npos);
}

TEST_F(WebIntegrationTest, ShowsTheLogoBeforeSignIn)
{
    EXPECT_NE(http_get("/login").body.find("/img/logo.svg"), std::string::npos);
    EXPECT_EQ(http_get("/img/logo.svg").status_code, 200);
    EXPECT_TRUE(http_get("/img/icon.svg").body.starts_with("<svg"));
    EXPECT_TRUE(http_get("/img/icon.png").body.starts_with("\x89PNG"));
    EXPECT_NE(http_get("/img/other.svg").status_code, 200);
}

// With a second, different type some browsers use the wrong one and ignore the style sheet.
TEST_F(WebIntegrationTest, SendsOneContentTypeThatFits)
{
    for (const auto& [path, type] : std::map<std::string, std::string>{
             {"/css/style.css", "text/css; charset=utf-8"}, {"/js/sse-client.js", "application/javascript; charset=utf-8"},
             {"/img/logo.svg", "image/svg+xml"}, {"/img/icon.svg", "image/svg+xml"}, {"/img/icon.png", "image/png"},
             {"/login", "text/html; charset=utf-8"}, {"/", "text/html; charset=utf-8"}, {"/transfers.rss", "application/rss+xml; charset=utf-8"}})
    {
        std::vector<std::string> types;
        CURL* curl = curl_easy_init();
        curl_easy_setopt(curl, CURLOPT_URL, ("http://127.0.0.1:18080" + path).c_str());
        curl_easy_setopt(curl, CURLOPT_COOKIE, ("fs_session=" + fixture_->session_cookie).c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char*, size_t size, size_t count, void*) -> size_t { return size * count; });
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &types);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, +[](char* data, size_t size, size_t count, void* target) -> size_t {
            std::string line(data, size * count);
            std::transform(line.begin(), line.end(), line.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (line.starts_with("content-type: "))
                static_cast<std::vector<std::string>*>(target)->push_back(line.substr(14, line.find_last_not_of("\r\n") - 13));
            return size * count;
        });
        curl_easy_perform(curl);
        curl_easy_cleanup(curl);
        EXPECT_EQ(types, std::vector<std::string>{type}) << path;
    }
}

TEST_F(WebIntegrationTest, ShowsTheNameInsideAnUploadedTorrent)
{
    const auto shown = [&](const std::string& file, const std::string& content) {
        const auto path = fixture_->upload_directory / file;
        std::ofstream(path, std::ios::binary) << content;
        return tf::infrastructure::web::SharedControllerBase::display_name(path.string());
    };
    const auto text = [](const std::string& value) { return std::to_string(value.size()) + ":" + value; };
    const std::string film = "\u751f\u5316\u5371\u673a.Resident.Evil.2026";
    const auto torrent = [&](const std::string& names) {
        return "d" + text("announce") + text("http://x/") + text("info") + "d" + text("length") + "i5e" + names +
               text("piece length") + "i16384e" + text("pieces") + text(std::string(20, 'x')) + "ee";
    };
    EXPECT_EQ(shown("qwertyuiopasdfgh.torrent", torrent(text("name") + text(film))), film);
    EXPECT_EQ(shown("both.torrent", torrent(text("name") + text("\xC9\xFA") + text("name.utf-8") + text(film))), film);
    EXPECT_EQ(shown("odd.torrent", torrent(text("name") + text("a\xFF\nb"))), "a__b");
    // Unreadable files keep the file name
    for (const std::string bad : {"", "d", "x", "d4:info", "d4:infod4:name99:x", "d4:infod4:name", "d1:ai5", "d4:infoi5ee", "99999999999:x"})
        EXPECT_EQ(shown("bad.torrent", bad), "bad.torrent") << bad, std::filesystem::remove(fixture_->upload_directory / "bad.torrent");
    EXPECT_EQ(shown("deep.torrent", "d1:a" + std::string(100000, 'l')), "deep.torrent");

    tf::domain::Transfer transfer;
    transfer.source = (fixture_->upload_directory / "qwertyuiopasdfgh.torrent").string();
    EXPECT_EQ(tf::infrastructure::web::SharedControllerBase::transfer_name(transfer), film);
}

TEST_F(WebIntegrationTest, UploadsNzbFilesUnderTheirName)
{
    const auto upload = [&](const std::string& name) {
        CURL* curl = curl_easy_init();
        std::string body;
        auto* form = curl_mime_init(curl);
        auto* part = curl_mime_addpart(form);
        curl_mime_name(part, "torrent");
        curl_mime_filename(part, name.c_str());
        curl_mime_data(part, "<nzb/>", CURL_ZERO_TERMINATED);
        curl_slist* headers = curl_slist_append(nullptr, ("Cookie: fs_session=" + fixture_->session_cookie).c_str());
        headers = curl_slist_append(headers, ("X-FS-CSRF: " + fixture_->csrf_token).c_str());
        curl_easy_setopt(curl, CURLOPT_URL, "http://127.0.0.1:18080/api/transfers/upload");
        curl_easy_setopt(curl, CURLOPT_MIMEPOST, form);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char* data, size_t size, size_t count, void* target) -> size_t {
            static_cast<std::string*>(target)->append(data, size * count);
            return size * count;
        });
        curl_easy_perform(curl);
        curl_mime_free(form);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        Json::Value json;
        Json::Reader().parse(body, json);
        return json["id"].asString();
    };
    const auto id = upload("My show.NZB");
    ASSERT_FALSE(id.empty());
    const auto transfer = fixture_->transfer_manager->find_by_id(id);
    ASSERT_TRUE(transfer);
    EXPECT_EQ(tf::application::classify_source(transfer->source), tf::application::SourceType::Usenet) << transfer->source;
    EXPECT_TRUE(std::filesystem::exists(transfer->source));
    const auto page = http_get("/", fixture_->session_cookie);
    EXPECT_NE(page.body.find("My show"), std::string::npos);
    EXPECT_EQ(page.body.find("nzb-"), std::string::npos) << "only the name that people know";
    const auto torrent = fixture_->transfer_manager->find_by_id(upload("x.torrent"));
    ASSERT_TRUE(torrent);
    EXPECT_EQ(tf::application::classify_source(torrent->source), tf::application::SourceType::BitTorrent);
}

TEST_F(WebIntegrationTest, HistoryExcludesActiveTransfers)
{
    auto created = http_post("/api/transfers",
        R"({"source":"https://example.com/pending.zip","destination":"/downloads"})",
        fixture_->session_cookie, fixture_->csrf_token);
    ASSERT_EQ(created.status_code, 201);
    auto history = http_get("/api/transfers/history", fixture_->session_cookie);
    ASSERT_EQ(history.status_code, 200);
    Json::Value json;
    Json::CharReaderBuilder reader;
    std::istringstream stream(history.body);
    ASSERT_TRUE(Json::parseFromStream(reader, stream, &json, nullptr));
    EXPECT_TRUE(json.isArray());
    EXPECT_TRUE(json.empty());
}

TEST_F(WebIntegrationTest, HealthEndpointReturnsOk)
{
    auto resp = http_get("/health");
    EXPECT_EQ(resp.status_code, 200);
    EXPECT_NE(resp.body.find("OK"), std::string::npos);
}

TEST_F(WebIntegrationTest, LoginPageRendersHtml)
{
    auto resp = http_get("/login");
    EXPECT_EQ(resp.status_code, 200);
    EXPECT_NE(resp.body.find("<!DOCTYPE html>"), std::string::npos);
    EXPECT_NE(resp.body.find("FetchStation"), std::string::npos);
    EXPECT_NE(resp.body.find("username"), std::string::npos);
    EXPECT_NE(resp.body.find("password"), std::string::npos);
    EXPECT_EQ(resp.body.find(FS_VERSION), std::string::npos) << "not for strangers";
}

TEST_F(WebIntegrationTest, CssAssetServed)
{
    auto resp = http_get("/css/style.css");
    EXPECT_EQ(resp.status_code, 200);
    EXPECT_NE(resp.body.find(".nav-bar"), std::string::npos);
    EXPECT_NE(resp.body.find(".transfer-table"), std::string::npos);
}

TEST_F(WebIntegrationTest, JsSseClientServed)
{
    auto resp = http_get("/js/sse-client.js");
    EXPECT_EQ(resp.status_code, 200);
    EXPECT_NE(resp.body.find("TransferEventStream"), std::string::npos);
    EXPECT_NE(resp.body.find("EventSource"), std::string::npos);
}

TEST_F(WebIntegrationTest, LoginReturnsSessionAndCsrf)
{
    // We already logged in during SetUp, but let's verify the fixture state
    ASSERT_FALSE(fixture_->session_cookie.empty());
    ASSERT_FALSE(fixture_->csrf_token.empty());
    EXPECT_NE(fixture_->csrf_token.find("csrf:"), std::string::npos);
}

TEST_F(WebIntegrationTest, TransferRssRequiresAuthentication)
{
    const auto response = http_get("/transfers.rss");
    EXPECT_EQ(response.status_code, 401);
}

TEST_F(WebIntegrationTest, TransferRssContainsAllTransfers)
{
    tf::domain::Transfer first;
    first.id = "rss-one";
    first.owner_user_id = "admin-test-001";
    first.source = "https://example.org/file%20one?x=1&y=2";
    first.status = tf::domain::TransferStatus::Running;
    first.created_at = std::chrono::system_clock::from_time_t(1700000000);
    fixture_->transfer_repo->save(first);

    auto second = first;
    second.id = "rss-two";
    second.source = "https://example.org/second";
    second.status = tf::domain::TransferStatus::Completed;
    fixture_->transfer_repo->save(second);

    const auto response = http_get("/transfers.rss", fixture_->session_cookie);
    ASSERT_EQ(response.status_code, 200);
    EXPECT_NE(response.body.find("<rss version=\"2.0\"><channel>"), std::string::npos);
    EXPECT_NE(response.body.find("<title>FetchStation Transfers</title>"), std::string::npos);
    EXPECT_NE(response.body.find("<link>http://127.0.0.1:18080/transfers</link>"), std::string::npos);
    EXPECT_NE(response.body.find("<guid isPermaLink=\"false\">rss-one</guid>"), std::string::npos);
    EXPECT_NE(response.body.find("<link>http://127.0.0.1:18080/transfers/rss-two</link>"), std::string::npos);
    EXPECT_NE(response.body.find("progress:"), std::string::npos);
    EXPECT_NE(response.body.find("seeds:"), std::string::npos);
    EXPECT_NE(response.body.find("peers:"), std::string::npos);
    EXPECT_NE(response.body.find("<pubDate>Tue, 14 Nov 2023 22:13:20 GMT</pubDate>"), std::string::npos);
    size_t items = 0;
    for (size_t pos = 0; (pos = response.body.find("<item>", pos)) != std::string::npos; pos += 6)
        ++items;
    EXPECT_EQ(items, fixture_->transfer_service->list_for_user("admin-test-001").size());
}

TEST(TransferRssRenderingTest, EscapesXmlAndRendersStats)
{
    tf::domain::Transfer transfer;
    transfer.id = "id&<1";
    transfer.source = "https://example.org/file?x=1&y=2";
    transfer.status = tf::domain::TransferStatus::Paused;
    tf::domain::TransferStats stats;
    stats.progress = 42.5;
    stats.download_rate = 1024;
    stats.num_seeds = 3;
    stats.num_peers = 7;
    const auto xml = tf::infrastructure::web::TransferRssController::render(
        {transfer}, {{transfer.id, stats}}, "https://example.org");
    EXPECT_NE(xml.find("id&amp;&lt;1"), std::string::npos);
    EXPECT_NE(xml.find("<title>file</title>"), std::string::npos);
    EXPECT_NE(xml.find("Paused, progress: 42.5%, speed: 1024 B/s, seeds: 3, peers: 7"), std::string::npos);
}

TEST_F(WebIntegrationTest, DashboardRequiresAuth)
{
    // Without session cookie, should redirect to login (302) or return 401
    auto resp = http_get("/");
    // SecurityGate redirects page requests for missing cookie
    EXPECT_TRUE(resp.status_code == 401 || resp.status_code == 302);
}

TEST_F(WebIntegrationTest, DashboardWithAuthRendersHtml)
{
    auto resp = http_get("/", fixture_->session_cookie);
    EXPECT_EQ(resp.status_code, 200);
    EXPECT_NE(resp.body.find("Transfers"), std::string::npos);
}

TEST_F(WebIntegrationTest, ApiTransfersListWithAuth)
{
    auto resp = http_get("/api/transfers", fixture_->session_cookie);
    EXPECT_EQ(resp.status_code, 200);
    // Should return a JSON array (possibly empty), not an error object
    Json::CharReaderBuilder reader;
    Json::Value root;
    std::istringstream stream(resp.body);
    bool ok = Json::parseFromStream(reader, stream, &root, nullptr);
    EXPECT_TRUE(ok);
    // Must be an array, not an error object
    EXPECT_TRUE(root.isArray()) << "Expected JSON array, got: " << resp.body;
}

TEST_F(WebIntegrationTest, CreateTransferViaApi)
{
    auto resp = http_post("/api/transfers",
        R"({"source":"https://example.com/test.zip","destination":"/downloads"})",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(resp.status_code, 201);

    Json::CharReaderBuilder reader;
    Json::Value root;
    std::istringstream stream(resp.body);
    bool ok = Json::parseFromStream(reader, stream, &root, nullptr);
    EXPECT_TRUE(ok);
    EXPECT_TRUE(root.isMember("id"));
    EXPECT_EQ(root["status"].asString(), "Queued");
}

TEST_F(WebIntegrationTest, AdminUsersEndpoint)
{
    auto resp = http_get("/admin/users", fixture_->session_cookie);
    EXPECT_EQ(resp.status_code, 200);

    Json::CharReaderBuilder reader;
    Json::Value root;
    std::istringstream stream(resp.body);
    bool ok = Json::parseFromStream(reader, stream, &root, nullptr);
    EXPECT_TRUE(ok);
    EXPECT_TRUE(root.isMember("users"));
}


TEST_F(WebIntegrationTest, ServerMonitorPageShowsStatsCards)
{
    EXPECT_EQ(http_get("/admin/monitor").status_code, 302);
    const auto response = http_get("/admin/monitor", fixture_->session_cookie);
    ASSERT_EQ(response.status_code, 200);
    for (const char* label : {"Server Monitor", "CPU", "Memory", "Disk", "Network", "Engine Status"})
        EXPECT_NE(response.body.find(label), std::string::npos) << label;
    EXPECT_NE(response.body.find("setInterval(refresh,interval)"), std::string::npos);
}

TEST_F(WebIntegrationTest, ServerMonitorApiReturnsSystemAndTransferStatistics)
{
    EXPECT_EQ(http_get("/api/admin/monitor").status_code, 401);
    const auto response = http_get("/api/admin/monitor", fixture_->session_cookie);
    ASSERT_EQ(response.status_code, 200);
    Json::CharReaderBuilder reader;
    Json::Value root;
    std::istringstream stream(response.body);
    ASSERT_TRUE(Json::parseFromStream(reader, stream, &root, nullptr));
    EXPECT_TRUE(root["cpu_percent"].isNumeric());
    EXPECT_TRUE(root["memory_percent"].isNumeric());
    ASSERT_TRUE(root["disk_usage"].isArray());
    ASSERT_FALSE(root["disk_usage"].empty());
    EXPECT_TRUE(root["transfer_counts"].isMember("active"));
    EXPECT_TRUE(root["transfer_counts"].isMember("queued"));
    EXPECT_TRUE(root["engine_status"].isMember("BitTorrent"));
    EXPECT_TRUE(root["network"].isMember("download_bytes_per_second"));
}

TEST_F(WebIntegrationTest, AdminSettingsPageShowsSevenCategories)
{
    const auto response = http_get("/admin/settings", fixture_->session_cookie);
    ASSERT_EQ(response.status_code, 200);
    for (const auto* category : tf::application::AdminSettings::categories)
        EXPECT_NE(response.body.find(category), std::string::npos) << category;
    EXPECT_NE(response.body.find("admin-settings-form"), std::string::npos);
}

TEST_F(WebIntegrationTest, AdminSettingsPutThenGetReturnsUpdatedValues)
{
    CURL* curl = curl_easy_init();
    ASSERT_NE(curl, nullptr);

    const std::string url = "http://127.0.0.1:18080/api/admin/settings/server";
    const std::string cookie = "fs_session=" + fixture_->session_cookie;
    const std::string payload = R"({"download_root":"/admin-test","poll_interval_ms":500})";

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(headers, ("X-FS-CSRF: " + fixture_->csrf_token).c_str());

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload.c_str());
    curl_easy_setopt(curl, CURLOPT_COOKIE, cookie.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    std::string response_body;
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
        +[](char* data, size_t size, size_t count, void* context) -> size_t {
            static_cast<std::string*>(context)->append(data, size * count);
            return size * count;
        });
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_body);

    EXPECT_EQ(curl_easy_perform(curl), CURLE_OK);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    EXPECT_EQ(status, 200) << response_body;

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    const auto response = http_get("/api/admin/settings/server", fixture_->session_cookie);
    ASSERT_EQ(response.status_code, 200);

    Json::Value json;
    Json::CharReaderBuilder reader;
    std::istringstream input(response.body);
    ASSERT_TRUE(Json::parseFromStream(reader, input, &json, nullptr));
    EXPECT_EQ(json["download_root"].asString(), "/admin-test");
    EXPECT_EQ(json["poll_interval_ms"].asInt(), 500);
}

TEST_F(WebIntegrationTest, AdminProtocolsEndpoint)
{
    auto resp = http_get("/admin/protocols", fixture_->session_cookie);
    EXPECT_EQ(resp.status_code, 200);

    Json::CharReaderBuilder reader;
    Json::Value root;
    std::istringstream stream(resp.body);
    bool ok = Json::parseFromStream(reader, stream, &root, nullptr);
    EXPECT_TRUE(ok);
    EXPECT_TRUE(root.isMember("protocols"));
}

TEST_F(WebIntegrationTest, SavedPasswordsAreNotShownAndCanBeKept)
{
    const auto put = [&](const std::string& json) {
        Json::Value changes;
        std::istringstream stream(json);
        Json::parseFromStream(Json::CharReaderBuilder(), stream, &changes, nullptr);
        return fixture_->admin_settings->update("notify", changes);
    };
    ASSERT_TRUE(put(R"({"smtp_password":"very-secret"})"));
    const auto shown = http_get("/api/admin/settings/notify", fixture_->session_cookie);
    EXPECT_EQ(shown.status_code, 200);
    EXPECT_EQ(shown.body.find("very-secret"), std::string::npos);
    EXPECT_NE(shown.body.find("********"), std::string::npos);

    // The page sends back what it got.
    CURL* curl = curl_easy_init();
    curl_slist* headers = curl_slist_append(nullptr, "Content-Type: application/json");
    headers = curl_slist_append(headers, ("Cookie: fs_session=" + fixture_->session_cookie).c_str());
    headers = curl_slist_append(headers, ("X-FS-CSRF: " + fixture_->csrf_token).c_str());
    curl_easy_setopt(curl, CURLOPT_URL, "http://127.0.0.1:18080/api/admin/settings/notify");
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, R"({"smtp_password":"********","smtp_user":"me"})");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char*, size_t size, size_t count, void*) { return size * count; });
    long status = 0;
    curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    EXPECT_EQ(status, 200);
    EXPECT_EQ(fixture_->admin_settings->get("notify")["smtp_password"].asString(), "very-secret");
    EXPECT_EQ(fixture_->admin_settings->get("notify")["smtp_user"].asString(), "me");
}

TEST_F(WebIntegrationTest, RepeatedWrongPasswordsMustWait)
{
    const std::string wrong = R"({"username":"guessed","password":"wrong"})";
    for (int i = 0; i < 5; ++i)
    {
        const auto response = http_post("/api/auth/login", wrong);
        EXPECT_NE(response.status_code, 429) << i;
        EXPECT_NE(response.body.find("authentication failed"), std::string::npos) << response.body;
    }
    // The first wait is 5 seconds and each further failure doubles it. On a
    // busy computer checking one password can take longer than the first ones.
    auto blocked = http_post("/api/auth/login", wrong);
    for (int i = 0; i < 3 && blocked.status_code != 429; ++i) blocked = http_post("/api/auth/login", wrong);
    EXPECT_EQ(blocked.status_code, 429);
    EXPECT_NE(blocked.body.find("Too many failed attempts. Try again in "), std::string::npos) << blocked.body;

    // Others can still sign in from the same address.
    const auto admin = http_post("/api/auth/login", R"({"username":"admin","password":"secret"})");
    EXPECT_NE(admin.body.find("session_id"), std::string::npos) << admin.body;
}

TEST_F(WebIntegrationTest, SystemCheckNamesFoldersItCannotWrite)
{
    const auto response = http_get("/api/admin/check", fixture_->session_cookie);
    ASSERT_EQ(response.status_code, 200);
    Json::Value root;
    std::istringstream stream(response.body);
    ASSERT_TRUE(Json::parseFromStream(Json::CharReaderBuilder(), stream, &root, nullptr));
    int found = 0;
    for (const auto& check : root["checks"])
    {
        if (check["name"] == "Temporary directory writable") { ++found; EXPECT_TRUE(check["passed"].asBool()); }
        if (check["name"] == "Download directory writable" && !std::filesystem::exists("/downloads"))
        {
            ++found;
            EXPECT_FALSE(check["passed"].asBool());
            EXPECT_NE(check["detail"].asString().find("/downloads: "), std::string::npos) << check["detail"].asString();
        }
    }
    EXPECT_GE(found, 1);
}

TEST(LoginAddress, GroupsIpv6AddressesOfOneConnection)
{
    using tf::infrastructure::web::AuthController;
    EXPECT_EQ(AuthController::limiter_address("192.0.2.7"), "192.0.2.7");
    EXPECT_EQ(AuthController::limiter_address("2001:db8:1:2:aaaa::1"), AuthController::limiter_address("2001:db8:1:2:bbbb::9"));
    EXPECT_NE(AuthController::limiter_address("2001:db8:1:2::1"), AuthController::limiter_address("2001:db8:1:3::1"));
}

TEST_F(WebIntegrationTest, LogoutClearsSession)
{
    // Login fresh to get a new session
    CURL* curl = curl_easy_init();
    std::string response_body;
    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, "http://127.0.0.1:18080/api/auth/login");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, R"({"username":"admin","password":"secret"})");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char* ptr, size_t size, size_t nmemb, void* userdata) -> size_t {
        auto* str = static_cast<std::string*>(userdata);
        str->append(ptr, size * nmemb);
        return size * nmemb;
    });
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_body);
    curl_easy_perform(curl);

    Json::CharReaderBuilder reader;
    Json::Value root;
    std::istringstream stream(response_body);
    Json::parseFromStream(reader, stream, &root, nullptr);

    std::string new_session = root["session_id"].asString();
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    const std::string csrf_nonce = root["csrf_token"].asString();

    // Now logout
    auto logout_resp = http_post("/api/auth/logout", "{}", new_session, csrf_nonce);
    EXPECT_EQ(logout_resp.status_code, 200);

    // Verify session is gone
    auto verify_resp = http_get("/api/transfers", new_session);
    EXPECT_EQ(verify_resp.status_code, 401);
}

TEST_F(WebIntegrationTest, CreateTransferReturnsSourceAndDestination)
{
    auto resp = http_post("/api/transfers",
        R"({"source":"http://example.com/file.iso","destination":"/downloads"})",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(resp.status_code, 201);

    Json::CharReaderBuilder reader;
    Json::Value root;
    std::istringstream stream(resp.body);
    bool ok = Json::parseFromStream(reader, stream, &root, nullptr);
    EXPECT_TRUE(ok);
    EXPECT_TRUE(root.isMember("id"));
    EXPECT_EQ(root["source"].asString(), "http://example.com/file.iso");
    EXPECT_EQ(root["destination"].asString(), "/downloads");
    EXPECT_EQ(root["status"].asString(), "Queued");
}

TEST_F(WebIntegrationTest, PauseTransferEndpoint)
{
    // Create a transfer first
    auto create_resp = http_post("/api/transfers",
        R"({"source":"http://example.com/file.iso","destination":"/downloads"})",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(create_resp.status_code, 201);

    Json::CharReaderBuilder reader;
    Json::Value created;
    std::istringstream create_stream(create_resp.body);
    Json::parseFromStream(reader, create_stream, &created, nullptr);
    std::string transfer_id = created["id"].asString();

    // Pause it
    auto pause_resp = http_post("/api/transfers/" + transfer_id + "/pause", "{}",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(pause_resp.status_code, 200);

    Json::Value paused;
    std::istringstream pause_stream(pause_resp.body);
    Json::parseFromStream(reader, pause_stream, &paused, nullptr);
    EXPECT_EQ(paused["id"].asString(), transfer_id);
    EXPECT_TRUE(paused["success"].asBool());
}

TEST_F(WebIntegrationTest, ResumeTransferEndpoint)
{
    // Create a transfer
    auto create_resp = http_post("/api/transfers",
        R"({"source":"http://example.com/file.iso","destination":"/downloads"})",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(create_resp.status_code, 201);

    Json::CharReaderBuilder reader;
    Json::Value created;
    std::istringstream create_stream(create_resp.body);
    Json::parseFromStream(reader, create_stream, &created, nullptr);
    std::string transfer_id = created["id"].asString();

    // Pause then resume
    http_post("/api/transfers/" + transfer_id + "/pause", "{}",
        fixture_->session_cookie, fixture_->csrf_token);

    auto resume_resp = http_post("/api/transfers/" + transfer_id + "/resume", "{}",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(resume_resp.status_code, 200);

    Json::Value resumed;
    std::istringstream resume_stream(resume_resp.body);
    Json::parseFromStream(reader, resume_stream, &resumed, nullptr);
    EXPECT_TRUE(resumed["success"].asBool());
}

TEST_F(WebIntegrationTest, CancelTransferEndpoint)
{
    // Create a transfer
    auto create_resp = http_post("/api/transfers",
        R"({"source":"http://example.com/file.iso","destination":"/downloads"})",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(create_resp.status_code, 201);

    Json::CharReaderBuilder reader;
    Json::Value created;
    std::istringstream create_stream(create_resp.body);
    Json::parseFromStream(reader, create_stream, &created, nullptr);
    std::string transfer_id = created["id"].asString();

    // Cancel it
    auto cancel_resp = http_post("/api/transfers/" + transfer_id + "/cancel", "{}",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(cancel_resp.status_code, 200);

    Json::Value cancelled;
    std::istringstream cancel_stream(cancel_resp.body);
    Json::parseFromStream(reader, cancel_stream, &cancelled, nullptr);
    EXPECT_TRUE(cancelled["success"].asBool());
}

TEST_F(WebIntegrationTest, TransferDetailPageRendersHtml)
{
    // Create a transfer
    auto create_resp = http_post("/api/transfers",
        R"({"source":"http://example.com/file.iso","destination":"/downloads"})",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(create_resp.status_code, 201);

    Json::CharReaderBuilder reader;
    Json::Value created;
    std::istringstream create_stream(create_resp.body);
    Json::parseFromStream(reader, create_stream, &created, nullptr);
    std::string transfer_id = created["id"].asString();

    // Get the detail page
    auto detail_resp = http_get("/transfers/" + transfer_id, fixture_->session_cookie);
    EXPECT_EQ(detail_resp.status_code, 200);
    EXPECT_NE(detail_resp.body.find("id=\"transfer-detail\""), std::string::npos);
    EXPECT_NE(detail_resp.body.find(transfer_id), std::string::npos);
}

TEST_F(WebIntegrationTest, AdminRssFeedsEndpoint)
{
    auto resp = http_get("/admin/rss", fixture_->session_cookie);
    EXPECT_EQ(resp.status_code, 200);

    Json::CharReaderBuilder reader;
    Json::Value root;
    std::istringstream stream(resp.body);
    bool ok = Json::parseFromStream(reader, stream, &root, nullptr);
    EXPECT_TRUE(ok);
    EXPECT_TRUE(root.isMember("feeds"));
    EXPECT_TRUE(root["feeds"].isArray());
}

TEST_F(WebIntegrationTest, RssPageListsItemsOfAllFeedsNewestFirst)
{
    EXPECT_NE(http_get("/rss", fixture_->session_cookie).body.find("No feeds yet"), std::string::npos);

    fixture_->rss_repo->add_feed("https://user:hidden@one.example/feed?key=hidden");
    fixture_->rss_repo->add_feed("https://two.example/feed");
    fixture_->rss_repo->upsert({"item-old", "https://user:hidden@one.example/feed?key=hidden", "old.iso.torrent",
        "https://one.example/old.iso.torrent", "<p>Some&nbsp;words <b>here</b></p><script>x</script>", "", 0, 1000});
    fixture_->rss_repo->upsert({"item-new", "https://two.example/feed", "Newest", "javascript:alert(1)", "",
        "https://two.example/new.torrent", 2048, 2000});
    fixture_->rss_repo->mark_polled("https://two.example/feed");

    const auto page = http_get("/rss", fixture_->session_cookie).body;
    EXPECT_LT(page.find(">Newest</a>"), page.find(">old.iso</a>"));
    EXPECT_NE(page.find(">old.iso</a>"), std::string::npos);
    EXPECT_NE(page.find("2.0 KB"), std::string::npos);
    EXPECT_NE(page.find("Some words here"), std::string::npos);
    EXPECT_NE(page.find("data-item=\"item-new\""), std::string::npos);
    EXPECT_EQ(page.find("hidden@"), std::string::npos);
    EXPECT_EQ(page.find("key=hidden"), std::string::npos);
    EXPECT_EQ(page.find("javascript:alert"), std::string::npos);
    EXPECT_EQ(page.find("<b>here"), std::string::npos);

    const auto added = http_post("/api/rss/items/item-new/transfer", "", fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(added.status_code, 201) << added.body;
    EXPECT_EQ(http_get("/rss", fixture_->session_cookie).body.find("data-item=\"item-new\""), std::string::npos);
}

TEST_F(WebIntegrationTest, AdminRemovesFeedsAndFoldersWithSlashesInTheirNames)
{
    const auto remove = [&](const std::string& path) {
        CURL* curl = curl_easy_init();
        std::string body;
        curl_slist* headers = curl_slist_append(nullptr, ("Cookie: fs_session=" + fixture_->session_cookie).c_str());
        headers = curl_slist_append(headers, ("X-FS-CSRF: " + fixture_->csrf_token).c_str());
        curl_easy_setopt(curl, CURLOPT_URL, ("http://127.0.0.1:18080" + path).c_str());
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "DELETE");
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char* data, size_t size, size_t count, void* out) -> size_t {
            static_cast<std::string*>(out)->append(data, size * count);
            return size * count;
        });
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
        curl_easy_perform(curl);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        Json::Value result;
        std::istringstream stream(body);
        Json::parseFromStream(Json::CharReaderBuilder(), stream, &result, nullptr);
        return result;
    };
    EXPECT_EQ(remove("/admin/rss?url=http%3A%2F%2Fexample.com%2Ff.xml%3Fa%3D1%26b%3D2")["url"].asString(),
              "http://example.com/f.xml?a=1&b=2");
    EXPECT_EQ(remove("/admin/watch-dirs?path=%2Fsrv%2Fwatch%20me")["path"].asString(), "/srv/watch me");
}

TEST_F(WebIntegrationTest, AdminWatchDirectoriesEndpoint)
{
    auto resp = http_get("/admin/watch-dirs", fixture_->session_cookie);
    EXPECT_EQ(resp.status_code, 200);

    Json::CharReaderBuilder reader;
    Json::Value root;
    std::istringstream stream(resp.body);
    bool ok = Json::parseFromStream(reader, stream, &root, nullptr);
    EXPECT_TRUE(ok);
    EXPECT_TRUE(root.isMember("directories"));
    EXPECT_TRUE(root["directories"].isArray());
}

} // namespace
TEST_F(WebIntegrationTest, ProfilePageShowsUserAndPasswordForm)
{
    auto response = http_get("/profile", fixture_->session_cookie);
    EXPECT_EQ(response.status_code, 200);
    EXPECT_NE(response.body.find("admin"), std::string::npos);
    EXPECT_NE(response.body.find("Current password"), std::string::npos);
    EXPECT_NE(response.body.find("Confirm new password"), std::string::npos);
}

TEST_F(WebIntegrationTest, ProfileApiReturnsAccountAndTransferSummary)
{
    auto response = http_get("/api/profile", fixture_->session_cookie);
    ASSERT_EQ(response.status_code, 200);
    Json::CharReaderBuilder reader;
    Json::Value root;
    std::istringstream stream(response.body);
    ASSERT_TRUE(Json::parseFromStream(reader, stream, &root, nullptr));
    EXPECT_EQ(root["username"].asString(), "admin");
    EXPECT_EQ(root["role"].asString(), "Admin");
    EXPECT_TRUE(root["email"].isString());
    for (const auto* status : {"active", "queued", "paused", "completed", "failed"})
        EXPECT_TRUE(root["transfer_counts"][status].isInt()) << status;
}

TEST_F(WebIntegrationTest, ProfileDisplayApiPersistsAndValidatesPreferences)
{
    auto get = [&] { return http_get("/api/profile/display", fixture_->session_cookie); };
    auto put = [&](const Json::Value& payload) {
        CURL* curl = curl_easy_init();
        Json::StreamWriterBuilder writer;
        const std::string body = Json::writeString(writer, payload);
        struct curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, "Content-Type: application/json");
        headers = curl_slist_append(headers, ("Cookie: fs_session=" + fixture_->session_cookie).c_str());
        headers = curl_slist_append(headers, ("X-FS-CSRF: " + fixture_->csrf_token).c_str());
        std::string response_body;
        curl_easy_setopt(curl, CURLOPT_URL, "http://127.0.0.1:18080/api/profile/display");
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char* ptr, size_t size, size_t count, void* output) -> size_t {
            static_cast<std::string*>(output)->append(ptr, size * count);
            return size * count;
        });
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_body);
        long status = 0;
        curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return status;
    };

    const auto initial = get();
    ASSERT_EQ(initial.status_code, 200);
    Json::CharReaderBuilder reader;
    Json::Value defaults;
    std::istringstream initial_stream(initial.body);
    ASSERT_TRUE(Json::parseFromStream(reader, initial_stream, &defaults, nullptr));
    EXPECT_EQ(defaults["rows_per_page"].asInt(), 25);
    EXPECT_EQ(defaults["theme"].asString(), "dark");
    EXPECT_EQ(defaults["language"].asString(), "en");

    Json::Value settings;
    settings["rows_per_page"] = 50;
    settings["date_format"] = "iso";
    settings["theme"] = "light";
    settings["language"] = "en";
    settings["hidden_columns"] = Json::arrayValue;
    settings["hidden_columns"].append("size");
    settings["hidden_columns"].append("peers");
    EXPECT_EQ(put(settings), 200);

    const auto saved = get();
    ASSERT_EQ(saved.status_code, 200);
    Json::Value loaded;
    std::istringstream saved_stream(saved.body);
    ASSERT_TRUE(Json::parseFromStream(reader, saved_stream, &loaded, nullptr));
    EXPECT_EQ(loaded["rows_per_page"].asInt(), 50);
    EXPECT_EQ(loaded["date_format"].asString(), "iso");
    EXPECT_EQ(loaded["theme"].asString(), "light");
    EXPECT_EQ(loaded["language"].asString(), "en");
    ASSERT_EQ(loaded["hidden_columns"].size(), 2u);
    EXPECT_EQ(loaded["hidden_columns"][0].asString(), "size");
    EXPECT_EQ(loaded["hidden_columns"][1].asString(), "peers");

    settings["rows_per_page"] = 17;
    EXPECT_EQ(put(settings), 400);
    settings["rows_per_page"] = 50;
    settings["hidden_columns"][0] = "unknown-column";
    EXPECT_EQ(put(settings), 400);
    EXPECT_EQ(http_get("/api/profile/display", "").status_code, 401);
}

TEST_F(WebIntegrationTest, ProfilePasswordChangeVerifiesCurrentPassword)
{
    auto change = [&](const std::string& current, const std::string& next) {
        CURL* curl = curl_easy_init();
        Json::Value payload;
        payload["current_password"] = current;
        payload["new_password"] = next;
        Json::StreamWriterBuilder writer;
        const std::string body = Json::writeString(writer, payload);
        struct curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, "Content-Type: application/json");
        headers = curl_slist_append(headers, ("Cookie: fs_session=" + fixture_->session_cookie).c_str());
        headers = curl_slist_append(headers, ("X-FS-CSRF: " + fixture_->csrf_token).c_str());
        curl_easy_setopt(curl, CURLOPT_URL, "http://127.0.0.1:18080/api/profile/password");
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        long status = 0;
        curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return status;
    };
    EXPECT_EQ(change("wrong", "replacement"), 403);
    EXPECT_EQ(change("secret", "replacement"), 200);
    EXPECT_FALSE(fixture_->auth_service->login("admin", "secret").has_value());
    EXPECT_TRUE(fixture_->auth_service->login("admin", "replacement").has_value());
}


TEST_F(WebIntegrationTest, PeopleRenameThemselves)
{
    const auto put = [&](const std::string& name, const std::string& password, const std::string& cookie, const std::string& csrf) {
        CURL* curl = curl_easy_init();
        Json::Value payload;
        payload["username"] = name;
        payload["current_password"] = password;
        const auto body = Json::writeString(Json::StreamWriterBuilder(), payload);
        curl_slist* headers = curl_slist_append(nullptr, "Content-Type: application/json");
        headers = curl_slist_append(headers, ("Cookie: fs_session=" + cookie).c_str());
        headers = curl_slist_append(headers, ("X-FS-CSRF: " + csrf).c_str());
        curl_easy_setopt(curl, CURLOPT_URL, "http://127.0.0.1:18080/api/profile/username");
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char*, size_t size, size_t count, void*) { return size * count; });
        long status = 0;
        curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return status;
    };
    const auto rename = [&](const std::string& name, const std::string& password = "secret") {
        return put(name, password, fixture_->session_cookie, fixture_->csrf_token);
    };
    const auto before = fixture_->user_repo->find_by_username("admin");
    ASSERT_TRUE(before);
    tf::domain::User other;
    other.id = "rename-other";
    other.username = "taken";
    ASSERT_TRUE(fixture_->user_repo->create(other));

    EXPECT_EQ(put("tung", "secret", "", ""), 401);
    EXPECT_EQ(put("tung", "secret", fixture_->session_cookie, "wrong"), 403);
    EXPECT_EQ(rename("tung", "wrong"), 403);
    EXPECT_EQ(rename("taken"), 409);
    for (const std::string wrong : {"", " tung", "tung ", "..", "a/b", "a\\b", "a\nb"}) EXPECT_EQ(rename(wrong), 400) << wrong;
    EXPECT_EQ(rename(std::string(65, 'a')), 400);
    EXPECT_TRUE(fixture_->user_repo->find_by_username("admin"));

    EXPECT_EQ(rename("tung"), 200);
    EXPECT_FALSE(fixture_->auth_service->login("admin", "secret"));
    EXPECT_TRUE(fixture_->auth_service->login("tung", "secret"));
    const auto after = fixture_->user_repo->find_by_username("tung");
    ASSERT_TRUE(after);
    EXPECT_EQ(after->id, before->id);
    EXPECT_EQ(after->role, before->role);
    EXPECT_NE(http_get("/profile", fixture_->session_cookie).body.find("tung"), std::string::npos) << "still signed in";
    EXPECT_EQ(rename("tung"), 200) << "the same name again";
    EXPECT_EQ(rename("admin"), 200);
    fixture_->user_repo->delete_user("rename-other");
}

TEST_F(WebIntegrationTest, FileManagerDownloadStreamRangeDeleteAndSfv)
{
    const auto root = std::filesystem::temp_directory_path() / "tf-dir-browser-integration";
    std::filesystem::create_directories(root);
    {
        std::ofstream(root / "manager-test.txt", std::ios::binary) << "hello";
        std::ofstream(root / "manager-test.mp4", std::ios::binary) << "0123456789";
        std::ofstream(root / "manager-test.sfv") << "manager-test.txt 3610A686\n";
    }
    fixture_->login();
    const auto cookie = fixture_->session_cookie;
    const auto csrf = fixture_->csrf_token;
    ASSERT_FALSE(cookie.empty());

    struct Result
    {
        long status = 0;
        std::string body;
        std::string headers;
    };
    const auto request = [&](const std::string& url, const std::string& range = "") {
        Result result;
        CURL* curl = curl_easy_init();
        EXPECT_NE(curl, nullptr);
        if (!curl) return result;
        struct curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, ("Cookie: fs_session=" + cookie).c_str());
        if (!range.empty()) headers = curl_slist_append(headers, ("Range: " + range).c_str());
        curl_easy_setopt(curl, CURLOPT_URL, ("http://127.0.0.1:18080" + url).c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char* data, size_t size, size_t n, void* out) -> size_t {
            static_cast<std::string*>(out)->append(data, size * n);
            return size * n;
        });
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &result.body);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, +[](char* data, size_t size, size_t n, void* out) -> size_t {
            static_cast<std::string*>(out)->append(data, size * n);
            return size * n;
        });
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &result.headers);
        EXPECT_EQ(curl_easy_perform(curl), CURLE_OK);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &result.status);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return result;
    };

    const auto download = request("/api/files/download?path=manager-test.txt");
    EXPECT_EQ(download.status, 200);
    EXPECT_NE(download.headers.find("attachment"), std::string::npos);
    EXPECT_EQ(download.body, "hello");

    const auto stream = request("/api/files/stream?path=manager-test.mp4");
    EXPECT_EQ(stream.status, 200);
    EXPECT_NE(stream.headers.find("video/mp4"), std::string::npos);

    const auto range = request("/api/files/stream?path=manager-test.mp4", "bytes=2-5");
    EXPECT_EQ(range.status, 206);
    {
        std::string headers = range.headers;
        std::transform(headers.begin(), headers.end(), headers.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        EXPECT_NE(headers.find("content-range: bytes 2-5/10"), std::string::npos)
            << range.headers;
    }
    EXPECT_EQ(range.body, "2345");
    EXPECT_NE(range.headers.find("video/mp4"), std::string::npos);

    // What players send first
    const auto rest = request("/api/files/stream?path=manager-test.mp4", "bytes=4-");
    EXPECT_EQ(rest.status, 206);
    EXPECT_EQ(rest.body, "456789");
    EXPECT_EQ(rest.headers.find("text/html"), std::string::npos) << rest.headers;
    EXPECT_EQ(request("/api/files/stream?path=manager-test.mp4", "bytes=0-").body, "0123456789");
    EXPECT_EQ(request("/api/files/stream?path=manager-test.mp4", "bytes=10-").status, 416);

    const auto sfv = http_post("/api/files/sfv-check",
        R"({"sfv_path":"manager-test.sfv"})", cookie, csrf);
    EXPECT_EQ(sfv.status_code, 200);
    EXPECT_NE(sfv.body.find("\"ok\""), std::string::npos);

    const auto deleted = http_post("/api/files/delete",
        R"({"path":"manager-test.txt"})", cookie, csrf);
    EXPECT_EQ(deleted.status_code, 200);
    EXPECT_FALSE(std::filesystem::exists(root / "manager-test.txt"));

    std::filesystem::remove(root / "manager-test.mp4");
    std::filesystem::remove(root / "manager-test.sfv");
}

TEST_F(WebIntegrationTest, DirectoryBrowserListsFilesAndSubdirectories)
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "tf-dir-browser-integration";
    fs::create_directories(root / "subfolder");
    { std::ofstream file(root / "example.txt"); file << "hello"; }
    { std::ofstream file(root / "subfolder" / "nested.txt"); file << "nested"; }

    auto listing = http_get("/dir", fixture_->session_cookie);
    EXPECT_EQ(listing.status_code, 200);
    EXPECT_NE(listing.body.find("example.txt"), std::string::npos);
    EXPECT_NE(listing.body.find("subfolder"), std::string::npos);
    EXPECT_NE(listing.body.find("Use this folder"), std::string::npos);

    EXPECT_NE(listing.body.find("1 item<"), std::string::npos);
    EXPECT_NE(listing.body.find("data-bytes=\"5\""), std::string::npos);
    EXPECT_NE(listing.body.find("/api/files/download?path=example.txt"), std::string::npos);

    auto nested = http_get("/dir?path=subfolder", fixture_->session_cookie);
    EXPECT_EQ(nested.status_code, 200);
    EXPECT_NE(nested.body.find("nested.txt"), std::string::npos);
    EXPECT_NE(nested.body.find("Breadcrumb"), std::string::npos);

    fs::remove_all(root);
}

TEST_F(WebIntegrationTest, DirectoryBrowserRejectsTraversal)
{
    auto response = http_get("/dir?path=../../etc", fixture_->session_cookie);
    EXPECT_EQ(response.status_code, 403);
}

TEST(DirectoryBrowserPathTest, RejectsAbsoluteTraversalAndEscapingSymlinks)
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "tf-dir-browser-path-validation";
    fs::create_directories(root / "inside");
    std::error_code ec;
    fs::create_directory_symlink(fs::temp_directory_path(), root / "escape", ec);
    fs::path result;
    EXPECT_TRUE(tf::infrastructure::web::DirectoryBrowserController::resolve(root, "inside", result));
    EXPECT_EQ(result, fs::weakly_canonical(root / "inside"));
    EXPECT_FALSE(tf::infrastructure::web::DirectoryBrowserController::resolve(root, "../outside", result));
    EXPECT_FALSE(tf::infrastructure::web::DirectoryBrowserController::resolve(root, "/etc", result));
    if (!ec)
        EXPECT_FALSE(tf::infrastructure::web::DirectoryBrowserController::resolve(root, "escape", result));
    fs::remove_all(root);
}

TEST_F(WebIntegrationTest, TransferDetailHostsScrapeAndChartsEndpoints)
{
    auto created = http_post(
        "/api/transfers",
        R"({"source":"https://example.com/non-bittorrent.zip","destination":"/downloads"})",
        fixture_->session_cookie, fixture_->csrf_token);
    ASSERT_EQ(created.status_code, 201);

    Json::Value transfer;
    Json::CharReaderBuilder reader;
    std::istringstream created_stream(created.body);
    ASSERT_TRUE(Json::parseFromStream(reader, created_stream, &transfer, nullptr));
    const std::string id = transfer["id"].asString();
    ASSERT_FALSE(id.empty());

    for (const char* endpoint : {"hosts", "scrape", "charts"})
    {
        const std::string path = "/api/transfers/" + id + "/" + endpoint;
        EXPECT_EQ(http_get(path).status_code, 401) << endpoint;
        EXPECT_EQ(http_get("/api/transfers/no-such-transfer/" + std::string(endpoint),
                           fixture_->session_cookie).status_code, 404) << endpoint;

        const auto response = http_get(path, fixture_->session_cookie);
        EXPECT_EQ(response.status_code, 200) << endpoint;
        Json::Value data;
        std::istringstream response_stream(response.body);
        ASSERT_TRUE(Json::parseFromStream(reader, response_stream, &data, nullptr)) << endpoint;
        if (std::string(endpoint) == "hosts")
        {
            EXPECT_TRUE(data.isArray());
            EXPECT_TRUE(data.empty());
        }
        else if (std::string(endpoint) == "scrape")
        {
            EXPECT_TRUE(data.isObject());
            for (const char* field : {"complete", "downloaded", "incomplete", "tracker_url"})
                EXPECT_TRUE(data.isMember(field)) << field;
        }
        else
        {
            EXPECT_TRUE(data.isArray());
        }
    }
}

TEST_F(WebIntegrationTest, ExtendedTransferEndpointsRequireOwnershipAndReturnJson)
{
    auto created = http_post(
        "/api/transfers",
        R"({"source":"https://example.com/extended-actions.zip","destination":"/downloads"})",
        fixture_->session_cookie, fixture_->csrf_token);
    ASSERT_EQ(created.status_code, 201);

    Json::Value transfer;
    Json::CharReaderBuilder reader;
    std::istringstream created_stream(created.body);
    ASSERT_TRUE(Json::parseFromStream(reader, created_stream, &transfer, nullptr));
    const auto id = transfer["id"].asString();
    ASSERT_FALSE(id.empty());

    // This integration fixture intentionally has no scheduler. Operations that
    // require one must fail explicitly rather than reporting false success.
    for (const std::string& action : {"dequeue", "force-stop", "restart"})
    {
        auto unauthenticated = http_post("/api/transfers/" + id + "/" + action, "{}");
        EXPECT_EQ(unauthenticated.status_code, 401) << action;

        auto missing = http_post("/api/transfers/missing-transfer/" + action,
                                 "{}", fixture_->session_cookie, fixture_->csrf_token);
        EXPECT_EQ(missing.status_code, 404) << action;

        auto response = http_post("/api/transfers/" + id + "/" + action,
                                  "{}", fixture_->session_cookie, fixture_->csrf_token);
        EXPECT_EQ(response.status_code, 409) << action;
        Json::Value json;
        std::istringstream stream(response.body);
        ASSERT_TRUE(Json::parseFromStream(reader, stream, &json, nullptr)) << action;
        EXPECT_FALSE(json["success"].asBool()) << action;
        EXPECT_EQ(json["id"].asString(), id) << action;
    }

    for (const std::string& path : {
             "/api/transfers/" + id + "/wipe",
             "/api/transfers/" + id + "/delete?keep_data=false"})
    {
        auto response = http_post(path, "{}", fixture_->session_cookie, fixture_->csrf_token);
        EXPECT_EQ(response.status_code, 409) << path;
        EXPECT_TRUE(fixture_->transfer_repo->find_by_id(id).has_value());
    }

    auto bad_delete = http_post("/api/transfers/" + id + "/delete?keep_data=invalid",
                                "{}", fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(bad_delete.status_code, 400);
    EXPECT_TRUE(fixture_->transfer_repo->find_by_id(id).has_value());

    auto bad_priority = http_post(
        "/api/transfers/" + id + "/files/priority",
        R"({"file_index":-1,"priority":4})",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(bad_priority.status_code, 400);

    auto unavailable_priority = http_post(
        "/api/transfers/" + id + "/files/priority",
        R"({"file_index":0,"priority":4})",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(unavailable_priority.status_code, 409);

    auto deleted = http_post("/api/transfers/" + id + "/delete?keep_data=true",
                             "{}", fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(deleted.status_code, 200);
    EXPECT_FALSE(fixture_->transfer_repo->find_by_id(id).has_value());
}

TEST_F(WebIntegrationTest, StatsPageContainsCharts)
{
    auto unauthenticated = http_get("/stats");
    EXPECT_EQ(unauthenticated.status_code, 302);

    auto response = http_get("/stats", fixture_->session_cookie);
    EXPECT_EQ(response.status_code, 200);
    EXPECT_NE(response.body.find("stats-chart"), std::string::npos);
    EXPECT_NE(response.body.find("data-period=\"day\""), std::string::npos);
    EXPECT_NE(response.body.find("data-period=\"month\""), std::string::npos);
    EXPECT_NE(response.body.find("data-period=\"year\""), std::string::npos);
}

TEST_F(WebIntegrationTest, StatsDailyApiReturnsJsonAndEnforcesAuthentication)
{
    tf::domain::TransferStats sample;
    sample.downloaded_bytes = 2048;
    sample.uploaded_bytes = 512;
    fixture_->stats_repo->record_snapshot(
        "stats-transfer", "admin-test-001", 1735689600, sample);

    const std::string path =
        "/api/stats/user/admin-test-001/by-day?start=2025-01-01&end=2025-01-31";

    EXPECT_EQ(http_get(path).status_code, 401);
    EXPECT_EQ(http_get(
        "/api/stats/user/other-user/by-year",
        fixture_->session_cookie).status_code, 200); // Admin may view other users.

    const auto response = http_get(path, fixture_->session_cookie);
    ASSERT_EQ(response.status_code, 200);

    Json::Value json;
    Json::CharReaderBuilder reader;
    std::istringstream stream(response.body);
    ASSERT_TRUE(Json::parseFromStream(reader, stream, &json, nullptr));
    ASSERT_TRUE(json.isArray());
    ASSERT_EQ(json.size(), 1);
    EXPECT_EQ(json[0]["date"].asString(), "2025-01-01");
    EXPECT_EQ(json[0]["downloaded"].asInt64(), 2048);
    EXPECT_EQ(json[0]["uploaded"].asInt64(), 512);
}

TEST_F(WebIntegrationTest, ResetStatsRemovesOnlySelectedUser)
{
    tf::domain::TransferStats sample;
    sample.downloaded_bytes = 100;
    fixture_->stats_repo->record_snapshot(
        "stats-transfer", "admin-test-001", 1735689600, sample);

    const auto response = http_post(
        "/api/stats/reset", R"({"user_id":"admin-test-001"})",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(response.status_code, 200);
    EXPECT_TRUE(fixture_->stats_repo->user_totals_by_year("admin-test-001").empty());
}


TEST_F(WebIntegrationTest, CreateTransferRecordsActivityAndApiReturnsExpectedFields)
{
    const auto created = http_post("/api/transfers",
        R"({"source":"https://example.com/activity.zip","destination":"/downloads"})",
        fixture_->session_cookie, fixture_->csrf_token);
    ASSERT_EQ(created.status_code, 201);

    Json::Value transfer;
    Json::CharReaderBuilder reader;
    std::istringstream created_stream(created.body);
    ASSERT_TRUE(Json::parseFromStream(reader, created_stream, &transfer, nullptr));

    EXPECT_EQ(http_get("/api/activity").status_code, 401);
    const auto response = http_get("/api/activity", fixture_->session_cookie);
    ASSERT_EQ(response.status_code, 200);
    Json::Value result;
    std::istringstream response_stream(response.body);
    ASSERT_TRUE(Json::parseFromStream(reader, response_stream, &result, nullptr));
    ASSERT_TRUE(result["entries"].isArray());
    bool found = false;
    for (const auto& entry : result["entries"])
    {
        if (entry["action"].asString() != "transfer.created") continue;
        EXPECT_EQ(entry["user_id"].asString(), "admin-test-001");
        EXPECT_EQ(entry["detail"].asString(), transfer["id"].asString());
        EXPECT_TRUE(entry["ip_address"].isString());
        EXPECT_TRUE(entry["created_at"].isInt64());
        found = true;
    }
    EXPECT_TRUE(found);
}

TEST_F(WebIntegrationTest, TransfersAddressShowsTheDashboardWithItsToken)
{
    const auto page = http_get("/transfers", fixture_->session_cookie);
    ASSERT_EQ(page.status_code, 200);
    EXPECT_NE(page.body.find("name=\"csrf-token\""), std::string::npos);
    EXPECT_NE(page.body.find("dashboard-transfers"), std::string::npos);
}

TEST_F(WebIntegrationTest, ActivityApiFiltersActionAndPageRenders)
{
    fixture_->activity_logger->log("admin-test-001", "transfer.created", "a");
    fixture_->activity_logger->log("admin-test-001", "transfer.paused", "b");

    const auto response = http_get("/api/activity?action=transfer.paused",
                                   fixture_->session_cookie);
    ASSERT_EQ(response.status_code, 200);
    Json::Value result;
    Json::CharReaderBuilder reader;
    std::istringstream body(response.body);
    ASSERT_TRUE(Json::parseFromStream(reader, body, &result, nullptr));
    ASSERT_EQ(result["entries"].size(), 1u);
    EXPECT_EQ(result["entries"][0]["action"].asString(), "transfer.paused");

    EXPECT_EQ(http_get("/activity").status_code, 302);
    const auto page = http_get("/activity", fixture_->session_cookie);
    EXPECT_EQ(page.status_code, 200);
    EXPECT_NE(page.body.find("Activity Log"), std::string::npos);
    EXPECT_NE(page.body.find("transfer.paused"), std::string::npos);
    EXPECT_NE(page.body.find("nav-bar"), std::string::npos);
    EXPECT_NE(page.body.find("<td>admin</td>"), std::string::npos);  // A name, not an ID

    // The user filter takes a name, and the end date includes that day.
    const auto now = std::time(nullptr);
    std::tm utc{};
    gmtime_r(&now, &utc);
    char today[16];
    std::strftime(today, sizeof today, "%Y-%m-%d", &utc);
    const auto filtered = http_get(std::string("/api/activity?action=transfer.paused&user=admin&end=") + today,
                                   fixture_->session_cookie);
    EXPECT_NE(filtered.body.find("transfer.paused"), std::string::npos);
}

TEST_F(WebIntegrationTest, MessageSendReceiveReadAndDelete)
{
    const auto cookie = fixture_->session_cookie;
    const auto csrf = fixture_->csrf_token;
    const auto created = http_post("/api/messages",
        R"({"recipient_id":"admin-test-001","subject":"Hello","body":"Private note"})",
        cookie, csrf);
    ASSERT_EQ(created.status_code, 201) << created.body;

    Json::Value message;
    Json::Reader reader;
    ASSERT_TRUE(reader.parse(created.body, message));
    const auto id = message["id"].asString();
    ASSERT_FALSE(id.empty());

    auto inbox = http_get("/api/messages/inbox", cookie);
    EXPECT_EQ(inbox.status_code, 200);
    EXPECT_NE(inbox.body.find(id), std::string::npos);
    auto page = http_get("/messages", cookie);
    EXPECT_EQ(page.status_code, 200);
    EXPECT_NE(page.body.find("Hello"), std::string::npos);
    EXPECT_NE(page.body.find("message-unread-badge"), std::string::npos);
    EXPECT_NE(http_get("/api/messages/unread", cookie).body.find("1"), std::string::npos);

    auto detail = http_get("/messages/" + id, cookie);
    EXPECT_EQ(detail.status_code, 200);
    EXPECT_NE(detail.body.find("Private note"), std::string::npos);
    EXPECT_NE(http_get("/api/messages/unread", cookie).body.find("0"), std::string::npos);
    EXPECT_NE(http_get("/api/messages/outbox", cookie).body.find(id), std::string::npos);

    const auto second = http_post("/api/messages",
        R"({"recipient_id":"admin-test-001","subject":"Again","body":"Second"})",
        cookie, csrf);
    ASSERT_EQ(second.status_code, 201);
    Json::Value second_message;
    ASSERT_TRUE(reader.parse(second.body, second_message));
    const auto second_id = second_message["id"].asString();

    auto mutate = [&](const std::string& path, const char* verb) {
        CURL* curl = curl_easy_init();
        std::string body;
        struct curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, ("Cookie: fs_session=" + cookie).c_str());
        headers = curl_slist_append(headers, ("X-FS-CSRF: " + csrf).c_str());
        curl_easy_setopt(curl, CURLOPT_URL, ("http://127.0.0.1:18080" + path).c_str());
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, verb);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char* p, size_t a, size_t b, void* out) -> size_t {
            static_cast<std::string*>(out)->append(p, a*b); return a*b;
        });
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
        curl_easy_perform(curl);
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return HttpResponse{status, body};
    };
    EXPECT_EQ(mutate("/api/messages/" + second_id + "/read", "PUT").status_code, 200);
    EXPECT_NE(http_get("/api/messages/unread", cookie).body.find("0"), std::string::npos);
    EXPECT_EQ(mutate("/api/messages/" + second_id, "DELETE").status_code, 200);
    EXPECT_EQ(mutate("/api/messages/" + id, "DELETE").status_code, 200);
    EXPECT_EQ(http_get("/api/messages/inbox", cookie).body, "[]");
}


TEST_F(WebIntegrationTest, CookiesApiCreateListUpdateDeleteAndProfilePage)
{
    const auto& session = fixture_->session_cookie;
    const auto& csrf = fixture_->csrf_token;

    const auto unauthorized = http_get("/api/cookies");
    EXPECT_EQ(unauthorized.status_code, 401);

    const auto created = http_post(
        "/api/cookies",
        R"({"name":"session","value":"original","domain":"example.com"})",
        session, csrf);
    ASSERT_EQ(created.status_code, 201) << created.body;

    Json::Value cookie;
    Json::Reader reader;
    ASSERT_TRUE(reader.parse(created.body, cookie));
    const auto id = cookie["id"].asString();
    ASSERT_FALSE(id.empty());
    EXPECT_EQ(cookie["name"].asString(), "session");
    EXPECT_EQ(cookie["value"].asString(), "original");
    EXPECT_EQ(cookie["domain"].asString(), "example.com");

    const auto own_list = http_get("/api/cookies", session);
    EXPECT_EQ(own_list.status_code, 200);
    EXPECT_NE(own_list.body.find(id), std::string::npos);

    const auto admin_list = http_get(
        "/admin/users/admin-test-001/cookies", session);
    EXPECT_EQ(admin_list.status_code, 200);
    EXPECT_NE(admin_list.body.find(id), std::string::npos);

    const auto profile_page = http_get("/profile", session);
    EXPECT_EQ(profile_page.status_code, 200);
    EXPECT_NE(profile_page.body.find("profile-cookies"), std::string::npos);
    EXPECT_NE(profile_page.body.find("cookie-form"), std::string::npos);
    EXPECT_NE(profile_page.body.find("example.com"), std::string::npos);
    EXPECT_EQ(profile_page.body.find("original"), std::string::npos);

    const auto invalid = http_post(
        "/api/cookies",
        R"({"name":"bad;header","value":"x","domain":"example.com"})",
        session, csrf);
    EXPECT_EQ(invalid.status_code, 400);

    const auto mutate = [&](const std::string& path, const char* method,
                            const std::string& body = "") {
        CURL* curl = curl_easy_init();
        EXPECT_NE(curl, nullptr);
        std::string response_body;
        struct curl_slist* headers = nullptr;
        headers = curl_slist_append(
            headers, ("Cookie: fs_session=" + session).c_str());
        headers = curl_slist_append(
            headers, ("X-FS-CSRF: " + csrf).c_str());
        headers = curl_slist_append(headers, "Content-Type: application/json");
        curl_easy_setopt(curl, CURLOPT_URL,
                         ("http://127.0.0.1:18080" + path).c_str());
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        if (!body.empty())
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(
            curl, CURLOPT_WRITEFUNCTION,
            +[](char* data, size_t size, size_t count, void* output) -> size_t {
                static_cast<std::string*>(output)->append(data, size * count);
                return size * count;
            });
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_body);
        const auto result = curl_easy_perform(curl);
        EXPECT_EQ(result, CURLE_OK);
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return HttpResponse{status, response_body};
    };

    const auto updated = mutate(
        "/api/cookies/" + id, "PUT",
        R"({"name":"session","value":"renewed","domain":"tracker.example.com"})");
    ASSERT_EQ(updated.status_code, 200) << updated.body;

    const auto refreshed = http_get("/api/cookies", session);
    EXPECT_NE(refreshed.body.find("renewed"), std::string::npos);
    EXPECT_NE(refreshed.body.find("tracker.example.com"), std::string::npos);

    const auto deleted = mutate("/api/cookies/" + id, "DELETE");
    EXPECT_EQ(deleted.status_code, 200) << deleted.body;

    EXPECT_EQ(http_get("/api/cookies", session).body, "[]");
    EXPECT_EQ(mutate("/api/cookies/" + id, "DELETE").status_code, 404);
}



TEST_F(WebIntegrationTest, FileToolsMoveRenameAndNfo)
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "tf-dir-browser-integration";
    fs::create_directories(root / "file-tools-tests");
    const auto folder = root / "file-tools-tests";
    const auto original = folder / "original.txt";
    const auto destination_folder = root / "file-tools-destination";
    fs::create_directories(destination_folder);
    const auto moved = destination_folder / "moved.txt";
    const auto renamed = destination_folder / "renamed.txt";
    const auto nfo = folder / "release.nfo";

    {
        std::ofstream(original) << "transfer data";
        std::ofstream(nfo) << "Release information";
    }

    const auto move = http_post(
        "/api/tools/move",
        std::string(R"({"transfer":"","source":")") + original.string() +
        R"(","destination":")" + moved.string() + R"("})",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(move.status_code, 200) << move.body;
    EXPECT_FALSE(fs::exists(original));
    EXPECT_TRUE(fs::exists(moved));

    const auto rename = http_post(
        "/api/tools/rename",
        std::string(R"({"transfer":"","source":")") + moved.string() +
        R"(","new_name":"renamed.txt"})",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(rename.status_code, 200) << rename.body;
    EXPECT_FALSE(fs::exists(moved));
    EXPECT_TRUE(fs::exists(renamed));

    const auto content = http_get(
        "/api/tools/nfo?path=file-tools-tests/release.nfo",
        fixture_->session_cookie);
    EXPECT_EQ(content.status_code, 200);
    EXPECT_EQ(content.body, "Release information");

    const auto traversal = http_post(
        "/api/tools/move",
        R"({"transfer":"","source":"../etc/passwd","destination":"file-tools-tests/invalid"})",
        fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(traversal.status_code, 403);

    const auto page = http_get(
        "/tools/rename?file=file-tools-destination/renamed.txt",
        fixture_->session_cookie);
    EXPECT_EQ(page.status_code, 200);
    EXPECT_NE(page.body.find("renamed.txt"), std::string::npos);
    EXPECT_NE(page.body.find("13 bytes"), std::string::npos);

    fs::remove_all(folder);
    fs::remove_all(destination_folder);
}


TEST_F(WebIntegrationTest, FoldersAreMadeMovedRenamedAndListed)
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "tf-dir-browser-integration";
    fs::create_directories(root / "folder-tools/Film/Extras");
    std::ofstream(root / "folder-tools/Film/film.mkv") << "film";
    const auto post = [&](const char* tool, const Json::Value& body) {
        return http_post(std::string("/api/tools/") + tool, Json::FastWriter().write(body), fixture_->session_cookie, fixture_->csrf_token);
    };
    const auto body = [](std::initializer_list<std::pair<const char*, const char*>> values) {
        Json::Value result;
        for (const auto& [key, value] : values) result[key] = value;
        return result;
    };
    EXPECT_EQ(post("folder", body({{"path", "folder-tools"}, {"name", "Kino & Söhne"}})).status_code, 200);
    EXPECT_TRUE(fs::is_directory(root / "folder-tools/Kino & Söhne"));
    EXPECT_EQ(post("folder", body({{"path", "folder-tools"}, {"name", "Kino & Söhne"}})).status_code, 409);
    for (const auto* name : {"", ".", "..", "a/b", "../x", ".tf-x", "a\nb"})
    {
        EXPECT_EQ(post("folder", body({{"path", "folder-tools"}, {"name", name}})).status_code, 400) << name;
        EXPECT_EQ(post("rename", body({{"transfer", ""}, {"source", "folder-tools/Film"}, {"new_name", name}})).status_code, 400) << name;
    }
    EXPECT_EQ(post("folder", body({{"path", "../.."}, {"name", "x"}})).status_code, 403);
    EXPECT_EQ(post("folder", body({{"path", "folder-tools/none"}, {"name", "x"}})).status_code, 404);
    EXPECT_EQ(post("folder", Json::Value(Json::arrayValue)).status_code, 400);

    EXPECT_EQ(post("rename", body({{"transfer", ""}, {"source", "folder-tools/Film"}, {"new_name", "Movie"}})).status_code, 200);
    EXPECT_EQ(post("move", body({{"transfer", ""}, {"source", "folder-tools/Movie"}, {"destination", "folder-tools/Kino & Söhne/Movie"}})).status_code, 200);
    EXPECT_TRUE(fs::exists(root / "folder-tools/Kino & Söhne/Movie/film.mkv"));
    const auto inside = post("move", body({{"transfer", ""}, {"source", "folder-tools"}, {"destination", "folder-tools/Kino & Söhne/x"}}));
    EXPECT_EQ(inside.status_code, 409);
    EXPECT_NE(inside.body.find("into itself"), std::string::npos) << inside.body;
    for (const auto* top : {".", "folder-tools/.."})
        EXPECT_EQ(post("rename", body({{"transfer", ""}, {"source", top}, {"new_name", "x"}})).status_code, 403) << top;
    EXPECT_EQ(post("move", body({{"transfer", ""}, {"source", "folder-tools/Kino & Söhne"}, {"destination", "../outside"}})).status_code, 403);

    const auto list = http_get("/api/tools/folders?path=folder-tools", fixture_->session_cookie);
    EXPECT_EQ(list.status_code, 200);
    Json::Value found;
    std::istringstream stream(list.body);
    ASSERT_TRUE(Json::parseFromStream(Json::CharReaderBuilder(), stream, &found, nullptr));
    ASSERT_EQ(found["folders"].size(), 1u);
    EXPECT_EQ(found["folders"][0].asString(), "Kino & Söhne");
    EXPECT_EQ(http_get("/api/tools/folders?path=../..", fixture_->session_cookie).status_code, 403);
    EXPECT_EQ(http_get("/api/tools/folders?path=").status_code, 401);

    const auto page = http_get("/dir?path=folder-tools", fixture_->session_cookie);
    for (const auto* text : {"data-item=\"folder-tools/Kino%20%26%20S%C3%B6hne\"", "id=\"new-folder\"", "data-rename", "data-move", "const here = \"folder-tools\""})
        EXPECT_NE(page.body.find(text), std::string::npos) << text;
    fs::remove_all(root / "folder-tools");
}

TEST_F(WebIntegrationTest, FilesAreCopiedInTheBackground)
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "tf-dir-browser-integration";
    fs::create_directories(root / "copy-tools/Target");
    std::ofstream(root / "copy-tools/a.txt") << "one";
    std::ofstream(root / "copy-tools/b.txt") << "three";
    const auto post = [&](const char* path, const std::string& body) { return http_post(path, body, fixture_->session_cookie, fixture_->csrf_token); };
    const auto parse = [](const std::string& text) {
        Json::Value value;
        std::istringstream stream(text);
        EXPECT_TRUE(Json::parseFromStream(Json::CharReaderBuilder(), stream, &value, nullptr)) << text;
        return value;
    };
    EXPECT_EQ(http_get("/api/tools/copies").status_code, 401);
    for (const auto* wrong : {"{}", "[]", R"({"sources":[],"folder":""})", R"({"sources":"a","folder":""})"})
        EXPECT_EQ(post("/api/tools/copy", wrong).status_code, 400) << wrong;
    for (const auto* denied : {R"({"sources":["../x"],"folder":""})", R"({"sources":[""],"folder":"copy-tools"})", R"({"sources":[1],"folder":""})",
                               R"({"sources":["copy-tools/a.txt"],"folder":"../.."})"})
        EXPECT_EQ(post("/api/tools/copy", denied).status_code, 403) << denied;
    EXPECT_EQ(post("/api/tools/copy", R"({"sources":["copy-tools/none"],"folder":""})").status_code, 404);

    const auto started = post("/api/tools/copy", R"({"sources":["copy-tools/a.txt","copy-tools/b.txt"],"folder":"copy-tools/Target"})");
    ASSERT_EQ(started.status_code, 200) << started.body;
    Json::Value job;
    for (int i = 0; i < 200 && job["state"] != "done"; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const auto jobs = parse(http_get("/api/tools/copies", fixture_->session_cookie).body);
        ASSERT_EQ(jobs.size(), 1u);
        job = jobs[0];
    }
    EXPECT_EQ(job["id"], parse(started.body)["id"]);
    EXPECT_EQ(job["name"].asString(), "a.txt");
    EXPECT_EQ(job["folder"].asString(), "copy-tools/Target");
    EXPECT_EQ(job["copied"].asInt(), 2);
    EXPECT_EQ(job["total_bytes"].asInt(), 8);
    EXPECT_EQ(job["done_bytes"].asInt(), 8);
    EXPECT_TRUE(job["problems"].empty());
    EXPECT_EQ(fs::file_size(root / "copy-tools/Target/b.txt"), 5u);
    const auto dismiss = "{\"id\":" + job["id"].asString() + "}";
    EXPECT_EQ(post("/api/tools/copies/cancel", dismiss).status_code, 200);
    EXPECT_EQ(post("/api/tools/copies/cancel", dismiss).status_code, 404);
    EXPECT_EQ(post("/api/tools/copies/cancel", "{}").status_code, 400);
    EXPECT_TRUE(parse(http_get("/api/tools/copies", fixture_->session_cookie).body).empty());
    fs::remove_all(root / "copy-tools");
}

// An account that is not an administrator, signed in
struct OrdinaryUser
{
    std::string id, session, csrf;
    OrdinaryUser(TestFixture& fixture, const std::string& name) : id(name + "-id")
    {
        tf::domain::User user;
        user.id = id;
        user.username = name;
        user.password_hash = fixture.hasher->hash("user-pass-1");
        user.role = tf::domain::UserRole::User;
        fixture.user_repo->save(user);
        const auto answer = http_post("/api/auth/login", R"({"username":")" + name + R"(","password":"user-pass-1"})", "", "");
        Json::Value json;
        Json::Reader().parse(answer.body, json);
        session = json["session_id"].asString();
        csrf = json["csrf_token"].asString();
    }
};

TEST_F(WebIntegrationTest, AdministratorsTestThePorts)
{
    const OrdinaryUser user(*fixture_, "porter");
    EXPECT_EQ(http_post("/api/admin/check/ports", "{}", user.session, user.csrf).status_code, 403);
    EXPECT_EQ(http_get("/api/admin/check/ports", fixture_->session_cookie).status_code, 405) << "only on demand";
    for (int i = 0; i < 2; ++i)  // Also a second time
    {
        const auto response = http_post("/api/admin/check/ports", "{}", fixture_->session_cookie, fixture_->csrf_token);
        ASSERT_EQ(response.status_code, 200) << response.body;
        Json::Value root;
        std::istringstream stream(response.body);
        ASSERT_TRUE(Json::parseFromStream(Json::CharReaderBuilder(), stream, &root, nullptr));
        ASSERT_EQ(root["ports"].size(), 2u);
        EXPECT_EQ(root["ports"][0]["state"], "proxy");
        EXPECT_EQ(root["ports"][1]["state"], "not_listening");
        EXPECT_EQ(root["ports"][1]["port"], 4662);
    }
}

TEST_F(WebIntegrationTest, UsersReachOnlyFilesOfTheirOwnTransfers)
{
    namespace fs = std::filesystem;
    fs::create_directories(fs::temp_directory_path() / "tf-dir-browser-integration/private");
    const auto root = fs::canonical(fs::temp_directory_path() / "tf-dir-browser-integration");
    fs::create_directories(root / "shelf");
    std::ofstream(root / "private/secret.nfo") << "SECRET";
    std::ofstream(root / "shelf/mine.nfo") << "MINE";
    std::ofstream(root / "shelf/theirs.nfo") << "THEIRS";
    OrdinaryUser user(*fixture_, "sam");
    ASSERT_FALSE(user.session.empty());
    const auto add = [&](const std::string& id, const std::string& owner, const fs::path& output) {
        tf::domain::Transfer transfer;
        transfer.id = id;
        transfer.owner_user_id = owner;
        transfer.source = "https://example.com/" + id;
        transfer.destination = root.string() + "/";  // The whole download folder
        transfer.output_path = output.string();
        transfer.status = tf::domain::TransferStatus::Completed;
        fixture_->transfer_repo->save(transfer);
    };
    add("sams", user.id, root / "shelf/mine.nfo");
    add("sams-gone", user.id, root / "shelf/theirs.nfo");  // Deleted, and the name used by another since
    add("other", "admin-test-001", root / "shelf/theirs.nfo");
    const auto post = [&](const std::string& route, const std::string& body) {
        return http_post(route, body, user.session, user.csrf).status_code;
    };
    for (const std::string transfer : {"sams", "sams-gone", "other", ""})
        for (const std::string file : {"private/secret.nfo", "shelf/theirs.nfo", "shelf", "private", ""})
        {
            const auto query = "?transfer=" + transfer + "&path=" + file;
            const auto json = [&](const std::string& key, const std::string& rest) {
                return R"({"transfer":")" + transfer + R"(",")" + key + R"(":")" + file + "\"" + rest + "}";
            };
            EXPECT_EQ(http_get("/api/files/download" + query, user.session).status_code, 403) << query;
            EXPECT_EQ(http_get("/api/files/stream" + query, user.session).status_code, 403) << query;
            EXPECT_EQ(http_get("/api/tools/nfo" + query, user.session).status_code, 403) << query;
            EXPECT_EQ(http_get("/tools/rename?transfer=" + transfer + "&file=" + file, user.session).status_code, 403) << query;
            EXPECT_EQ(post("/api/tools/rename", json("source", R"(,"new_name":"x.txt")")), 403) << query;
            EXPECT_EQ(post("/api/tools/move", json("source", R"(,"destination":"shelf/x.txt")")), 403) << query;
            EXPECT_EQ(post("/api/tools/uncomp", json("archive_path", R"(,"destination":"shelf")")), 403) << query;
            if (!file.empty()) { EXPECT_EQ(post("/api/files/delete", json("path", R"(,"recursive":true)")), 403) << query; }
        }
    EXPECT_TRUE(fs::exists(root / "private/secret.nfo"));
    EXPECT_TRUE(fs::exists(root / "shelf/theirs.nfo"));

    // Their own, by path or by the name in the file list
    EXPECT_EQ(http_get("/api/files/download?transfer=sams&path=mine.nfo", user.session).body, "MINE");
    EXPECT_EQ(http_get("/api/tools/nfo?transfer=sams&path=shelf/mine.nfo", user.session).body, "MINE");

    // Names of others' files are not shown, nor whether they exist
    const auto top = http_get("/dir", user.session);
    EXPECT_EQ(top.status_code, 200);
    EXPECT_NE(top.body.find("shelf"), std::string::npos);
    EXPECT_NE(top.body.find("1 item<"), std::string::npos);
    EXPECT_EQ(top.body.find("private"), std::string::npos);
    const auto shelf = http_get("/dir?path=shelf", user.session).body;
    EXPECT_NE(shelf.find("mine.nfo"), std::string::npos);
    EXPECT_EQ(shelf.find("theirs.nfo"), std::string::npos);
    EXPECT_EQ(http_get("/dir?path=private", user.session).status_code, 302);
    EXPECT_EQ(http_get("/dir?path=missing", user.session).status_code, 302);
    EXPECT_NE(http_get("/dir", fixture_->session_cookie).body.find("private"), std::string::npos);

    EXPECT_EQ(post("/api/tools/rename", R"({"transfer":"sams","source":"mine.nfo","new_name":"renamed.nfo"})"), 200);
    EXPECT_EQ(http_get("/api/files/download?transfer=sams&path=renamed.nfo", user.session).body, "MINE") << "still theirs";
    EXPECT_EQ(post("/api/files/delete", R"({"transfer":"sams","path":"renamed.nfo"})"), 200);
    EXPECT_FALSE(fs::exists(root / "shelf/renamed.nfo"));
    fs::remove_all(root);
}

TEST_F(WebIntegrationTest, OnlyAdministratorsMakeTorrents)
{
    OrdinaryUser user(*fixture_, "tess");
    EXPECT_EQ(http_get("/maketorrent", user.session).status_code, 403);
    EXPECT_EQ(http_get("/MakeTorrent", user.session).status_code, 403);
    EXPECT_EQ(http_post("/api/maketorrent", "{}", user.session, user.csrf).status_code, 403);
    EXPECT_EQ(http_get("/api/maketorrent/download?id=x", user.session).status_code, 403);
    EXPECT_EQ(http_get("/maketorrent", fixture_->session_cookie).status_code, 200);
}

// Files in the working folder, where downloads are by default, are not pages.
TEST_F(WebIntegrationTest, NeverServesFilesFromTheWorkingFolder)
{
    namespace fs = std::filesystem;
    const fs::path folder = "static-file-test";
    fs::create_directories(folder);
    for (const auto* name : {"index.html", "page.html", "note.txt", "script.js"}) std::ofstream(folder / name) << "LEAK";
    for (const auto* path : {"", "/", "/index.html", "/page.html", "/note.txt", "/script.js"})
    {
        const auto answer = http_get("/static-file-test" + std::string(path), fixture_->session_cookie);
        EXPECT_EQ(answer.status_code, 404) << path;
        EXPECT_EQ(answer.body.find("LEAK"), std::string::npos) << path;
    }
    fs::remove_all(folder);
}

TEST_F(WebIntegrationTest, ANewPasswordEndsOtherSessions)
{
    OrdinaryUser user(*fixture_, "uma");
    const auto other = fixture_->auth_service->login("uma", "user-pass-1");
    const auto remembered = fixture_->auth_service->create_remember_token(user.id);
    ASSERT_TRUE(other && remembered);
    ASSERT_EQ(http_get("/api/profile", other->id).status_code, 200);
    CURL* curl = curl_easy_init();
    curl_slist* headers = curl_slist_append(nullptr, "Content-Type: application/json");
    headers = curl_slist_append(headers, ("Cookie: fs_session=" + user.session).c_str());
    headers = curl_slist_append(headers, ("X-FS-CSRF: " + user.csrf).c_str());
    curl_easy_setopt(curl, CURLOPT_URL, "http://127.0.0.1:18080/api/profile/password");
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, R"({"current_password":"user-pass-1","new_password":"another-pass-2"})");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char*, size_t size, size_t count, void*) -> size_t { return size * count; });
    curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    EXPECT_EQ(status, 200);
    EXPECT_EQ(http_get("/api/profile", other->id).status_code, 401);
    EXPECT_FALSE(fixture_->auth_service->login_with_remember_token(*remembered));
    EXPECT_EQ(http_get("/api/profile", user.session).status_code, 200) << "this one stays";
}

TEST_F(WebIntegrationTest, HasItsOwnPageForMissingAddresses)
{
    for (const auto* path : {"/nowhere", "/downloads/test.html", "/%3Cscript%3E"})
    {
        const auto page = http_get(path, fixture_->session_cookie);
        EXPECT_EQ(page.status_code, 404) << path;
        EXPECT_NE(page.body.find("Page not found"), std::string::npos) << path;
        EXPECT_NE(page.body.find("href=\"/\""), std::string::npos) << path;
        EXPECT_EQ(page.body.find("drogon"), std::string::npos) << path;
    }
    const auto api = http_get("/api/nowhere", fixture_->session_cookie);
    EXPECT_EQ(api.status_code, 404);
    EXPECT_NE(api.body.find("\"error\""), std::string::npos) << api.body;
    EXPECT_EQ(http_get("/api/nowhere").status_code, 401) << "says nothing to strangers";
    EXPECT_EQ(http_post("/dir", "{}", fixture_->session_cookie, fixture_->csrf_token).body.find("drogon"), std::string::npos);
}

TEST_F(WebIntegrationTest, SendsSecurityHeaders)
{
    for (const auto* path : {"/login", "/", "/api/profile", "/css/style.css", "/nowhere"})
    {
        std::string headers;
        CURL* curl = curl_easy_init();
        curl_easy_setopt(curl, CURLOPT_URL, ("http://127.0.0.1:18080" + std::string(path)).c_str());
        curl_easy_setopt(curl, CURLOPT_COOKIE, ("fs_session=" + fixture_->session_cookie).c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char*, size_t size, size_t count, void*) -> size_t { return size * count; });
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &headers);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, +[](char* data, size_t size, size_t count, void* target) -> size_t {
            for (std::size_t i = 0; i < size * count; ++i) *static_cast<std::string*>(target) += static_cast<char>(std::tolower(static_cast<unsigned char>(data[i])));
            return size * count;
        });
        curl_easy_perform(curl);
        curl_easy_cleanup(curl);
        for (const auto* header : {"content-security-policy: default-src 'self'", "frame-ancestors 'none'", "x-frame-options: deny",
                                   "x-content-type-options: nosniff", "referrer-policy: same-origin"})
            EXPECT_NE(headers.find(header), std::string::npos) << path << ' ' << header;
        EXPECT_EQ(headers.find("server:"), std::string::npos) << path;
    }
}

TEST_F(WebIntegrationTest, FileToolsExtractsZipAndTarGz)
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "tf-dir-browser-integration";
    const auto folder = root / "file-tools-extraction";
    const auto extracted = folder / "extracted";
    fs::create_directories(extracted);

    const auto create_archives = std::string(R"PY(
import io
import pathlib
import sys
import tarfile
import zipfile
root = pathlib.Path(sys.argv[1])
with zipfile.ZipFile(root / "safe.zip", "w") as archive:
    archive.writestr("safe.txt", "zip contents")
with zipfile.ZipFile(root / "unsafe.zip", "w") as archive:
    archive.writestr("../outside.txt", "unsafe")
with tarfile.open(root / "safe.tar.gz", "w:gz") as archive:
    data = b"tar contents"
    info = tarfile.TarInfo("safe-tar.txt")
    info.size = len(data)
    archive.addfile(info, io.BytesIO(data))
with tarfile.open(root / "unsafe.tar.gz", "w:gz") as archive:
    info = tarfile.TarInfo("malicious-link")
    info.type = tarfile.SYMTYPE
    info.linkname = "/etc"
    archive.addfile(info)
)PY");

    const auto command = std::string("python3 -c ") +
        "'" + create_archives + "' '" + folder.string() + "'";
    ASSERT_EQ(std::system(command.c_str()), 0);

    for (const auto& name : {"safe.zip", "safe.tar.gz"})
    {
        Json::Value body;
        body["transfer"] = "";
        body["archive_path"] = (folder / name).string();
        body["destination"] = extracted.string();
        auto response = http_post(
            "/api/tools/uncomp", Json::FastWriter().write(body),
            fixture_->session_cookie, fixture_->csrf_token);
        EXPECT_EQ(response.status_code, 200) << name << ": " << response.body;
    }
    EXPECT_TRUE(fs::exists(extracted / "safe.txt"));
    EXPECT_TRUE(fs::exists(extracted / "safe-tar.txt"));

    for (const auto& name : {"unsafe.zip", "unsafe.tar.gz"})
    {
        Json::Value body;
        body["transfer"] = "";
        body["archive_path"] = (folder / name).string();
        body["destination"] = extracted.string();
        auto response = http_post(
            "/api/tools/uncomp", Json::FastWriter().write(body),
            fixture_->session_cookie, fixture_->csrf_token);
        EXPECT_EQ(response.status_code, 400) << name << ": " << response.body;
    }
    EXPECT_FALSE(fs::exists(folder / "outside.txt"));
    EXPECT_FALSE(fs::exists(extracted / "malicious-link"));
    fs::remove_all(folder);
}

TEST(FileToolsPathValidation, RejectsTraversalAndOutsideRoot)
{
    namespace fs = std::filesystem;
    using tf::infrastructure::web::FileToolsController;
    const auto root = fs::temp_directory_path() / "tf-file-tools-path-validation";
    fs::create_directories(root / "subdir");
    fs::path resolved;
    EXPECT_TRUE(FileToolsController::resolve(root, "subdir/example.nfo", resolved));
    EXPECT_EQ(resolved, root / "subdir/example.nfo");
    EXPECT_FALSE(FileToolsController::resolve(root, "../escape.nfo", resolved));
    EXPECT_FALSE(FileToolsController::resolve(root, "/etc/passwd", resolved));
    EXPECT_FALSE(FileToolsController::resolve(root, "", resolved));
    const auto outside = fs::temp_directory_path() / "tf-file-tools-outside";
    fs::create_directories(outside);
    std::error_code ec;
    fs::create_directory_symlink(outside, root / "escape-link", ec);
    if (!ec)
    {
        EXPECT_FALSE(FileToolsController::resolve(root, "escape-link/file.nfo", resolved));
    }
    fs::remove_all(root);
    fs::remove_all(outside);
}


TEST_F(WebIntegrationTest, TorrentSearchPageContainsSearchForm)
{
    fixture_->login();
    const auto response = http_get("/search", fixture_->session_cookie);
    EXPECT_EQ(response.status_code, 200);
    EXPECT_NE(response.body.find("torrent-search-form"), std::string::npos);
    EXPECT_NE(response.body.find("search-results"), std::string::npos);
    EXPECT_NE(response.body.find("Mock"), std::string::npos);
}

TEST_F(WebIntegrationTest, TorrentSearchApiReturnsMockResultsSortedBySeeds)
{
    fixture_->login();
    const auto response = http_post(
        "/api/search",
        R"({"query":"ubuntu","engines":["Mock"]})",
        fixture_->session_cookie,
        fixture_->csrf_token);
    ASSERT_EQ(response.status_code, 200) << response.body;
    Json::CharReaderBuilder reader;
    Json::Value json;
    std::istringstream stream(response.body);
    ASSERT_TRUE(Json::parseFromStream(reader, stream, &json, nullptr));
    ASSERT_EQ(json["results"].size(), 2u);
    EXPECT_EQ(json["results"][0]["name"].asString(), "Ubuntu fast");
    EXPECT_EQ(json["results"][0]["seeds"].asInt(), 100);
    EXPECT_EQ(json["results"][1]["name"].asString(), "Ubuntu slow");
}

TEST_F(WebIntegrationTest, TorrentSearchKeepsResultsWithoutSeeds)
{
    fixture_->login();
    const auto response = http_post("/api/search", R"({"query":"many","engines":["Mock"]})", fixture_->session_cookie, fixture_->csrf_token);
    ASSERT_EQ(response.status_code, 200) << response.body;
    Json::Value json;
    std::istringstream stream(response.body);
    ASSERT_TRUE(Json::parseFromStream(Json::CharReaderBuilder(), stream, &json, nullptr));
    ASSERT_EQ(json["results"].size(), 90u);
    EXPECT_EQ(json["results"][29]["name"], "Known");
    EXPECT_EQ(json["results"][30]["name"], "Unknown");
    EXPECT_EQ(json["results"][49]["name"], "Unknown");
    EXPECT_EQ(json["results"][50]["name"], "Known");
    EXPECT_EQ(json["results"][89]["name"], "Unknown");
    EXPECT_TRUE(json["results"][30]["seeds"].isNull());
    EXPECT_TRUE(json["results"][30]["peers"].isNull());
}

TEST_F(WebIntegrationTest, TorrentSearchResultCanAddTransfer)
{
    fixture_->login();
    const auto response = http_post(
        "/api/search/transfer",
        R"({"url":"magnet:?xt=urn:btih:2222222222222222222222222222222222222222"})",
        fixture_->session_cookie,
        fixture_->csrf_token);
    ASSERT_EQ(response.status_code, 201) << response.body;
    EXPECT_EQ(fixture_->transfer_repo->list().size(), 1u);
}

TEST_F(WebIntegrationTest, MakeTorrentGeneratesAndDownloads)
{
    namespace fs = std::filesystem;
    // Create a test file under the root directory
    const auto root = fs::temp_directory_path() / "tf-make-torrent-root";
    const auto uploads = fs::temp_directory_path() / "tf-make-torrent-uploads";
    fs::create_directories(root);
    fs::create_directories(uploads);
    const auto test_file = root / "test-data.bin";
    {
        std::ofstream out(test_file, std::ios::binary);
        out.write(std::string(512 * 1024, 'X').data(), 512 * 1024);
    }

    // Generate torrent
    auto gen = http_post("/api/maketorrent",
        R"({"path":")" + test_file.string() + R"(","tracker_url":"http://tracker.example/announce","piece_length":0,"private":false,"web_seeds":[],"add_as_transfer":false})",
        fixture_->session_cookie, fixture_->csrf_token);
    ASSERT_EQ(gen.status_code, 200) << gen.body;

    Json::CharReaderBuilder reader;
    Json::Value result;
    std::istringstream stream(gen.body);
    Json::parseFromStream(reader, stream, &result, nullptr);

    EXPECT_EQ(result["name"].asString(), "test-data.bin");
    EXPECT_GT(result["size"].asInt64(), 0);
    EXPECT_GT(result["pieces"].asInt(), 0);
    EXPECT_FALSE(result["info_hash"].asString().empty());
    EXPECT_EQ(result["info_hash"].asString().size(), 40u); // SHA-1 hex

    // Download the .torrent
    auto dl = http_get(result["download_url"].asString(), fixture_->session_cookie);
    ASSERT_EQ(dl.status_code, 200) << dl.body;
    EXPECT_GT(dl.body.size(), 100u); // bencoded torrent should be non-trivial
    // Verify it starts with 'd' (bencode dict)
    EXPECT_EQ(dl.body[0], 'd');

    fs::remove_all(root);
    fs::remove_all(uploads);
}


TEST_F(WebIntegrationTest, CreatedTransferHasLogFileAndLogApiReturnsLines)
{
    auto created_response = http_post("/api/transfers",
        R"({"source":"https://example.com/log-test.zip","destination":"/downloads"})",
        fixture_->session_cookie, fixture_->csrf_token);
    ASSERT_EQ(created_response.status_code, 201);

    Json::CharReaderBuilder reader;
    Json::Value created;
    std::istringstream created_stream(created_response.body);
    ASSERT_TRUE(Json::parseFromStream(reader, created_stream, &created, nullptr));
    const auto id = created["id"].asString();

    EXPECT_TRUE(std::filesystem::exists(fixture_->transfer_logger->log_path(id)));
    const auto log_response = http_get("/api/transfers/" + id + "/log",
                                       fixture_->session_cookie);
    ASSERT_EQ(log_response.status_code, 200);
    Json::Value log;
    std::istringstream log_stream(log_response.body);
    ASSERT_TRUE(Json::parseFromStream(reader, log_stream, &log, nullptr));
    ASSERT_TRUE(log["lines"].isArray());
    ASSERT_EQ(log["lines"].size(), 1u);
    EXPECT_NE(log["lines"][0].asString().find("Created"), std::string::npos);
    EXPECT_EQ(http_get("/api/transfers/missing/log", fixture_->session_cookie).status_code, 404);
    std::filesystem::remove(fixture_->transfer_logger->log_path(id));
}


// HTTP coverage for features previously exercised primarily at service level.
TEST_F(WebIntegrationTest, RememberMeRestoresSessionWithoutSessionCookie)
{
    CURL* curl = curl_easy_init();
    ASSERT_NE(curl, nullptr);
    std::string headers_text;
    struct curl_slist* headers = curl_slist_append(nullptr, "Content-Type: application/json");
    curl_easy_setopt(curl, CURLOPT_URL, "http://127.0.0.1:18080/api/auth/login");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS,
                     R"({"username":"admin","password":"secret","remember_me":true})");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION,
        +[](char* data, size_t size, size_t count, void* out) -> size_t {
            static_cast<std::string*>(out)->append(data, size * count);
            return size * count;
        });
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &headers_text);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
        +[](char*, size_t size, size_t count, void*) -> size_t { return size * count; });
    ASSERT_EQ(curl_easy_perform(curl), CURLE_OK);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    const auto start = headers_text.find("fs_remember=");
    ASSERT_NE(start, std::string::npos) << "Login response headers:\n" << headers_text;
    const auto end = headers_text.find(';', start);
    ASSERT_NE(end, std::string::npos);
    const auto remember_cookie = headers_text.substr(start, end - start);
    const auto token = remember_cookie.substr(std::string("fs_remember=").size());
    ASSERT_TRUE(fixture_->remember_tokens->find_by_token(token).has_value())
        << "Remember token was not persisted";

    std::string restored_headers;
    curl = curl_easy_init();
    ASSERT_NE(curl, nullptr);
    curl_easy_setopt(curl, CURLOPT_URL, "http://127.0.0.1:18080/");
    curl_easy_setopt(curl, CURLOPT_COOKIE, remember_cookie.c_str());
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION,
        +[](char* data, size_t size, size_t count, void* out) -> size_t {
            static_cast<std::string*>(out)->append(data, size * count);
            return size * count;
        });
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &restored_headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
        +[](char*, size_t size, size_t count, void*) -> size_t { return size * count; });
    ASSERT_EQ(curl_easy_perform(curl), CURLE_OK);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    EXPECT_EQ(status, 200) << restored_headers;
    EXPECT_NE(restored_headers.find("fs_session="), std::string::npos) << restored_headers;
}

TEST_F(WebIntegrationTest, ReorderTransferChangesApiListOrder)
{
    std::vector<std::string> ids;
    for (int i = 0; i < 3; ++i)
    {
        auto response = http_post("/api/transfers",
            R"({"source":"https://example.com/reorder.zip","destination":"/downloads"})",
            fixture_->session_cookie, fixture_->csrf_token);
        ASSERT_EQ(response.status_code, 201);
        Json::Value json;
        Json::CharReaderBuilder reader;
        std::istringstream input(response.body);
        ASSERT_TRUE(Json::parseFromStream(reader, input, &json, nullptr));
        ids.push_back(json["id"].asString());
    }
    auto response = http_post("/api/transfers/" + ids[0] + "/reorder",
        "{\"after_id\":\"" + ids[2] + "\"}",
        fixture_->session_cookie, fixture_->csrf_token);
    ASSERT_EQ(response.status_code, 200) << response.body;
    auto listing = http_get("/api/transfers", fixture_->session_cookie);
    ASSERT_EQ(listing.status_code, 200);
    Json::Value transfers;
    Json::CharReaderBuilder reader;
    std::istringstream input(listing.body);
    ASSERT_TRUE(Json::parseFromStream(reader, input, &transfers, nullptr));
    ASSERT_EQ(transfers.size(), 3u);
    std::vector<std::string> ordered;
    for (const auto& transfer : transfers) ordered.push_back(transfer["id"].asString());
    const auto moved = std::find(ordered.begin(), ordered.end(), ids[0]);
    const auto anchor = std::find(ordered.begin(), ordered.end(), ids[2]);
    ASSERT_NE(moved, ordered.end());
    ASSERT_NE(anchor, ordered.end());
    EXPECT_EQ(moved, anchor + 1);
}

TEST_F(WebIntegrationTest, CompletedTransferChecksumsViaHttp)
{
    const auto file = std::filesystem::temp_directory_path() / "tf-web-checksum-test.txt";
    { std::ofstream output(file, std::ios::binary); output << "hello"; }
    auto response = http_post("/api/transfers",
        "{\"source\":\"https://example.com/checksum.txt\",\"destination\":\"" + file.string() + "\"}",
        fixture_->session_cookie, fixture_->csrf_token);
    ASSERT_EQ(response.status_code, 201);
    Json::Value created;
    Json::CharReaderBuilder reader;
    std::istringstream input(response.body);
    ASSERT_TRUE(Json::parseFromStream(reader, input, &created, nullptr));
    const auto id = created["id"].asString();
    fixture_->transfer_manager->update_status(id, tf::domain::TransferStatus::Completed);
    const auto route = "/api/transfers/" + id + "/checksums";
    const auto first_file = [&](const HttpResponse& answer) {
        EXPECT_EQ(answer.status_code, 200) << answer.body;
        Json::Value result;
        std::istringstream body(answer.body);
        EXPECT_TRUE(Json::parseFromStream(reader, body, &result, nullptr));
        EXPECT_EQ(result["files"].size(), 1u);
        return result["files"][0];
    };
    // Looking starts nothing, as large files take minutes.
    EXPECT_EQ(first_file(http_get(route, fixture_->session_cookie))["state"].asString(), "none");
    auto answer = first_file(http_post(route, "{}", fixture_->session_cookie, fixture_->csrf_token));
    for (int i = 0; i < 100 && answer["state"].asString() != "done"; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        answer = first_file(http_get(route, fixture_->session_cookie));
    }
    EXPECT_EQ(answer["md5"].asString(), "5d41402abc4b2a76b9719d911017c592");
    EXPECT_NE(http_post(route, "{}", fixture_->session_cookie, "").status_code, 200) << "without the page's token";
    std::filesystem::remove(file);
}

TEST_F(WebIntegrationTest, AdminBackupCreateListAndDownload)
{
    auto created = http_post("/api/admin/backup/create", "{}",
                             fixture_->session_cookie, fixture_->csrf_token);
    ASSERT_EQ(created.status_code, 200) << created.body;
    Json::Value json;
    Json::CharReaderBuilder reader;
    std::istringstream created_input(created.body);
    ASSERT_TRUE(Json::parseFromStream(reader, created_input, &json, nullptr));
    const auto filename = json["filename"].asString();
    ASSERT_FALSE(filename.empty());
    auto listing = http_get("/api/admin/backup/list", fixture_->session_cookie);
    ASSERT_EQ(listing.status_code, 200);
    std::istringstream list_input(listing.body);
    ASSERT_TRUE(Json::parseFromStream(reader, list_input, &json, nullptr));
    ASSERT_TRUE(json["backups"].isArray());
    ASSERT_FALSE(json["backups"].empty());
    EXPECT_EQ(json["backups"][0]["filename"].asString(), filename);
    auto download = http_get("/api/admin/backup/" + filename, fixture_->session_cookie);
    EXPECT_EQ(download.status_code, 200);
    EXPECT_EQ(download.body.substr(0, 15), "SQLite format 3");
}

TEST_F(WebIntegrationTest, AdminMaintenanceVacuumAndCleanup)
{
    for (const char* action : {"vacuum", "cleanup"})
    {
        auto response = http_post(std::string("/api/admin/maintenance/") + action,
                                  "{}", fixture_->session_cookie, fixture_->csrf_token);
        EXPECT_EQ(response.status_code, 200) << action << ": " << response.body;
        EXPECT_NE(response.body.find("\"success\":true"), std::string::npos);
    }
}

TEST_F(WebIntegrationTest, AdminMaintenanceLockAndUnlock)
{
    auto lock = http_post("/api/admin/maintenance/lock", "{}",
                          fixture_->session_cookie, fixture_->csrf_token);
    ASSERT_EQ(lock.status_code, 200) << lock.body;
    EXPECT_TRUE(fixture_->maintenance->locked());
    const auto status = http_get("/api/admin/maintenance", fixture_->session_cookie);
    EXPECT_EQ(status.status_code, 200);
    EXPECT_NE(status.body.find("\"locked\":true"), std::string::npos) << status.body;
    EXPECT_NE(http_get("/api/admin/maintenance").status_code, 200);
    auto unlock = http_post("/api/admin/maintenance/unlock", "{}",
                            fixture_->session_cookie, fixture_->csrf_token);
    EXPECT_EQ(unlock.status_code, 200) << unlock.body;
    EXPECT_FALSE(fixture_->maintenance->locked());
}

TEST_F(WebIntegrationTest, AdminProcessesReturnsJsonArray)
{
    auto response = http_get("/api/admin/processes", fixture_->session_cookie);
    ASSERT_EQ(response.status_code, 200) << response.body;
    Json::Value result;
    Json::CharReaderBuilder reader;
    std::istringstream input(response.body);
    ASSERT_TRUE(Json::parseFromStream(reader, input, &result, nullptr));
    EXPECT_TRUE(result["processes"].isArray());
    EXPECT_EQ(http_get("/api/admin/processes").status_code, 401);
}

TEST_F(WebIntegrationTest, TransferRssHttpResponseContainsItems)
{
    auto created = http_post("/api/transfers",
        R"({"source":"https://example.com/rss-integration.zip","destination":"/downloads"})",
        fixture_->session_cookie, fixture_->csrf_token);
    ASSERT_EQ(created.status_code, 201);
    auto response = http_get("/transfers.rss", fixture_->session_cookie);
    ASSERT_EQ(response.status_code, 200);
    EXPECT_NE(response.body.find("<rss"), std::string::npos);
    EXPECT_NE(response.body.find("<item>"), std::string::npos);
}


// Access control applied by SecurityGate
long request_status(const char* method, const std::string& path, const std::string& session = "",
                    const std::string& csrf = "", const std::string& body = "")
{
    CURL* curl = curl_easy_init();
    struct curl_slist* headers = curl_slist_append(nullptr, "Content-Type: application/json");
    if (!session.empty()) headers = curl_slist_append(headers, ("Cookie: fs_session=" + session).c_str());
    if (!csrf.empty()) headers = curl_slist_append(headers, ("X-FS-CSRF: " + csrf).c_str());
    curl_easy_setopt(curl, CURLOPT_URL, ("http://127.0.0.1:18080" + path).c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);
    if (!body.empty()) curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
        +[](char*, size_t size, size_t count, void*) -> size_t { return size * count; });
    long status = 0;
    curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return status;
}

const char* const kNewAdmin = R"({"username":"intruder","password":"x","role":"Admin"})";

TEST_F(WebIntegrationTest, AnonymousRequestsAreRefused)
{
    EXPECT_EQ(request_status("GET", "/admin/users"), 302);
    EXPECT_EQ(request_status("POST", "/admin/users", "", "", kNewAdmin), 401);
    EXPECT_EQ(request_status("POST", "/ADMIN/users", "", "", kNewAdmin), 401);
    EXPECT_EQ(request_status("DELETE", "/admin/users/admin-test-001"), 401);
    EXPECT_EQ(request_status("POST", "/admin/watch-dirs", "", "", R"({"path":"/tmp"})"), 401);
    EXPECT_EQ(request_status("GET", "/api/events"), 401);
    EXPECT_EQ(request_status("GET", "/no-such-page"), 302);
    EXPECT_FALSE(fixture_->user_repo->find_by_username("intruder").has_value());
    EXPECT_TRUE(fixture_->user_repo->find_by_id("admin-test-001").has_value());
}

TEST_F(WebIntegrationTest, NonAdminCannotUseAdminRoutes)
{
    tf::domain::User user;
    user.id = "plain-user";
    user.username = "plain";
    user.role = tf::domain::UserRole::User;
    fixture_->user_repo->save(user);
    const auto session = fixture_->auth_service->create_session(user.id)->id;
    const auto csrf = tf::infrastructure::web::derive_csrf_nonce(session);

    EXPECT_EQ(request_status("GET", "/api/transfers", session), 200);
    for (const auto* path : {"/admin", "/admin/users", "/ADMIN/Users", "/Api/Admin/backup/list"})
        EXPECT_EQ(request_status("GET", path, session), 403) << path;
    EXPECT_EQ(request_status("POST", "/ADMIN/users", session, csrf, kNewAdmin), 403);
    EXPECT_FALSE(fixture_->user_repo->find_by_username("intruder").has_value());
}

TEST_F(WebIntegrationTest, WritesRequireTheSessionsCsrfToken)
{
    const auto& session = fixture_->session_cookie;
    EXPECT_EQ(request_status("POST", "/admin/users", session, "", kNewAdmin), 403);
    EXPECT_EQ(request_status("POST", "/admin/users", session, "csrf:wrong", kNewAdmin), 403);
    EXPECT_FALSE(fixture_->user_repo->find_by_username("intruder").has_value());
    EXPECT_EQ(request_status("POST", "/admin/users", session, fixture_->csrf_token, kNewAdmin), 201);
    // The token is visible to page scripts, so it must not expose the session.
    EXPECT_EQ(fixture_->csrf_token.find(session.substr(0, 8)), std::string::npos);
    const std::string reversed(session.rend() - 8, session.rend());
    EXPECT_EQ(fixture_->csrf_token.find(reversed), std::string::npos);
}

TEST_F(WebIntegrationTest, EveryPageWithNavigationEmbedsTheCsrfToken)
{
    std::filesystem::create_directories(
        std::filesystem::temp_directory_path() / "tf-dir-browser-integration");
    for (const auto* path : {"/", "/dir", "/activity", "/admin/settings", "/admin/monitor",
                             "/history", "/messages", "/profile", "/search", "/stats", "/maketorrent"})
    {
        const auto page = http_get(path, fixture_->session_cookie);
        EXPECT_EQ(page.status_code, 200) << path;
        EXPECT_NE(page.body.find("content=\"" + fixture_->csrf_token + "\""), std::string::npos) << path;
    }
}

namespace
{
// Status, headers and body of any request; the address includes the port
struct FullResponse { long status{}; std::string headers, body; };
FullResponse send(const std::string& method, const std::string& address, const std::vector<std::string>& headers = {},
                  const std::string& body = "")
{
    FullResponse result;
    CURL* curl = curl_easy_init();
    curl_slist* list = nullptr;
    for (const auto& header : headers) list = curl_slist_append(list, header.c_str());
    const auto collect = +[](char* data, size_t size, size_t count, void* target) -> size_t {
        static_cast<std::string*>(target)->append(data, size * count);
        return size * count;
    };
    curl_easy_setopt(curl, CURLOPT_URL, address.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
    if (!body.empty()) curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);  // The server's own certificate
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);  // It does name this address
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &result.body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, collect);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &result.headers);
    EXPECT_EQ(curl_easy_perform(curl), CURLE_OK) << address;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &result.status);
    curl_slist_free_all(list);
    curl_easy_cleanup(curl);
    return result;
}
}

TEST_F(WebIntegrationTest, HttpsKeepsTheSessionCookieOffPlainHttp)
{
    const std::string credentials = R"({"username":"admin","password":"secret","remember_me":true})";
    const auto secure_cookies = [&](const std::string& address, std::vector<std::string> headers) {
        headers.push_back("Content-Type: application/json");
        const auto response = send("POST", address + "/api/auth/login", headers, credentials);
        EXPECT_EQ(response.status, 200);
        int count = 0;
        for (auto at = response.headers.find("Secure"); at != std::string::npos; at = response.headers.find("Secure", at + 1)) ++count;
        return count;
    };
    EXPECT_EQ(secure_cookies("https://127.0.0.1:18443", {}), 2);  // Session and remember-me
    EXPECT_EQ(secure_cookies("http://127.0.0.1:18080", {}), 0);   // Browsers would refuse it
    EXPECT_EQ(secure_cookies("http://127.0.0.1:18080", {"X-Forwarded-Proto: https"}), 2);
    EXPECT_EQ(send("GET", "https://127.0.0.1:18443/", {"Cookie: fs_session=" + fixture_->session_cookie}).status, 200);
}

TEST_F(WebIntegrationTest, HttpsAddressKeepsHostAndPath)
{
    const auto address = tf::infrastructure::web::SecurityGate::https_address;
    EXPECT_EQ(address("nas.local:8080", "/dir?path=a%20b", 8443), "https://nas.local:8443/dir?path=a%20b");
    EXPECT_EQ(address("192.168.1.5", "/", 443), "https://192.168.1.5/");
    EXPECT_EQ(address("[::1]:8080", "/rss", 8443), "https://[::1]:8443/rss");
    for (const auto* host : {"", "a/b", "user@host", "a\r\nb", "[::1", "a b", ":80"})
        EXPECT_EQ(address(host, "/", 8443), "") << host;
}

TEST_F(WebIntegrationTest, InitialAccountCanOnlyChooseAPassword)
{
    tf::domain::User initial;
    initial.id = "initial";
    initial.username = "initial";
    initial.password_hash = fixture_->hasher->hash("starting");
    initial.role = tf::domain::UserRole::Admin;
    initial.must_change_password = true;
    fixture_->user_repo->save(initial);

    const std::string server = "http://127.0.0.1:18080";
    const auto sign_in = [&](const std::string& password) {
        const auto response = send("POST", server + "/api/auth/login", {"Content-Type: application/json"},
            R"({"username":"initial","remember_me":true,"password":")" + password + "\"}");
        Json::Value result;
        std::istringstream(response.body) >> result;
        return result;
    };
    const auto session = sign_in("starting"), stranger = sign_in("starting");
    EXPECT_TRUE(session["password_change_required"].asBool());
    const std::string cookie = "Cookie: fs_session=" + session["session_id"].asString();
    const std::string token = "X-FS-CSRF: " + session["csrf_token"].asString();
    const std::string foreign = "Cookie: fs_session=" + stranger["session_id"].asString();

    for (const auto* page : {"/", "/admin", "/dir", "/profile"})
    {
        const auto response = send("GET", server + page, {cookie});
        EXPECT_EQ(response.status, 302) << page;
        EXPECT_NE(response.headers.find("/first-password"), std::string::npos) << page;
    }
    EXPECT_EQ(send("GET", server + "/api/transfers", {cookie}).status, 403);
    EXPECT_EQ(send("GET", server + "/transfers.rss", {cookie}).status, 403);
    EXPECT_EQ(send("POST", server + "/admin/users", {cookie, token, "Content-Type: application/json"}, kNewAdmin).status, 403);
    const auto page = send("GET", server + "/first-password", {cookie});
    EXPECT_EQ(page.status, 200);
    EXPECT_NE(page.body.find(session["csrf_token"].asString()), std::string::npos);

    const auto choose = [&](const std::string& password, const std::string& csrf) {
        return send("PUT", server + "/api/profile/password", {cookie, csrf, "Content-Type: application/json"},
                    R"({"new_password":")" + password + "\"}").status;
    };
    EXPECT_EQ(choose("long enough", "X-FS-CSRF: wrong"), 403);
    EXPECT_EQ(choose("short", token), 400);
    EXPECT_EQ(choose("starting", token), 400);  // The same again
    EXPECT_EQ(choose("long enough", token), 200);

    EXPECT_EQ(send("GET", server + "/", {cookie}).status, 200);
    EXPECT_EQ(send("GET", server + "/", {foreign}).status, 302);  // Whoever else knew the first password is out
    EXPECT_EQ(send("GET", server + "/api/transfers", {foreign}).status, 401);
    EXPECT_FALSE(sign_in("starting").isMember("session_id"));
    EXPECT_FALSE(sign_in("long enough").isMember("password_change_required"));
    EXPECT_EQ(choose("another one", token), 400);  // From now on, the current password is needed
    EXPECT_EQ(send("GET", server + "/first-password", {cookie}).status, 302);
}
