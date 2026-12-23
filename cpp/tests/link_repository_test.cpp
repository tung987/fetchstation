#include <gtest/gtest.h>
#include "infrastructure/persistence/schema_manager.hpp"
#include "infrastructure/persistence/sqlite_link_repository.hpp"
#include "infrastructure/web/admin_links_controller.hpp"
#include "infrastructure/web/admin_version_controller.hpp"

using namespace tf::infrastructure;

TEST(LinkRepository, SeedsDefaultLink)
{
    persistence::SqliteDatabase database(":memory:");
    persistence::SchemaManager::initialize(database);
    persistence::SqliteLinkRepository links(database);

    const auto all = links.list();
    ASSERT_EQ(all.size(), 1u);
    EXPECT_EQ(all.front().id, "torrentflux-ng");
    EXPECT_EQ(all.front().name, "TorrentFlux-NG (original)");
    EXPECT_EQ(all.front().sort_order, 0);
}

TEST(LinkRepository, CreatesUpdatesOrdersAndDeletesLinks)
{
    persistence::SqliteDatabase database(":memory:");
    persistence::SchemaManager::initialize(database);
    persistence::SqliteLinkRepository links(database);

    EXPECT_TRUE(links.create({"first", "https://example.com/one", "First", 20}));
    EXPECT_TRUE(links.create({"second", "https://example.com/two", "Second", 10}));
    EXPECT_FALSE(links.create({"first", "https://example.com", "Duplicate", 0}));

    auto all = links.list();
    ASSERT_EQ(all.size(), 3u);
    EXPECT_EQ(all[1].id, "second");
    EXPECT_EQ(all[2].id, "first");

    EXPECT_TRUE(links.update({"first", "https://example.org", "Updated", 5}));
    all = links.list();
    ASSERT_EQ(all.size(), 3u);
    EXPECT_EQ(all[0].id, "torrentflux-ng");
    EXPECT_EQ(all[1].id, "first");
    EXPECT_EQ(all[1].url, "https://example.org");
    EXPECT_EQ(all[1].name, "Updated");

    EXPECT_FALSE(links.update({"missing", "https://example.org", "Missing", 0}));
    EXPECT_TRUE(links.remove("first"));
    EXPECT_FALSE(links.remove("first"));
    EXPECT_EQ(links.list().size(), 2u);
}

TEST(LinkRepository, InitializationDoesNotRestoreDeletedDefault)
{
    persistence::SqliteDatabase database(":memory:");
    persistence::SchemaManager::initialize(database);
    persistence::SqliteLinkRepository links(database);

    EXPECT_TRUE(links.remove("torrentflux-ng"));
    persistence::SchemaManager::initialize(database);
    EXPECT_TRUE(links.list().empty());
}

TEST(AdminLinksController, RejectsUnauthenticatedRequests)
{
    persistence::SqliteDatabase database(":memory:");
    persistence::SchemaManager::initialize(database);
    persistence::SqliteLinkRepository links(database);
    web::AdminLinksController controller(links);

    auto request = drogon::HttpRequest::newHttpRequest();
    bool called = false;
    controller.list(request, [&](const drogon::HttpResponsePtr& response) {
        EXPECT_EQ(response->statusCode(), drogon::k403Forbidden);
        called = true;
    });
    EXPECT_TRUE(called);
}


TEST(AdminLinksController, RejectsUnauthenticatedCrudRequests)
{
    persistence::SqliteDatabase database(":memory:");
    persistence::SchemaManager::initialize(database);
    persistence::SqliteLinkRepository links(database);
    web::AdminLinksController controller(links);

    auto request = drogon::HttpRequest::newHttpRequest();

    auto expect_forbidden = [](const drogon::HttpResponsePtr& response)
    {
        ASSERT_NE(response, nullptr);
        EXPECT_EQ(response->statusCode(), drogon::k403Forbidden);
    };

    controller.create(request, expect_forbidden);
    controller.update(request, expect_forbidden, "torrentflux-ng");
    controller.remove(request, expect_forbidden, "torrentflux-ng");

    // Rejected requests must not mutate persistent links.
    const auto remaining = links.list();
    ASSERT_EQ(remaining.size(), 1u);
    EXPECT_EQ(remaining.front().id, "torrentflux-ng");
}

TEST(AdminLinksTemplate, ContainsManagementAndVersionControls)
{
    const auto html = web::TemplateEngine::admin_settings_template();

    EXPECT_NE(html.find("admin-links-form"), std::string::npos);
    EXPECT_NE(html.find("admin-links-list"), std::string::npos);
    EXPECT_NE(html.find("/api/admin/links"), std::string::npos);
    EXPECT_NE(html.find("/api/admin/version"), std::string::npos);
    EXPECT_NE(html.find("admin-version"), std::string::npos);
}

TEST(AdminVersionController, RejectsUnauthenticatedRequests)
{
    web::AdminVersionController controller;
    auto request = drogon::HttpRequest::newHttpRequest();
    bool called = false;
    controller.version(request, [&](const drogon::HttpResponsePtr& response) {
        EXPECT_EQ(response->statusCode(), drogon::k403Forbidden);
        called = true;
    });
    EXPECT_TRUE(called);
}
