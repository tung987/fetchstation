#include <gtest/gtest.h>
#include "../src/infrastructure/port_check.hpp"
#include "engine_test_support.hpp"

#include <mutex>

using tf::infrastructure::IncomingPort;
using tf::infrastructure::PortCheck;
using State = PortCheck::State;
using namespace tf::test;

TEST(PortCheck, UnderstandsBothServices)
{
    const auto open = PortCheck::parse("{\n  \"ip\": \"203.0.113.7\",\n  \"port\": 6881,\n  \"reachable\": true\n}");
    EXPECT_EQ(open.state, State::Open);
    EXPECT_EQ(open.address, "203.0.113.7");
    EXPECT_EQ(PortCheck::parse(R"({"ip":"203.0.113.7","port":6881,"reachable":false})").state, State::Closed);
    EXPECT_EQ(PortCheck::parse("1\n").state, State::Open);
    EXPECT_EQ(PortCheck::parse("0").state, State::Closed);
    // Anything else must not look like an answer.
    for (const auto* text : {"", "10", "<html>busy</html>", "{}", R"({"reachable":"yes"})", "[1]", "null"})
        EXPECT_EQ(PortCheck::parse(text).state, State::Unknown) << text;
}

TEST(PortCheck, AsksTheNextServiceOnlyWithoutAnAnswer)
{
    std::mutex mutex;
    std::vector<std::string> asked;
    HttpServer server([&](const Request& request) {
        std::lock_guard lock(mutex);
        asked.push_back(request.target);
        if (request.target.starts_with("/busy/")) return Response{429, "slow down"};
        return Response{200, request.target.starts_with("/closed/") ? "0" : "1"};
    });
    std::atomic<bool> stop{false};
    const IncomingPort port{"BitTorrent", 6881, true, "", false};

    EXPECT_EQ(PortCheck({server.url("/busy/"), server.url("/open/")}).check(port, stop).state, State::Open);
    EXPECT_EQ(asked, (std::vector<std::string>{"/busy/6881", "/open/6881"}));
    asked.clear();
    EXPECT_EQ(PortCheck({server.url("/closed/"), server.url("/open/")}).check(port, stop).state, State::Closed);
    EXPECT_EQ(asked, (std::vector<std::string>{"/closed/6881"}));
    EXPECT_EQ(PortCheck({server.url("/busy/")}).check(port, stop).state, State::Unknown);
}

TEST(PortCheck, AsksNobodyWhenTheAnswerIsKnown)
{
    int asked = 0;
    HttpServer server([&](const Request&) { ++asked; return Response{200, "1"}; });
    std::atomic<bool> stop{false};
    const PortCheck check({server.url("/")});
    EXPECT_EQ(check.check({"eD2k", 4662, false, "", false}, stop).state, State::NotListening);
    EXPECT_EQ(check.check({"BitTorrent", 6881, true, "", true}, stop).state, State::Proxy);
    EXPECT_EQ(asked, 0);
}
