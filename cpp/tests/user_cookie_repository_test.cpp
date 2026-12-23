#include <gtest/gtest.h>
#include "infrastructure/persistence/schema_manager.hpp"
#include "infrastructure/persistence/sqlite_user_cookie_repository.hpp"

using tf::domain::UserCookie;
using tf::infrastructure::persistence::SchemaManager;
using tf::infrastructure::persistence::SqliteDatabase;
using tf::infrastructure::persistence::SqliteUserCookieRepository;

TEST(UserCookieRepositoryTest, CrudEnforcesUserOwnership)
{
    SqliteDatabase db(":memory:");
    SchemaManager::initialize(db);
    SqliteUserCookieRepository repo(db);
    UserCookie cookie{"cookie-1", "alice", "session", "secret", "example.com", 123};

    ASSERT_TRUE(repo.create(cookie));
    ASSERT_TRUE(repo.find_by_id(cookie.id).has_value());
    EXPECT_EQ(repo.find_by_id(cookie.id)->value, "secret");
    EXPECT_EQ(repo.find_by_id(cookie.id)->created_at, 123);
    EXPECT_EQ(repo.list_by_user("alice").size(), 1U);
    EXPECT_TRUE(repo.list_by_user("bob").empty());

    cookie.value = "updated";
    EXPECT_TRUE(repo.update(cookie));
    EXPECT_EQ(repo.find_by_id(cookie.id)->value, "updated");

    cookie.user_id = "bob";
    cookie.value = "stolen";
    EXPECT_FALSE(repo.update(cookie));
    EXPECT_FALSE(repo.remove(cookie.id, "bob"));
    EXPECT_EQ(repo.find_by_id(cookie.id)->value, "updated");

    EXPECT_TRUE(repo.remove(cookie.id, "alice"));
    EXPECT_FALSE(repo.find_by_id(cookie.id).has_value());
    EXPECT_FALSE(repo.remove(cookie.id, "alice"));
}

TEST(UserCookieRepositoryTest, DomainLookupMatchesExactAndSubdomainsOnly)
{
    SqliteDatabase db(":memory:");
    SchemaManager::initialize(db);
    SqliteUserCookieRepository repo(db);

    ASSERT_TRUE(repo.create(UserCookie{"1", "alice", "a", "one", "example.com", 1}));
    ASSERT_TRUE(repo.create(UserCookie{"2", "alice", "b", "two", ".example.com", 2}));
    ASSERT_TRUE(repo.create(UserCookie{"3", "alice", "c", "three", "other.com", 3}));
    ASSERT_TRUE(repo.create(UserCookie{"4", "bob", "d", "four", "example.com", 4}));

    EXPECT_EQ(repo.get_for_domain("alice", "example.com").size(), 2U);
    EXPECT_EQ(repo.get_for_domain("alice", "WWW.EXAMPLE.COM").size(), 2U);
    EXPECT_EQ(repo.get_for_domain("alice", "deep.www.example.com").size(), 2U);
    EXPECT_TRUE(repo.get_for_domain("alice", "notexample.com").empty());
    EXPECT_TRUE(repo.get_for_domain("alice", "example.com.evil.org").empty());
    EXPECT_TRUE(repo.get_for_domain("alice", "other.net").empty());
    EXPECT_EQ(repo.get_for_domain("alice", "other.com").size(), 1U);
    EXPECT_EQ(repo.get_for_domain("bob", "example.com").size(), 1U);
}
