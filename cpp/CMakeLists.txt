cmake_minimum_required(VERSION 3.28)
# The only place that sets the version; the pages and the user agent use it.
project(FetchStation VERSION 2.15.0 LANGUAGES CXX)
add_compile_definitions(FS_VERSION="${PROJECT_VERSION}")

set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(fetchstation
    src/main.cpp
)
target_compile_features(fetchstation PRIVATE cxx_std_20)

target_include_directories(fetchstation PRIVATE src)

find_package(Drogon CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(CURL CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
find_package(LibtorrentRasterbar CONFIG REQUIRED)

# Argon2 — find via pkg-config or manual path (vcpkg static lib)
find_library(ARGON2_LIBRARY argon2 REQUIRED)
find_path(ARGON2_INCLUDE_DIR argon2.h REQUIRED)

target_link_libraries(fetchstation PRIVATE
    Drogon::Drogon
    unofficial::sqlite3::sqlite3
    CURL::libcurl
    OpenSSL::Crypto
    ZLIB::ZLIB
    LibtorrentRasterbar::torrent-rasterbar
    ${ARGON2_LIBRARY}
)
target_include_directories(fetchstation PRIVATE ${ARGON2_INCLUDE_DIR})

include(CTest)
if(BUILD_TESTING)
    find_package(GTest CONFIG REQUIRED)

    add_executable(tf_stats_history_tests tests/stats_history_test.cpp)
    target_compile_features(tf_stats_history_tests PRIVATE cxx_std_20)
    target_include_directories(tf_stats_history_tests PRIVATE src)
    target_link_libraries(tf_stats_history_tests PRIVATE
        GTest::gtest_main
        Drogon::Drogon
        unofficial::sqlite3::sqlite3
    )
    add_test(NAME StatsHistory.Tests COMMAND tf_stats_history_tests)

    add_executable(tf_engine_tests tests/engine_test.cpp)
    target_compile_features(tf_engine_tests PRIVATE cxx_std_20)
    target_include_directories(tf_engine_tests PRIVATE src)
    target_link_libraries(tf_engine_tests PRIVATE
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
    )

    add_executable(tf_bittorrent_engine_tests tests/bittorrent_engine_test.cpp)
    target_compile_features(tf_bittorrent_engine_tests PRIVATE cxx_std_20)
    target_include_directories(tf_bittorrent_engine_tests PRIVATE src)
    target_link_libraries(tf_bittorrent_engine_tests PRIVATE
        CURL::libcurl
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
        LibtorrentRasterbar::torrent-rasterbar
    )

    add_executable(tf_fetcher_engine_tests tests/fetcher_engine_test.cpp)
    target_compile_features(tf_fetcher_engine_tests PRIVATE cxx_std_20)
    target_include_directories(tf_fetcher_engine_tests PRIVATE src)
    target_compile_definitions(tf_fetcher_engine_tests PRIVATE FS_SSH_SERVER="${CMAKE_CURRENT_SOURCE_DIR}/tests/ssh_server.py")
    target_link_libraries(tf_fetcher_engine_tests PRIVATE
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
        CURL::libcurl
    )

    add_executable(tf_youtube_engine_tests tests/youtube_engine_test.cpp)
    target_compile_features(tf_youtube_engine_tests PRIVATE cxx_std_20)
    target_include_directories(tf_youtube_engine_tests PRIVATE src)
    target_link_libraries(tf_youtube_engine_tests PRIVATE
        Drogon::Drogon
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
        CURL::libcurl
    )

    add_executable(tf_ed2k_engine_tests tests/ed2k_engine_test.cpp)
    target_compile_features(tf_ed2k_engine_tests PRIVATE cxx_std_20)
    target_include_directories(tf_ed2k_engine_tests PRIVATE src)
    target_link_libraries(tf_ed2k_engine_tests PRIVATE
        ZLIB::ZLIB
        CURL::libcurl
        Threads::Threads
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
    )

    add_executable(tf_usenet_engine_tests tests/usenet_engine_test.cpp)
    target_compile_features(tf_usenet_engine_tests PRIVATE cxx_std_20)
    target_include_directories(tf_usenet_engine_tests PRIVATE src)
    target_link_libraries(tf_usenet_engine_tests PRIVATE
        CURL::libcurl
        ZLIB::ZLIB
        Drogon::Drogon
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
    )

    add_executable(tf_ingest_tests tests/ingest_test.cpp)
    target_compile_features(tf_ingest_tests PRIVATE cxx_std_20)
    target_include_directories(tf_ingest_tests PRIVATE src)
    target_link_libraries(tf_ingest_tests PRIVATE
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
        CURL::libcurl
    )

    add_executable(tf_web_page_tests tests/web_page_test.cpp)
    target_compile_features(tf_web_page_tests PRIVATE cxx_std_20)
    target_include_directories(tf_web_page_tests PRIVATE src)
    target_link_libraries(tf_web_page_tests PRIVATE
        GTest::gtest_main
        LibtorrentRasterbar::torrent-rasterbar
        Drogon::Drogon
        unofficial::sqlite3::sqlite3
    )

    add_executable(tf_auth_integration_tests tests/auth_integration_test.cpp)
    target_compile_features(tf_auth_integration_tests PRIVATE cxx_std_20)
    target_include_directories(tf_auth_integration_tests PRIVATE src ${ARGON2_INCLUDE_DIR})
    target_link_libraries(tf_auth_integration_tests PRIVATE
        OpenSSL::Crypto
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
        ${ARGON2_LIBRARY}
    )

    add_executable(tf_backup_tests tests/backup_test.cpp)
    target_compile_features(tf_backup_tests PRIVATE cxx_std_20)
    target_include_directories(tf_backup_tests PRIVATE src)
    target_link_libraries(tf_backup_tests PRIVATE GTest::gtest_main unofficial::sqlite3::sqlite3)
    add_executable(tf_maintenance_tests tests/maintenance_test.cpp)
    target_compile_features(tf_maintenance_tests PRIVATE cxx_std_20)
    target_include_directories(tf_maintenance_tests PRIVATE src)
    target_link_libraries(tf_maintenance_tests PRIVATE GTest::gtest_main unofficial::sqlite3::sqlite3)

    add_executable(tf_smoke_tests tests/smoke_test.cpp)
    target_compile_features(tf_smoke_tests PRIVATE cxx_std_20)
    target_include_directories(tf_smoke_tests PRIVATE src)
    target_link_libraries(tf_smoke_tests PRIVATE
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
    )

    add_executable(tf_notifier_tests tests/notifier_test.cpp tests/port_check_test.cpp)
    target_compile_features(tf_notifier_tests PRIVATE cxx_std_20)
    target_include_directories(tf_notifier_tests PRIVATE src)
    target_link_libraries(tf_notifier_tests PRIVATE GTest::gtest_main Drogon::Drogon unofficial::sqlite3::sqlite3 CURL::libcurl)

    add_executable(tf_login_limiter_tests tests/login_limiter_test.cpp)
    target_compile_features(tf_login_limiter_tests PRIVATE cxx_std_20)
    target_include_directories(tf_login_limiter_tests PRIVATE src)
    target_link_libraries(tf_login_limiter_tests PRIVATE GTest::gtest_main)

    add_executable(tf_transfer_service_tests tests/transfer_service_test.cpp)
    target_compile_features(tf_transfer_service_tests PRIVATE cxx_std_20)
    target_include_directories(tf_transfer_service_tests PRIVATE src)
    target_link_libraries(tf_transfer_service_tests PRIVATE
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
    )

    add_executable(tf_link_repository_tests tests/link_repository_test.cpp)
    target_compile_features(tf_link_repository_tests PRIVATE cxx_std_20)
    target_include_directories(tf_link_repository_tests PRIVATE src)
    target_link_libraries(tf_link_repository_tests PRIVATE
        GTest::gtest_main
        Drogon::Drogon
        unofficial::sqlite3::sqlite3
    )
    add_test(NAME LinkRepository.Tests COMMAND tf_link_repository_tests)

    add_executable(tf_admin_settings_tests tests/admin_settings_test.cpp)
    target_compile_features(tf_admin_settings_tests PRIVATE cxx_std_20)
    target_include_directories(tf_admin_settings_tests PRIVATE src)
    target_link_libraries(tf_admin_settings_tests PRIVATE
        GTest::gtest_main
        Drogon::Drogon
        unofficial::sqlite3::sqlite3
        CURL::libcurl
    )

    add_executable(tf_migration_tool_tests tests/migration_tool_test.cpp)
    target_compile_features(tf_migration_tool_tests PRIVATE cxx_std_20)
    target_include_directories(tf_migration_tool_tests PRIVATE src)
    target_link_libraries(tf_migration_tool_tests PRIVATE
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
    )
    add_test(NAME MigrationTool.Tests COMMAND tf_migration_tool_tests)

    add_executable(tf_user_cookie_repository_tests tests/user_cookie_repository_test.cpp)
    target_compile_features(tf_user_cookie_repository_tests PRIVATE cxx_std_20)
    target_include_directories(tf_user_cookie_repository_tests PRIVATE src)
    target_link_libraries(tf_user_cookie_repository_tests PRIVATE
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
    )

    add_executable(tf_message_repository_tests tests/message_repository_test.cpp)
    target_compile_features(tf_message_repository_tests PRIVATE cxx_std_20)
    target_include_directories(tf_message_repository_tests PRIVATE src)
    target_link_libraries(tf_message_repository_tests PRIVATE
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
    )

    add_executable(tf_user_settings_tests tests/user_settings_test.cpp)
    target_compile_features(tf_user_settings_tests PRIVATE cxx_std_20)
    target_include_directories(tf_user_settings_tests PRIVATE src)
    target_link_libraries(tf_user_settings_tests PRIVATE
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
    )

    add_executable(tf_auth_tests tests/auth_test.cpp)
    target_compile_features(tf_auth_tests PRIVATE cxx_std_20)
    target_include_directories(tf_auth_tests PRIVATE src ${ARGON2_INCLUDE_DIR})
    target_link_libraries(tf_auth_tests PRIVATE
        OpenSSL::Crypto
        GTest::gtest_main
        unofficial::sqlite3::sqlite3
        ${ARGON2_LIBRARY}
    )

    add_executable(tf_file_copier_tests tests/file_copier_test.cpp)
    target_compile_features(tf_file_copier_tests PRIVATE cxx_std_20)
    target_include_directories(tf_file_copier_tests PRIVATE src)
    target_link_libraries(tf_file_copier_tests PRIVATE GTest::gtest_main)

    add_executable(tf_transfer_scheduler_tests tests/transfer_scheduler_test.cpp)
    target_compile_features(tf_transfer_scheduler_tests PRIVATE cxx_std_20)
    target_include_directories(tf_transfer_scheduler_tests PRIVATE src)
    target_link_libraries(tf_transfer_scheduler_tests PRIVATE
        GTest::gtest_main
        Drogon::Drogon
        unofficial::sqlite3::sqlite3
    )

    add_executable(tf_web_integration_tests tests/web_integration_test.cpp)
    target_compile_features(tf_web_integration_tests PRIVATE cxx_std_20)
    target_include_directories(tf_web_integration_tests PRIVATE src ${ARGON2_INCLUDE_DIR})
    target_link_libraries(tf_web_integration_tests PRIVATE
        OpenSSL::Crypto
        GTest::gtest_main
        Drogon::Drogon
        unofficial::sqlite3::sqlite3
        CURL::libcurl
        LibtorrentRasterbar::torrent-rasterbar
        ${ARGON2_LIBRARY}
    )

    include(GoogleTest)
    gtest_discover_tests(tf_maintenance_tests)
    gtest_discover_tests(tf_backup_tests)
    gtest_discover_tests(tf_smoke_tests)
    gtest_discover_tests(tf_auth_tests)
    gtest_discover_tests(tf_login_limiter_tests)
    gtest_discover_tests(tf_notifier_tests)
    gtest_discover_tests(tf_transfer_service_tests)
    gtest_discover_tests(tf_admin_settings_tests)
    gtest_discover_tests(tf_user_settings_tests)
    gtest_discover_tests(tf_user_cookie_repository_tests)
    gtest_discover_tests(tf_message_repository_tests)
    gtest_discover_tests(tf_engine_tests)
    gtest_discover_tests(tf_bittorrent_engine_tests)
    gtest_discover_tests(tf_fetcher_engine_tests)
    gtest_discover_tests(tf_youtube_engine_tests)
    gtest_discover_tests(tf_ed2k_engine_tests)
    gtest_discover_tests(tf_usenet_engine_tests)
    gtest_discover_tests(tf_auth_integration_tests)
    gtest_discover_tests(tf_ingest_tests)
    gtest_discover_tests(tf_web_page_tests)
    gtest_discover_tests(tf_transfer_scheduler_tests)
    gtest_discover_tests(tf_file_copier_tests)
    gtest_discover_tests(tf_web_integration_tests)

    add_test(NAME fetchstation.startup COMMAND fetchstation --no-run)
    set_tests_properties(fetchstation.startup PROPERTIES
        PASS_REGULAR_EXPRESSION "FetchStation"
        TIMEOUT 5
    )
endif()
if(BUILD_TESTING)
    add_executable(tf_file_checksum_tests tests/file_checksum_test.cpp)
    target_compile_features(tf_file_checksum_tests PRIVATE cxx_std_20)
    target_include_directories(tf_file_checksum_tests PRIVATE src)
    target_link_libraries(tf_file_checksum_tests PRIVATE GTest::gtest_main unofficial::sqlite3::sqlite3 OpenSSL::Crypto)
    gtest_discover_tests(tf_file_checksum_tests)
endif()
