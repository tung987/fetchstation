#include <gtest/gtest.h>

#include <fstream>
#include <iterator>

#include "application/default_authentication_service.hpp"
#include "application/password_hasher.hpp"
#include "application/session_repository.hpp"
#include "application/user_repository.hpp"
#include "domain/session.hpp"
#include "domain/user.hpp"
#include "infrastructure/security/argon2id_password_hasher.hpp"
#include "infrastructure/security/tls_certificate.hpp"
#include "infrastructure/persistence/schema_manager.hpp"
#include "infrastructure/persistence/sqlite_database.hpp"
#include "infrastructure/persistence/sqlite_session_repository.hpp"
#include "infrastructure/persistence/sqlite_user_repository.hpp"

namespace
{

class TestUserRepository final : public tf::application::UserRepository
{
public:
    void save(const tf::domain::User& user) override
    {
        users.push_back(user);
    }

    bool create(const tf::domain::User& user) override
    {
        if (find_by_username(user.username)) return false;
        users.push_back(user);
        return true;
    }

    bool update(const std::string& id, const std::string& email, const std::string& role) override
    {
        for (auto& user : users)
        {
            if (user.id != id) continue;
            user.email = email;
            user.role = role == "Admin" ? tf::domain::UserRole::Admin : tf::domain::UserRole::User;
            return true;
        }
        return false;
    }

    bool delete_user(const std::string& id) override
    {
        auto it = std::find_if(users.begin(), users.end(),
                               [&](const auto& user) { return user.id == id; });
        if (it == users.end()) return false;
        users.erase(it);
        return true;
    }

    std::optional<tf::domain::User> find_by_id(const std::string& id) override
    {
        for (const auto& u : users)
        {
            if (u.id == id) return u;
        }
        return std::nullopt;
    }

    std::optional<tf::domain::User> find_by_username(const std::string& username) override
    {
        for (const auto& u : users)
        {
            if (u.username == username) return u;
        }
        return std::nullopt;
    }

    std::vector<tf::domain::User> list_all() override
    {
        return users;
    }

    std::vector<tf::domain::User> users;
};

class TestSessionRepository final : public tf::application::SessionRepository
{
public:
    void save(const tf::domain::Session& session) override
    {
        sessions.push_back(session);
    }

    std::optional<tf::domain::Session> find_by_id(const std::string& id) override
    {
        for (const auto& s : sessions)
        {
            if (s.id == id) return s;
        }
        return std::nullopt;
    }

    void remove(const std::string& id) override
    {
        auto it = std::find_if(
            sessions.begin(),
            sessions.end(),
            [&](const auto& s) { return s.id == id; });
        if (it != sessions.end())
        {
            sessions.erase(it);
        }
    }

    std::vector<tf::domain::Session> list() override
    {
        return sessions;
    }

    std::vector<tf::domain::Session> sessions;
};

} // namespace

TEST(AuthenticationService, LoginSucceedsWithValidCredentials)
{
    TestUserRepository user_repo;
    TestSessionRepository session_repo;
    tf::infrastructure::security::Argon2IdPasswordHasher hasher;

    user_repo.save(tf::domain::User{
        .id = "user-1",
        .username = "alice",
        .password_hash = tf::infrastructure::security::Argon2IdPasswordHasher(1, 64).hash("secret"),
        .role = tf::domain::UserRole::User});

    tf::application::DefaultAuthenticationService service(user_repo, session_repo, hasher);

    auto session = service.login("alice", "secret");

    ASSERT_TRUE(session.has_value());
    EXPECT_EQ(session->user_id, "user-1");
}

TEST(AuthenticationService, LoginFailsWithInvalidPassword)
{
    TestUserRepository user_repo;
    TestSessionRepository session_repo;
    tf::infrastructure::security::Argon2IdPasswordHasher hasher;

    user_repo.save(tf::domain::User{
        .id = "user-1",
        .username = "alice",
        .password_hash = tf::infrastructure::security::Argon2IdPasswordHasher(1, 64).hash("secret")});

    tf::application::DefaultAuthenticationService service(user_repo, session_repo, hasher);

    auto session = service.login("alice", "wrong");

    EXPECT_FALSE(session.has_value());
}

// Otherwise the time that an answer takes tells which names exist.
TEST(AuthenticationService, LoginTakesAsLongForUnknownNames)
{
    class Counting final : public tf::application::PasswordHasher
    {
    public:
        std::string hash(std::string_view) override { ++work; return "x"; }
        bool verify(std::string_view, const std::string&) override { ++work; return false; }
        int work{0};
    } hasher;
    TestUserRepository user_repo;
    TestSessionRepository session_repo;
    user_repo.save(tf::domain::User{.id = "user-1", .username = "alice", .password_hash = "x"});
    tf::application::DefaultAuthenticationService service(user_repo, session_repo, hasher);
    EXPECT_FALSE(service.login("alice", "wrong"));
    EXPECT_EQ(hasher.work, 1);
    EXPECT_FALSE(service.login("nobody", "wrong"));
    EXPECT_EQ(hasher.work, 2);
}

TEST(AuthenticationService, LogoutRemovesSession)
{
    TestUserRepository user_repo;
    TestSessionRepository session_repo;
    tf::infrastructure::security::Argon2IdPasswordHasher hasher;

    user_repo.save(tf::domain::User{
        .id = "user-1",
        .username = "alice",
        .password_hash = tf::infrastructure::security::Argon2IdPasswordHasher(1, 64).hash("secret")});

    tf::application::DefaultAuthenticationService service(user_repo, session_repo, hasher);

    auto session = service.login("alice", "secret");
    ASSERT_TRUE(session.has_value());

    service.logout(*session);

    EXPECT_FALSE(session_repo.find_by_id(session->id).has_value());
}

TEST(AuthenticationService, AuthenticateSessionReturnsUser)
{
    TestUserRepository user_repo;
    TestSessionRepository session_repo;
    tf::infrastructure::security::Argon2IdPasswordHasher hasher;

    user_repo.save(tf::domain::User{
        .id = "user-1",
        .username = "alice",
        .password_hash = tf::infrastructure::security::Argon2IdPasswordHasher(1, 64).hash("secret")});

    tf::application::DefaultAuthenticationService service(user_repo, session_repo, hasher);

    auto session = service.login("alice", "secret");
    ASSERT_TRUE(session.has_value());

    auto user = service.authenticate_session(session->id);

    ASSERT_TRUE(user.has_value());
    EXPECT_EQ(user->id, "user-1");
    EXPECT_EQ(user->username, "alice");
}

TEST(SqliteSessionRepository, SavesAndLoadsSession)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);

    tf::infrastructure::persistence::SqliteSessionRepository repository(database);

    tf::domain::Session session{
        .id = "session-1",
        .user_id = "user-1",
        .created_at = std::chrono::system_clock::now(),
        .expires_at = std::chrono::system_clock::now() + std::chrono::hours(24)};

    repository.save(session);

    const auto loaded = repository.find_by_id("session-1");

    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->id, "session-1");
    EXPECT_EQ(loaded->user_id, "user-1");
}

TEST(SqliteSessionRepository, RemovesSession)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);

    tf::infrastructure::persistence::SqliteSessionRepository repository(database);

    repository.save(tf::domain::Session{
        .id = "session-1",
        .user_id = "user-1"});

    repository.remove("session-1");

    EXPECT_FALSE(repository.find_by_id("session-1").has_value());
}

TEST(Argon2IdPasswordHasher, HashesAndVerifies)
{
    tf::infrastructure::security::Argon2IdPasswordHasher hasher;

    const std::string hash = hasher.hash("my_password");
    EXPECT_TRUE(hasher.verify("my_password", hash));
    EXPECT_FALSE(hasher.verify("wrong_password", hash));
}

TEST(LegacyPasswords, ImportedMd5AccountsCanLogInAndAreUpgraded)
{
    tf::infrastructure::security::Argon2IdPasswordHasher hasher(1, 64);
    const std::string md5_of_secret = "5ebe2294ecd0e0f08eab7690d2a6ee69";
    EXPECT_TRUE(hasher.verify("secret", md5_of_secret));
    EXPECT_FALSE(hasher.verify("Secret", md5_of_secret));
    EXPECT_FALSE(hasher.verify(md5_of_secret, md5_of_secret));
    EXPECT_FALSE(hasher.verify("secret", "deactivated:" + md5_of_secret));
    EXPECT_FALSE(hasher.verify("", ""));
    EXPECT_TRUE(hasher.needs_rehash(md5_of_secret));
    const auto upgraded = hasher.hash("secret");
    EXPECT_FALSE(hasher.needs_rehash(upgraded));
    EXPECT_TRUE(hasher.verify("secret", upgraded));
    EXPECT_NE(upgraded, hasher.hash("secret"));
}

TEST(TlsCertificate, IsCreatedOnceAndReplacedWhenUnusable)
{
    using tf::infrastructure::security::TlsFiles;
    namespace fs = std::filesystem;
    const auto directory = fs::temp_directory_path() / ("tf-tls-test-" + std::to_string(::getpid()));
    fs::remove_all(directory);
    const auto text = [](const fs::path& path) {
        std::ifstream file(path);
        return std::string(std::istreambuf_iterator<char>(file), {});
    };

    const auto files = TlsFiles::self_signed(directory);
    EXPECT_NO_THROW(files.check());
    EXPECT_TRUE(files.valid_for(std::chrono::hours(24 * 700)));
    EXPECT_FALSE(files.valid_for(std::chrono::hours(24 * 826)));
    EXPECT_EQ(fs::status(files.key).permissions(), fs::perms::owner_read | fs::perms::owner_write);

    // The next start keeps it, so that browsers do not warn again.
    const auto first = text(files.certificate);
    TlsFiles::self_signed(directory);
    EXPECT_EQ(text(files.certificate), first);

    // A key of another certificate
    const auto other = TlsFiles::self_signed(directory / "other");
    EXPECT_THROW((TlsFiles{files.certificate, other.key}.check()), std::runtime_error);
    fs::copy_file(other.key, files.key, fs::copy_options::overwrite_existing);
    TlsFiles::self_signed(directory);
    EXPECT_NO_THROW(files.check());
    EXPECT_NE(text(files.certificate), first);

    std::ofstream(files.certificate) << "damaged";
    EXPECT_THROW(files.check(), std::runtime_error);
    EXPECT_NO_THROW(TlsFiles::self_signed(directory).check());
    EXPECT_THROW((TlsFiles{directory / "missing.pem", files.key}.check()), std::runtime_error);
    fs::remove_all(directory);
}
