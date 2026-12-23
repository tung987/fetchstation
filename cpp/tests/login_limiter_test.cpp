#include <gtest/gtest.h>
#include "application/login_limiter.hpp"
#include "infrastructure/directory_check.hpp"

#include <filesystem>
#include <string>
#include <unistd.h>

using tf::application::LoginLimiter;
using namespace std::chrono_literals;

namespace
{
struct LimiterTest : ::testing::Test
{
    LoginLimiter::Clock::time_point now{LoginLimiter::Clock::now()};
    LoginLimiter limiter{[this] { return now; }};

    void fail(const std::string& address, const std::string& user, int times)
    {
        for (int i = 0; i < times; ++i) ASSERT_EQ(limiter.attempt(address, user), 0s) << i;
    }
};
}

TEST_F(LimiterTest, WaitsAfterFiveFailuresAndDoublesUpToFiveMinutes)
{
    fail("10.0.0.1", "admin", 5);
    for (const auto wait : {5s, 10s, 20s, 40s, 80s, 160s, 300s, 300s})
    {
        EXPECT_EQ(limiter.attempt("10.0.0.1", "admin"), wait);
        now += wait - 1s;
        EXPECT_EQ(limiter.attempt("10.0.0.1", "admin"), 1s);  // Asking again does not extend it
        now += 1s;
        EXPECT_EQ(limiter.attempt("10.0.0.1", "admin"), 0s);
    }
}

TEST_F(LimiterTest, DoesNotLockOutTheUserElsewhere)
{
    fail("10.0.0.1", "admin", 5);
    EXPECT_GT(limiter.attempt("10.0.0.1", "admin"), 0s);
    EXPECT_EQ(limiter.attempt("10.0.0.2", "admin"), 0s);
    EXPECT_EQ(limiter.attempt("10.0.0.1", "other"), 0s);
}

TEST_F(LimiterTest, SuccessStartsOver)
{
    for (int i = 0; i < 100; ++i)
    {
        ASSERT_EQ(limiter.attempt("10.0.0.1", "admin"), 0s) << i;
        limiter.succeeded("10.0.0.1", "admin");
    }
    EXPECT_EQ(limiter.size(), 0u);
    fail("10.0.0.1", "admin", 4);
    limiter.succeeded("10.0.0.1", "admin");
    fail("10.0.0.1", "admin", 5);
}

TEST_F(LimiterTest, ManyUserNamesFromOneAddressAreSlowedDownToo)
{
    for (int i = 0; i < 20; ++i) fail("10.0.0.1", "user" + std::to_string(i), 1);
    EXPECT_EQ(limiter.attempt("10.0.0.1", "another"), 5s);
    EXPECT_EQ(limiter.attempt("10.0.0.2", "another"), 0s);
}

TEST_F(LimiterTest, SigningInToAnOwnAccountDoesNotAllowMoreGuesses)
{
    int guesses = 0;
    for (int i = 0; i < 100; ++i)
    {
        if (limiter.attempt("10.0.0.1", "victim" + std::to_string(i)) == 0s) ++guesses;
        if (limiter.attempt("10.0.0.1", "attacker") == 0s) limiter.succeeded("10.0.0.1", "attacker");
    }
    EXPECT_LE(guesses, 20);
}

TEST_F(LimiterTest, ForgetsAfterAWhile)
{
    fail("10.0.0.1", "admin", 5);
    now += 31min;
    fail("10.0.0.1", "admin", 5);
    now += 31min;
    EXPECT_EQ(limiter.attempt("10.0.0.2", "x"), 0s);
    EXPECT_EQ(limiter.size(), 2u);  // Only the last attempt is remembered
}

TEST(DirectoryCheck, WritesForRealAndLeavesNothingBehind)
{
    const auto folder = std::filesystem::temp_directory_path() / ("fs-write-check-" + std::to_string(::getpid()));
    std::filesystem::create_directories(folder);
    EXPECT_EQ(tf::infrastructure::write_problem(folder), "");
    EXPECT_TRUE(std::filesystem::is_empty(folder));

    EXPECT_NE(tf::infrastructure::write_problem(folder / "missing"), "");
    std::filesystem::remove_all(folder);
}

TEST(DirectoryCheck, NoticesAFolderThatOnlyOthersMayWrite)
{
    // Has write permission bits, which the check used to be satisfied with.
    if (::geteuid() == 0) GTEST_SKIP() << "root may write everywhere";
    const auto folder = std::filesystem::temp_directory_path() / ("fs-write-others-" + std::to_string(::getpid()));
    std::filesystem::create_directories(folder);
    std::filesystem::permissions(folder, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec |
                                             std::filesystem::perms::group_write | std::filesystem::perms::others_write);
    EXPECT_EQ(tf::infrastructure::write_problem(folder), "Permission denied");
    std::filesystem::permissions(folder, std::filesystem::perms::owner_all);
    std::filesystem::remove_all(folder);
}
