#include <gtest/gtest.h>

#include "../src/application/default_authentication_service.hpp"
#include "../src/infrastructure/persistence/sqlite_user_repository.hpp"
#include "../src/infrastructure/persistence/sqlite_session_repository.hpp"
#include "../src/infrastructure/persistence/sqlite_remember_token_repository.hpp"
#include "../src/infrastructure/security/argon2id_password_hasher.hpp"
#include "../src/infrastructure/persistence/sqlite_database.hpp"
#include "../src/infrastructure/persistence/schema_manager.hpp"

namespace tf::tests
{

class AuthIntegrationTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        // Initialize SQLite database
        database_ = std::make_unique<tf::infrastructure::persistence::SqliteDatabase>("test.db");
        tf::infrastructure::persistence::SchemaManager::initialize(*database_);
        
        // Create repositories
        user_repo_ = std::make_unique<tf::infrastructure::persistence::SqliteUserRepository>(*database_);
        session_repo_ = std::make_unique<tf::infrastructure::persistence::SqliteSessionRepository>(*database_);
        
        // Create password hasher
        password_hasher_ = std::make_unique<tf::infrastructure::security::Argon2IdPasswordHasher>();
        
        // Create authentication service
        auth_service_ = std::make_unique<tf::application::DefaultAuthenticationService>(
            *user_repo_, *session_repo_, *password_hasher_);
    }

    void TearDown() override
    {
        database_.reset();
        user_repo_.reset();
        session_repo_.reset();
        password_hasher_.reset();
        auth_service_.reset();
    }

    std::unique_ptr<tf::infrastructure::persistence::SqliteDatabase> database_;
    std::unique_ptr<tf::infrastructure::persistence::SqliteUserRepository> user_repo_;
    std::unique_ptr<tf::infrastructure::persistence::SqliteSessionRepository> session_repo_;
    std::unique_ptr<tf::infrastructure::security::Argon2IdPasswordHasher> password_hasher_;
    std::unique_ptr<tf::application::DefaultAuthenticationService> auth_service_;
};

TEST_F(AuthIntegrationTest, LoginWithRealUser)
{
    // Create a real user with hashed password
    tf::domain::User user;
    user.id = "test-user-id";
    user.username = "testuser";
    user.password_hash = password_hasher_->hash("password");
    user.role = tf::domain::UserRole::User;
    
    user_repo_->save(user);
    
    // Authenticate with real password
    auto session = auth_service_->login("testuser", "password");
    EXPECT_TRUE(session.has_value());
    
    if (session.has_value())
    {
        EXPECT_EQ(session->user_id, user.id);
        EXPECT_FALSE(session->id.empty());
    }
}

TEST_F(AuthIntegrationTest, LoginWithWrongPassword)
{
    // Create a real user with hashed password
    tf::domain::User user;
    user.id = "test-user-id";
    user.username = "testuser";
    user.password_hash = password_hasher_->hash("password");
    user.role = tf::domain::UserRole::User;
    
    user_repo_->save(user);
    
    // Authenticate with wrong password
    auto session = auth_service_->login("testuser", "wrong-password");
    EXPECT_FALSE(session.has_value());
}

TEST_F(AuthIntegrationTest, SessionAuthentication)
{
    // Create a real user and authenticate
    tf::domain::User user;
    user.id = "test-user-id";
    user.username = "testuser";
    user.password_hash = password_hasher_->hash("password");
    user.role = tf::domain::UserRole::User;
    
    user_repo_->save(user);
    
    auto session = auth_service_->login("testuser", "password");
    EXPECT_TRUE(session.has_value());
    
    if (session.has_value())
    {
        // Authenticate session
        auto authenticated_user = auth_service_->authenticate_session(session->id);
        EXPECT_TRUE(authenticated_user.has_value());
        
        if (authenticated_user.has_value())
        {
            EXPECT_EQ(authenticated_user->id, user.id);
            EXPECT_EQ(authenticated_user->username, user.username);
        }
    }
}

TEST_F(AuthIntegrationTest, SessionExpiration)
{
    // Create a real user and authenticate
    tf::domain::User user;
    user.id = "test-user-id";
    user.username = "testuser";
    user.password_hash = password_hasher_->hash("password");
    user.role = tf::domain::UserRole::User;
    
    user_repo_->save(user);
    
    auto session = auth_service_->login("testuser", "password");
    EXPECT_TRUE(session.has_value());
    
    if (session.has_value())
    {
        // Simulate expired session by modifying expires_at
        tf::domain::Session expired_session = *session;
        expired_session.expires_at = std::chrono::system_clock::now() - std::chrono::hours(1);
        
        session_repo_->save(expired_session);
        
        // Authenticate expired session
        auto authenticated_user = auth_service_->authenticate_session(expired_session.id);
        EXPECT_FALSE(authenticated_user.has_value());
    }
}

TEST_F(AuthIntegrationTest, LogoutSession)
{
    // Create a real user and authenticate
    tf::domain::User user;
    user.id = "test-user-id";
    user.username = "testuser";
    user.password_hash = password_hasher_->hash("password");
    user.role = tf::domain::UserRole::User;
    
    user_repo_->save(user);
    
    auto session = auth_service_->login("testuser", "password");
    EXPECT_TRUE(session.has_value());
    
    if (session.has_value())
    {
        // Logout session
        auth_service_->logout(*session);
        
        // Verify session is removed
        auto authenticated_user = auth_service_->authenticate_session(session->id);
        EXPECT_FALSE(authenticated_user.has_value());
    }
}


TEST(RememberTokenIntegrationTest, RememberTokenRestoresExpiredSession)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);
    tf::infrastructure::persistence::SqliteUserRepository users(database);
    tf::infrastructure::persistence::SqliteSessionRepository sessions(database);
    tf::infrastructure::persistence::SqliteRememberTokenRepository tokens(database);
    tf::infrastructure::security::Argon2IdPasswordHasher hasher;
    tf::application::DefaultAuthenticationService auth(users, sessions, hasher, &tokens);

    tf::domain::User user;
    user.id = "remember-user";
    user.username = "remember-test";
    user.password_hash = hasher.hash("remember-password");
    user.role = tf::domain::UserRole::User;
    users.save(user);

    auto original = auth.login("remember-test", "remember-password");
    ASSERT_TRUE(original.has_value());

    auto remember = auth.create_remember_token(original->user_id);
    ASSERT_TRUE(remember.has_value());
    EXPECT_FALSE(remember->empty());

    auto persisted = tokens.find_by_token(*remember);
    ASSERT_TRUE(persisted.has_value());
    EXPECT_EQ(persisted->user_id, user.id);
    EXPECT_GT(persisted->expires_at, std::chrono::system_clock::now());

    auto expired_session = *original;
    expired_session.expires_at = std::chrono::system_clock::now() - std::chrono::hours(1);
    sessions.save(expired_session);
    EXPECT_FALSE(auth.authenticate_session(original->id).has_value());

    auto restored = auth.login_with_remember_token(*remember);
    ASSERT_TRUE(restored.has_value());
    EXPECT_NE(restored->id, original->id);

    auto authenticated = auth.authenticate_session(restored->id);
    ASSERT_TRUE(authenticated.has_value());
    EXPECT_EQ(authenticated->id, user.id);

    auth.revoke_remember_token(*remember);
    EXPECT_FALSE(auth.login_with_remember_token(*remember).has_value());
}

TEST(RememberTokenIntegrationTest, ExpiredRememberTokenIsRejectedAndCleanedUp)
{
    tf::infrastructure::persistence::SqliteDatabase database(":memory:");
    tf::infrastructure::persistence::SchemaManager::initialize(database);
    tf::infrastructure::persistence::SqliteUserRepository users(database);
    tf::infrastructure::persistence::SqliteSessionRepository sessions(database);
    tf::infrastructure::persistence::SqliteRememberTokenRepository tokens(database);
    tf::infrastructure::security::Argon2IdPasswordHasher hasher;
    tf::application::DefaultAuthenticationService auth(users, sessions, hasher, &tokens);

    tf::domain::User user;
    user.id = "expired-remember-user";
    user.username = "expired-remember";
    user.password_hash = hasher.hash("password");
    user.role = tf::domain::UserRole::User;
    users.save(user);

    tf::domain::RememberToken expired;
    expired.token = "expired-token";
    expired.user_id = user.id;
    expired.created_at = std::chrono::system_clock::now() - std::chrono::hours(24 * 31);
    expired.expires_at = std::chrono::system_clock::now() - std::chrono::hours(1);
    tokens.save(expired);

    ASSERT_TRUE(tokens.find_by_token(expired.token).has_value());
    EXPECT_FALSE(auth.login_with_remember_token(expired.token).has_value());
    EXPECT_FALSE(tokens.find_by_token(expired.token).has_value());
    EXPECT_FALSE(auth.login_with_remember_token("nonexistent-token").has_value());
}

} // namespace tf::tests