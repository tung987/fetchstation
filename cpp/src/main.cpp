#include "application/migration_tool.hpp"
#include "application/file_checksum_service.hpp"
#include "infrastructure/web/search_controller.hpp"
#include "infrastructure/engines/torrent_search_engines.hpp"
#include "application/admin_settings.hpp"
#include "infrastructure/persistence/sqlite_admin_settings_repository.hpp"
#include "infrastructure/web/admin_settings_controller.hpp"
#include "infrastructure/web/admin_links_controller.hpp"
#include "infrastructure/web/admin_version_controller.hpp"
#include "infrastructure/persistence/sqlite_link_repository.hpp"
#include "application/default_authentication_service.hpp"
#include "application/default_transfer_manager.hpp"
#include "application/default_transfer_service.hpp"
#include "application/in_memory_queue_manager.hpp"
#include "application/transfer_scheduler.hpp"
#include "application/transfer_logger.hpp"
#include "infrastructure/config.hpp"
#include "infrastructure/notifier.hpp"
#include "infrastructure/persistence/sqlite_storage_ledger.hpp"
#include "infrastructure/rss_downloader.hpp"
#include "infrastructure/persistence/sqlite_rss_repository.hpp"
#include "infrastructure/web/rss_reader_controller.hpp"
#include "infrastructure/watch_directory_manager.hpp"
#include "infrastructure/engines/libcurl_fetcher_engine.hpp"
#include "infrastructure/engines/libtorrent_engine.hpp"
#include "infrastructure/engines/youtube_engine.hpp"
#include "infrastructure/engines/ed2k_engine.hpp"
#include "infrastructure/engines/usenet_engine.hpp"
#include "infrastructure/events/in_memory_event_bus.hpp"
#include "infrastructure/persistence/schema_manager.hpp"
#include "infrastructure/persistence/sqlite_activity_logger.hpp"
#include "infrastructure/web/activity_controller.hpp"
#include "infrastructure/persistence/sqlite_stats_repository.hpp"
#include "infrastructure/web/stats_controller.hpp"
#include "infrastructure/persistence/sqlite_database.hpp"
#include "infrastructure/persistence/sqlite_session_repository.hpp"
#include "infrastructure/persistence/sqlite_remember_token_repository.hpp"
#include "infrastructure/persistence/sqlite_transfer_repository.hpp"
#include "infrastructure/persistence/sqlite_transfer_settings_repository.hpp"
#include "infrastructure/persistence/sqlite_user_repository.hpp"
#include "infrastructure/persistence/sqlite_user_settings_repository.hpp"
#include "infrastructure/security/argon2id_password_hasher.hpp"
#include "infrastructure/security/tls_certificate.hpp"
#include "application/application.hpp"
#include "infrastructure/web/auth_controller.hpp"
#include "infrastructure/web/profile_controller.hpp"
#include "infrastructure/web/transfer_profile_controller.hpp"
#include "infrastructure/web/user_cookie_controller.hpp"
#include "infrastructure/persistence/sqlite_user_cookie_repository.hpp"
#include "infrastructure/persistence/sqlite_transfer_profile_repository.hpp"
#include "infrastructure/web/dashboard_controller.hpp"
#include "infrastructure/web/directory_browser_controller.hpp"
#include "infrastructure/web/file_tools_controller.hpp"
#include "infrastructure/web/file_manager_controller.hpp"
#include "infrastructure/web/event_stream_controller.hpp"
#include "infrastructure/web/event_websocket_controller.hpp"
#include "infrastructure/web/security_gate.hpp"
#include "infrastructure/web/admin_controller.hpp"
#include "infrastructure/web/admin_html_controller.hpp"
#include "infrastructure/web/admin_diagnostics_controller.hpp"
#include "infrastructure/web/maintenance_controller.hpp"
#include "infrastructure/web/backup_controller.hpp"
#include "infrastructure/web/server_monitor_controller.hpp"
#include "infrastructure/web/health_controller.hpp"
#include "infrastructure/web/history_controller.hpp"
#include "infrastructure/web/message_controller.hpp"
#include "infrastructure/persistence/sqlite_message_repository.hpp"
#include "infrastructure/web/login_controller.hpp"
#include "infrastructure/web/simple_prototype.hpp"
#include "infrastructure/web/ui_prototype.hpp"
#include "infrastructure/web/static_asset_controller.hpp"
#include "infrastructure/web/transfer_detail_controller.hpp"
#include "infrastructure/web/transfer_rss_controller.hpp"
#include "infrastructure/web/transfer_controller.hpp"
#include "infrastructure/web/make_torrent_controller.hpp"

#include <drogon/drogon.h>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <tuple>
#include <thread>
#include <chrono>
#include <atomic>

int main(int argc, char* argv[])
{
    std::cout << std::unitbuf;  // Show messages at once, also in the log of a container

    // Offline migration mode. Never start Drogon or execute dump SQL.
    // Usage: fetchstation --migrate-dump legacy.sql --database target.db
    // Back up the target SQLite database before importing.
    std::string migration_dump;
    std::string migration_database;
    bool migration_requested = false;

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg(argv[i]);
        if (arg == "--migrate-dump")
        {
            migration_requested = true;
            if (i + 1 >= argc)
            {
                std::cerr << "Missing value for --migrate-dump\n";
                return 2;
            }
            migration_dump = argv[++i];
        }
        else if (arg.rfind("--migrate-dump=", 0) == 0)
        {
            migration_requested = true;
            migration_dump = arg.substr(15);
        }
        else if (arg == "--database")
        {
            if (i + 1 >= argc)
            {
                std::cerr << "Missing value for --database\n";
                return 2;
            }
            migration_database = argv[++i];
        }
        else if (arg.rfind("--database=", 0) == 0)
        {
            migration_database = arg.substr(11);
        }
    }

    if (migration_requested)
    {
        if (migration_dump.empty() || migration_database.empty())
        {
            std::cerr << "Usage: fetchstation --migrate-dump legacy.sql "
                         "--database target.db\n";
            return 2;
        }

        try
        {
            tf::infrastructure::persistence::SqliteDatabase database(migration_database);
            tf::infrastructure::persistence::SchemaManager::initialize(database);
            tf::application::MigrationTool migration(database);
            const auto result = migration.run_all(migration_dump);
            std::cout << "Migration completed:"
                      << " users=" << result.users
                      << " transfers=" << result.transfers
                      << " cookies=" << result.cookies
                      << " messages=" << result.messages
                      << " rss_feeds=" << result.rss_feeds
                      << " profiles=" << result.profiles
                      << " settings=" << result.settings
                      << " snapshots=" << result.snapshots << '\n';
            if (result.unowned_transfers > 0)
                std::cout << result.unowned_transfers << " transfers had no recorded owner and were given to an administrator.\n";
            if (result.incomplete_transfers > 0)
                std::cout << result.incomplete_transfers << " transfers were imported without their link, which the dump does not contain. "
                             "They are marked as failed and need to be added again.\n";
            return 0;
        }
        catch (const std::exception& error)
        {
            std::cerr << "Migration failed: " << error.what() << '\n';
            return 1;
        }
    }

    // Load configuration
    const char* environment_config = std::getenv("FS_CONFIG_PATH");
    std::string config_path = environment_config && *environment_config ? environment_config : "config.toml";
    for (int i = 1; i < argc; ++i)
    {
        std::string arg(argv[i]);
        if (arg == "--config" && i + 1 < argc)
        {
            config_path = argv[++i];
        }
        else if (arg.rfind("--config=", 0) == 0)
        {
            config_path = arg.substr(9);
        }
    }

    tf::infrastructure::AppConfig config;
    try
    {
        config = tf::infrastructure::AppConfig::load(config_path);
        tf::infrastructure::web::WebFiles::set_root(config.web_root);
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }

    std::cout << "FetchStation\n";
    std::cout << "Config: " << config_path << "\n";

    // Only back up the database, also while a server is using it, and leave it as it is.
    if (std::find(argv + 1, argv + argc, std::string("--backup")) != argv + argc)
    {
        if (!std::filesystem::exists(config.database_path))
        {
            std::cout << "No database yet, nothing to back up\n";
            return 0;
        }
        try
        {
            tf::infrastructure::persistence::SqliteDatabase database(config.database_path);
            tf::infrastructure::persistence::SqliteBackup backup(database, config.backup_dir);
            std::cout << "Backup: " << backup.create() << '\n';
            return 0;
        }
        catch (const std::exception& error)
        {
            std::cerr << "Backup failed: " << error.what() << '\n';
            return 1;
        }
    }

    tf::application::TransferLogger transfer_logger(config.log_directory);

    // Initialize database
    tf::infrastructure::persistence::SqliteDatabase database(config.database_path);
    tf::infrastructure::persistence::SchemaManager::initialize(database);
    tf::infrastructure::persistence::SqliteLinkRepository link_repo(database);
    tf::infrastructure::persistence::SqliteMaintenance maintenance(database);

    std::cout << "SQLite persistence initialized (" << config.database_path << ")\n";

    tf::infrastructure::persistence::SqliteAdminSettingsRepository admin_settings_repo(database);
    tf::application::AdminSettings admin_settings(admin_settings_repo, config);
    const auto server_settings = admin_settings.get("server");
    config.download_root = server_settings["download_root"].asString();

    // Infrastructure implementations
    tf::infrastructure::persistence::SqliteActivityLogger activity_logger(database);
    tf::infrastructure::persistence::SqliteTransferRepository transfer_repo(database);
    tf::infrastructure::persistence::SqliteStatsRepository stats_repo(database);
    tf::infrastructure::persistence::SqliteUserRepository user_repo(database);
    tf::infrastructure::persistence::SqliteUserSettingsRepository settings_repo(database);
    tf::infrastructure::persistence::SqliteTransferProfileRepository profile_repo(database);
    tf::infrastructure::persistence::SqliteUserCookieRepository cookie_repo(database);
    tf::infrastructure::persistence::SqliteSessionRepository session_repo(database);
    tf::infrastructure::persistence::SqliteRememberTokenRepository remember_token_repo(database);
    tf::infrastructure::persistence::SqliteMessageRepository message_repo(database);
    tf::infrastructure::security::Argon2IdPasswordHasher hasher(config.argon2_iterations, config.argon2_memory_kb);

    // An administrator with the initial password must choose another one after
    // signing in: at the first start, and after an update from an older version.
    {
        constexpr const char* initial_password = "admin";
        auto users = user_repo.list_all();
        if (std::none_of(users.begin(), users.end(), [](const auto& user) {
                return user.role == tf::domain::UserRole::Admin || user.username == "admin"; }))
        {
            tf::domain::User admin_user;
            admin_user.id = "admin-00000000-0000-0000-0000-000000000001";
            admin_user.username = "admin";
            admin_user.password_hash = hasher.hash(initial_password);
            admin_user.role = tf::domain::UserRole::Admin;
            users.push_back(admin_user);
        }
        for (auto& user : users)
        {
            if (user.role != tf::domain::UserRole::Admin) continue;
            if (!user.must_change_password && hasher.verify(initial_password, user.password_hash))
            {
                user.must_change_password = true;
                user_repo.save(user);
            }
            if (user.must_change_password)
                std::cout << "Password needed: sign in as " << user.username << " with the password "
                          << initial_password << " and choose a new one\n";
        }
    }

    // Application implementations
    tf::application::InMemoryQueueManager queue;
    tf::infrastructure::events::InMemoryEventBus event_bus;
    tf::application::DefaultTransferManager transfer_manager(transfer_repo, queue, event_bus);
    tf::application::DefaultAuthenticationService auth_service(user_repo, session_repo, hasher, &remember_token_repo);

    // Engines, for the protocols enabled in the configuration
    const auto state_directory = config.state_dir.empty()
        ? std::filesystem::absolute(config.database_path).parent_path() / "resume"
        : std::filesystem::path(config.state_dir);
    tf::infrastructure::HttpClient::set_known_hosts(
        std::filesystem::absolute(config.database_path).parent_path() / "known_hosts");
    tf::infrastructure::HttpClient::set_local_access([&user_repo](const std::string& user_id) {
        const auto user = user_repo.find_by_id(user_id);
        return user && user->role == tf::domain::UserRole::Admin;
    });
    std::unique_ptr<tf::infrastructure::engines::LibTorrentEngine> bt_engine;
    std::unique_ptr<tf::infrastructure::engines::LibcurlFetcherEngine> fetcher_engine;
    std::unique_ptr<tf::infrastructure::engines::YoutubeEngine> youtube_engine;
    std::unique_ptr<tf::infrastructure::engines::Ed2kEngine> ed2k_engine;
    const auto torrent_network = [&] {
        const auto network = admin_settings.get("network");
        tf::infrastructure::engines::TorrentNetwork result;
        result.network_interface = network["torrent_interface"].asString();
        std::tie(result.proxy_host, result.proxy_port) =
            tf::application::AdminSettings::parse_address(network["torrent_proxy"].asString());
        result.proxy_user = network["torrent_proxy_user"].asString();
        result.proxy_password = network["torrent_proxy_password"].asString();
        return result;
    };
    if (config.bittorrent_enabled)
        bt_engine = std::make_unique<tf::infrastructure::engines::LibTorrentEngine>(event_bus, state_directory, torrent_network());
    if (config.http_enabled)
        fetcher_engine = std::make_unique<tf::infrastructure::engines::LibcurlFetcherEngine>(event_bus, &cookie_repo);
    if (config.youtube_enabled)
        youtube_engine = std::make_unique<tf::infrastructure::engines::YoutubeEngine>(event_bus);
    const auto ed2k_settings = [&] {
        const auto values = admin_settings.get("ed2k");
        return tf::infrastructure::engines::Ed2kSettings{values["ed2k_kad"].asBool(), values["ed2k_nodes_url"].asString(),
            {values["ed2k_share"].asBool(), values["ed2k_upload_slots"].asInt(), values["ed2k_upload_rate"].asInt()}};
    };
    if (config.ed2k_enabled)
        ed2k_engine = std::make_unique<tf::infrastructure::engines::Ed2kEngine>(event_bus,
            tf::infrastructure::engines::Ed2kOptions{static_cast<std::uint16_t>(config.ed2k_port), config.ed2k_servers, state_directory},
            ed2k_settings());
    tf::infrastructure::engines::UsenetEngine usenet_engine(event_bus);
    const tf::infrastructure::web::ProtocolList protocols{
        {"BitTorrent", config.bittorrent_enabled}, {"HTTP/HTTPS", config.http_enabled},
        {"FTP/SFTP/SCP", config.http_enabled}, {"YouTube", config.youtube_enabled}, {"eD2k", config.ed2k_enabled}, {"Usenet", true}};

    // Set global auth service for fallback authentication in controllers
    tf::infrastructure::web::SharedControllerBase::set_auth_service(&auth_service);

    // Transfer scheduler: wires queue → engines
    tf::application::TransferScheduler scheduler(
        queue, transfer_manager, event_bus,
        bt_engine.get(), fetcher_engine.get(), youtube_engine.get(), ed2k_engine.get(), &usenet_engine);

    scheduler.configure_logger(transfer_logger);

    tf::infrastructure::persistence::SqliteTransferSettingsRepository transfer_settings_repo(database);
    scheduler.configure_settings(transfer_settings_repo);

    // Storage of each user
    tf::infrastructure::persistence::SqliteStorageLedger storage_ledger(database, std::chrono::seconds(10));
    const auto record_storage = [&](const tf::domain::Transfer& transfer, const std::string& path) {
        try { storage_ledger.record(transfer.owner_user_id, path, transfer.total_bytes); }
        catch (const std::exception& error) { std::cerr << "Storage: " << error.what() << '\n'; }
    };
    // Includes what was downloaded before there was a record.
    for (const auto& transfer : transfer_repo.list())
        if (transfer.status == tf::domain::TransferStatus::Completed) record_storage(transfer, scheduler.stored_path(transfer));
    scheduler.configure_storage(
        [&](const std::string& user_id) {
            const auto user = user_repo.find_by_id(user_id);
            return user ? std::int64_t{user->storage_limit_gb} * 1024 * 1024 * 1024 : 0;
        },
        [&](const std::string& user_id) { return storage_ledger.stored(user_id); });
    scheduler.configure_moves([&](const std::string& source, const std::string& target) {
        try { storage_ledger.moved(source, target); }
        catch (const std::exception& error) { std::cerr << "Storage: " << error.what() << '\n'; }
    });
    const auto storage_used = [&](const std::string& user_id) { return scheduler.storage_used(user_id); };

    // Notifications
    tf::infrastructure::Notifier notifier;
    std::atomic<bool> notify_completed{true}, notify_failed{true}, notify_waiting{true};
    scheduler.configure_notices([&](tf::application::TransferNotice notice, const tf::domain::Transfer& transfer, const std::string& path) {
        using tf::application::TransferNotice;
        const auto name = path.empty() ? tf::infrastructure::web::SharedControllerBase::display_name(transfer.source)
                                       : std::filesystem::path(path).filename().string();
        if (notice == TransferNotice::Completed)
        {
            record_storage(transfer, path);
            if (notify_completed) notifier.send({"completed", "Download finished", name});
        }
        else if (notice == TransferNotice::Failed)
        {
            if (notify_failed) notifier.send({"failed", "Download failed", name + "\n" + transfer.error_message});
        }
        else if (notify_waiting) notifier.send({"waiting", "Downloads are waiting", name + "\n" + transfer.error_message});
    });

    // Transfer service with scheduler integration
    tf::application::DefaultTransferService transfer_service(
        transfer_manager, transfer_repo, &scheduler, config.download_root);

    // Files and feed items that arrive on their own belong to the first administrator.
    const auto ingest = [&](const std::string& source) {
        if (maintenance.locked()) return false;
        for (const auto& user : user_repo.list_all())
            if (user.role == tf::domain::UserRole::Admin) return transfer_service.create(user.id, source, "").has_value();
        return false;
    };
    tf::infrastructure::persistence::SqliteRssRepository rss_repo(database);
    tf::infrastructure::RssDownloader rss_dl(rss_repo, ingest);
    for (const auto& url : config.rss_feed_urls) rss_dl.register_feed(url);
    tf::infrastructure::WatchDirectoryManager watch_mgr(ingest, config.upload_dir,
        [&](const std::vector<std::string>& directories) {
            Json::Value changes;
            changes["watch_dir_paths"] = Json::arrayValue;
            for (const auto& directory : directories) changes["watch_dir_paths"].append(directory);
            admin_settings.update("directory", changes);
        });

    // Settings take effect at once, except those the settings page marks as
    // needing a restart.
    std::atomic<int> poll_interval_ms{config.poll_interval_ms};
    const auto apply_settings = [&] {
        const auto server = admin_settings.get("server");
        const auto transfer = admin_settings.get("transfer");
        const auto control = admin_settings.get("control");
        const auto directory = admin_settings.get("directory");
        const auto stats = admin_settings.get("stats");

        poll_interval_ms = std::clamp(server["poll_interval_ms"].asInt(), 100, 60000);

        tf::application::TransferPolicy policy;
        policy.queue_enabled = control["queue_enabled"].asBool();
        policy.max_concurrent = server["max_concurrent_transfers"].asInt();
        policy.completion_action = control["completion_action"].asString();
        policy.min_free_bytes = std::int64_t{server["min_free_space_gb"].asInt()} * 1024 * 1024 * 1024;
        policy.default_limits.max_upload_rate = transfer["default_max_upload_rate"].asInt();
        policy.default_limits.max_download_rate = transfer["default_max_download_rate"].asInt();
        policy.default_limits.max_connections = transfer["default_max_connections"].asInt();
        policy.default_limits.seed_on_complete = control["seed_on_complete"].asBool();
        policy.default_limits.seed_ratio_limit = control["seed_ratio_limit"].asDouble();
        const auto schedule = admin_settings.get("schedule");
        policy.schedule.enabled = schedule["schedule_enabled"].asBool();
        policy.schedule.from = tf::application::SpeedSchedule::parse_time(schedule["schedule_from"].asString()).value_or(0);
        policy.schedule.to = tf::application::SpeedSchedule::parse_time(schedule["schedule_to"].asString()).value_or(0);
        for (const auto& day : schedule["schedule_days"])
            for (std::size_t i = 0; i < policy.schedule.days.size(); ++i)
                if (day.asString() == tf::application::SpeedSchedule::kDays[i]) policy.schedule.days[i] = true;
        policy.schedule.max_download_rate = schedule["schedule_download_rate"].asInt();
        policy.schedule.max_upload_rate = schedule["schedule_upload_rate"].asInt();
        scheduler.configure_policy(policy);

        const auto notify = admin_settings.get("notify");
        notify_completed = notify["notify_completed"].asBool();
        notify_failed = notify["notify_failed"].asBool();
        notify_waiting = notify["notify_waiting"].asBool();
        notifier.configure({
            .telegram_token = notify["telegram_token"].asString(), .telegram_chat = notify["telegram_chat"].asString(),
            .ntfy_url = notify["ntfy_url"].asString(), .ntfy_token = notify["ntfy_token"].asString(),
            .webhook_url = notify["webhook_url"].asString(), .discord_url = notify["discord_url"].asString(),
            .whatsapp_token = notify["whatsapp_token"].asString(), .whatsapp_phone_id = notify["whatsapp_phone_id"].asString(),
            .whatsapp_to = notify["whatsapp_to"].asString(), .whatsapp_template = notify["whatsapp_template"].asString(),
            .whatsapp_language = notify["whatsapp_language"].asString(),
            .smtp_url = notify["smtp_url"].asString(), .smtp_user = notify["smtp_user"].asString(),
            .smtp_password = notify["smtp_password"].asString(),
            .email_from = notify["email_from"].asString(), .email_to = notify["email_to"].asString()});

        const auto rss = admin_settings.get("rss");
        const auto lines = [&](const char* key) {
            std::vector<std::string> result;
            for (const auto& line : rss[key]) result.push_back(line.asString());
            return result;
        };
        rss_dl.set_filter({lines("rss_include"), lines("rss_exclude")});
        if (bt_engine) bt_engine->configure_network(torrent_network());
        if (ed2k_engine) ed2k_engine->configure(ed2k_settings());
        const auto usenet = admin_settings.get("usenet");
        usenet_engine.configure({{usenet["usenet_host"].asString(), usenet["usenet_port"].asInt(), usenet["usenet_tls"].asBool(),
                                  usenet["usenet_user"].asString(), usenet["usenet_password"].asString(), usenet["usenet_connections"].asInt()},
                                 usenet["usenet_unpack"].asBool()});

        tf::application::DefaultTransferService::Defaults defaults;
        defaults.auto_start = transfer["auto_start_on_add"].asBool();
        defaults.destination = transfer["default_destination"].asString();
        if (directory["enable_home_dirs"].asBool())
            defaults.home_directory = [&](const std::string& user_id) {
                const auto user = user_repo.find_by_id(user_id);
                return user ? user->username : std::string{};
            };
        transfer_service.configure(std::move(defaults));

        if (stats["stats_enabled"].asBool())
            scheduler.configure_stats(stats_repo, stats["stats_update_interval"].asInt(), stats["stats_retention_days"].asInt());
        else scheduler.disable_stats();
        scheduler.configure_activity(activity_logger,
            admin_settings.get("activity")["activity_retention_days"].asInt());

        std::vector<std::string> watched;
        for (const auto& path : directory["watch_dir_paths"]) watched.push_back(path.asString());
        watch_mgr.set_directories(watched);
        rss_dl.set_auto_download(transfer["rss_auto_download"].asBool());
        tf::infrastructure::web::TemplateEngine::set_site_name(admin_settings.get("webapp")["page_title"].asString());
    };
    apply_settings();
    admin_settings.on_change(apply_settings);

    // Application aggregator — groups all application-layer services
    tf::application::Application app(
        transfer_manager, queue, event_bus,
        transfer_repo, user_repo, settings_repo,
        auth_service, transfer_service);

    std::cout << "Application foundation initialized\n";
    std::cout << "Authentication service loaded\n";
    std::cout << "Protocols enabled:";
    for (const auto& [name, enabled] : protocols) if (enabled) std::cout << ' ' << name;
    std::cout << '\n';
    std::cout << "Transfer scheduler wired\n";

    // Configure Drogon app settings
    drogon::app().setClientMaxBodySize(50 * 1024 * 1024);  // 50 MB max upload
    drogon::app().setUploadPath(std::filesystem::absolute(server_settings["temp_dir"].asString()).string());

    // Require a session, admin role and CSRF token on every non-public route
    // The port that browsers use differs from the one here if Docker maps it to another.
    int public_https_port = config.https_port;
    if (const char* value = std::getenv("FS_HTTPS_PUBLIC_PORT"); value && std::atoi(value) > 0)
        public_https_port = std::atoi(value);
    tf::infrastructure::web::SecurityGate::install(
        auth_service, config.https_port > 0 && config.https_redirect ? public_https_port : 0);

    // Register API controllers
    auto auth_ctrl = std::make_shared<tf::infrastructure::web::AuthController>(auth_service, &activity_logger);
    tf::infrastructure::persistence::SqliteFileChecksumRepository checksum_cache(database);
    tf::application::FileChecksumService checksum_service(checksum_cache);
    auto transfer_ctrl = std::make_shared<tf::infrastructure::web::TransferController>(
        transfer_service, config.upload_dir, &scheduler, &activity_logger, &transfer_logger, &maintenance, &checksum_service);
    transfer_ctrl->configure(config.download_root, &profile_repo);
    event_bus.subscribe([transfer_ctrl](const tf::domain::TransferEvent& event) {
        transfer_ctrl->record_transfer_event(event);
    });

    drogon::app().registerController(auth_ctrl);
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::RssReaderController>(rss_repo, rss_dl, transfer_service, user_repo));
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::ActivityController>(activity_logger, user_repo, &transfer_repo));
    auto profile_ctrl = std::make_shared<tf::infrastructure::web::ProfileController>(user_repo, transfer_repo, hasher, &profile_repo, &cookie_repo, &settings_repo, &admin_settings);
    profile_ctrl->configure_storage(storage_used);
    drogon::app().registerController(profile_ctrl);
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::TransferProfileController>(profile_repo, user_repo));
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::UserCookieController>(cookie_repo, user_repo));
    drogon::app().registerController(transfer_ctrl);
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::MakeTorrentController>(
        transfer_service, config.download_root, config.upload_dir));
    drogon::app().registerController(
        std::make_shared<tf::infrastructure::web::SearchController>(
            tf::infrastructure::engines::default_torrent_search_engines(
                [&admin_settings] { return admin_settings.get("search")["torrentclaw_key"].asString(); }),
            transfer_service, user_repo, &admin_settings));
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::MessageController>(message_repo, user_repo));

    // Register UI controllers
    auto dashboard_ctrl = std::make_shared<tf::infrastructure::web::DashboardController>(transfer_service, user_repo, &scheduler, &link_repo, config.download_root);
    auto transfer_detail_ctrl = std::make_shared<tf::infrastructure::web::TransferDetailController>(transfer_service, user_repo, &scheduler, config.download_root);
    auto event_stream_ctrl = std::make_shared<tf::infrastructure::web::EventStreamController>(event_bus, transfer_repo);

    drogon::app().registerController(std::make_shared<tf::infrastructure::web::HistoryController>(transfer_repo, user_repo, &scheduler));
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::StatsController>(stats_repo, user_repo, transfer_repo));
    drogon::app().registerController(dashboard_ctrl);
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::DirectoryBrowserController>(config.download_root, user_repo, &scheduler));
    tf::application::FileCopier file_copier(config.download_root, [&](const std::filesystem::path& path) { return scheduler.incomplete(path); });
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::FileToolsController>(
        config.download_root, transfer_repo, user_repo, &scheduler, &file_copier));
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::FileManagerController>(config.download_root, transfer_repo, user_repo, &scheduler));
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::TransferRssController>(transfer_service, &scheduler));
    drogon::app().registerController(transfer_detail_ctrl);
    drogon::app().registerController(event_stream_ctrl);
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::EventWebSocketController>(event_bus, session_repo, transfer_repo, scheduler));

    // Register simple UI prototype controller
    auto simple_proto_ctrl = std::make_shared<tf::infrastructure::web::SimplePrototypeController>();
    drogon::app().registerController(simple_proto_ctrl);

    // Register UI prototype controller
    auto ui_proto_ctrl = std::make_shared<tf::infrastructure::web::UiPrototypeController>(transfer_service);
    drogon::app().registerController(ui_proto_ctrl);

    // Register login controller
    auto login_ctrl = std::make_shared<tf::infrastructure::web::LoginController>();
    drogon::app().registerController(login_ctrl);

    // Register health controller
    auto health_ctrl = std::make_shared<tf::infrastructure::web::HealthController>();
    drogon::app().registerController(health_ctrl);

    // Register admin controller (with RSS + watch dir integration)
    auto admin_ctrl = std::make_shared<tf::infrastructure::web::AdminController>(
        user_repo, settings_repo, hasher, &rss_dl, &watch_mgr, &activity_logger, protocols);
    drogon::app().registerController(admin_ctrl);
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::AdminSettingsController>(admin_settings, &activity_logger, &notifier));
    drogon::app().registerController(
        std::make_shared<tf::infrastructure::web::AdminLinksController>(link_repo));
    drogon::app().registerController(
        std::make_shared<tf::infrastructure::web::AdminVersionController>());

    auto admin_html_ctrl = std::make_shared<tf::infrastructure::web::AdminHtmlController>(
        user_repo, &rss_dl, &watch_mgr, protocols);
    admin_html_ctrl->configure_storage(storage_used);
    drogon::app().registerController(admin_html_ctrl);
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::MaintenanceController>(
        maintenance, config.upload_dir));
    tf::infrastructure::persistence::SqliteBackup backup_service(database, config.backup_dir);
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::BackupController>(backup_service));
    const auto diagnostics_ctrl = std::make_shared<tf::infrastructure::web::AdminDiagnosticsController>(
        config.log_directory, config.download_root, server_settings["temp_dir"].asString(), &admin_settings);
    diagnostics_ctrl->configure_ports([&] {
        std::vector<tf::infrastructure::IncomingPort> ports;
        const auto network = torrent_network();
        if (bt_engine) ports.push_back({"BitTorrent", 6881, bt_engine->listen_port() == 6881, network.network_interface, !network.proxy_host.empty()});
        if (ed2k_engine)
        {
            const auto port = static_cast<std::uint16_t>(config.ed2k_port);
            ports.push_back({"eD2k", port, ed2k_engine->open_port() == port, "", false});
        }
        return ports;
    });
    drogon::app().registerController(diagnostics_ctrl);
    drogon::app().registerController(std::make_shared<tf::infrastructure::web::ServerMonitorController>(
        transfer_repo, user_repo, scheduler, config.download_root,
        admin_settings.get("server")["monitor_update_interval"].asInt()));

    // Register static asset controller
    auto static_asset_ctrl = std::make_shared<tf::infrastructure::web::StaticAssetController>();
    drogon::app().registerController(static_asset_ctrl);

    std::cout << "UI controllers registered\n";

    // Configure web host from config
    drogon::app().addListener(config.host, config.port);
    if (config.https_port > 0)
    {
        try
        {
            using tf::infrastructure::security::TlsFiles;
            if (config.tls_certificate.empty() != config.tls_key.empty())
                throw std::runtime_error("Set both tls_certificate and tls_key, or neither");
            const bool own = config.tls_certificate.empty();
            const auto files = own
                ? TlsFiles::self_signed(std::filesystem::absolute(config.database_path).parent_path() / "tls")
                : TlsFiles{config.tls_certificate, config.tls_key};
            files.check();
            if (!files.valid_for(std::chrono::seconds(0)))
                std::cerr << "The HTTPS certificate has expired: " << files.certificate.string() << '\n';
            drogon::app().addListener(config.host, config.https_port, true, files.certificate.string(), files.key.string());
            std::cout << "HTTPS on port " << config.https_port << (own ? " with the server's own certificate" : "") << '\n';
        }
        catch (const std::exception& error)
        {
            std::cerr << "HTTPS: " << error.what() << '\n';
            return 1;
        }
    }

    bool no_run = false;
    for (int i = 1; i < argc; ++i)
    {
        if (std::string(argv[i]) == "--no-run")
        {
            no_run = true;
            break;
        }
    }

    std::cout << "Web host configured (" << config.host << ":" << config.port << ")\n";
    if (no_run) return 0;

    transfer_service.restore();

    std::atomic<bool> running{true};
    const auto sleep_while_running = [&running](std::chrono::milliseconds duration) {
        const auto until = std::chrono::steady_clock::now() + duration;
        while (running && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::min<std::chrono::milliseconds>(std::chrono::milliseconds(100), duration));
    };
    // A failed round, for instance when the disk is full, must not end the server.
    const auto guarded = [](const char* task, const auto& work) {
        try { work(); }
        catch (const std::exception& error) { std::cerr << task << ": " << error.what() << '\n'; }
    };

    std::thread poll_thread([&] {
        while (running)
        {
            guarded("Transfers", [&] { scheduler.poll(); });
            sleep_while_running(std::chrono::milliseconds(poll_interval_ms.load()));
        }
    });
    std::thread watch_thread([&] {
        while (running)
        {
            guarded("Watch directories", [&] { watch_mgr.scan_new_files(); });
            sleep_while_running(std::chrono::seconds(10));
        }
    });
    std::thread rss_thread([&] {
        while (running)
        {
            guarded("RSS", [&] { rss_dl.scan_new_entries(); });
            sleep_while_running(std::chrono::minutes(30));
        }
    });

    std::thread backup_thread([&] {
        while (running)
        {
            auto pause = std::chrono::minutes(1);
            try
            {
                const auto backup = admin_settings.get("backup");
                if (backup["backup_enabled"].asBool())
                    backup_service.create_if_due(std::chrono::hours(backup["backup_interval_hours"].asInt()),
                                                 static_cast<std::size_t>(backup["backup_keep"].asInt()));
            }
            catch (const std::exception& error)
            {
                std::cerr << "Automatic backup: " << error.what() << '\n';
                notifier.send({"failed", "Automatic backup failed", error.what()});
                pause = std::chrono::minutes(60);
            }
            sleep_while_running(pause);
        }
    });

    drogon::app().run();

    running = false;
    rss_dl.stop();
    for (auto* thread : {&poll_thread, &watch_thread, &rss_thread, &backup_thread}) thread->join();
    return 0;
}
