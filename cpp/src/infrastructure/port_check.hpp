#pragma once

#include "http_client.hpp"

#include <json/json.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace tf::infrastructure
{

// A port at which others connect to this server.
struct IncomingPort
{
    std::string name;
    std::uint16_t port{0};
    bool listening{false};          // Whether this program really has the port open
    std::string network_interface;  // Such as that of a VPN; empty for the normal connection
    bool by_proxy{false};           // Then nobody can connect, whatever the router does
};

// Finds out whether a port can be reached from the internet. Only somebody
// outside can tell, so a public service is asked to connect to it. Those know
// where to connect from the address that asks, and test TCP only.
class PortCheck
{
public:
    enum class State { Open, Closed, NotListening, Proxy, Unknown };
    struct Result
    {
        State state{State::Unknown};
        std::string address;  // The public one that was tested, if the service names it
    };

    explicit PortCheck(std::vector<std::string> services = {"https://ifconfig.co/port/", "https://portcheck.transmissionbt.com/"})
        : services_(std::move(services)) {}

    Result check(const IncomingPort& port, std::atomic<bool>& stop) const
    {
        if (port.by_proxy) return {State::Proxy, ""};
        if (!port.listening) return {State::NotListening, ""};
        for (const auto& service : services_)
        {
            HttpRequest request;
            request.url = service + std::to_string(port.port);
            request.headers = {"Accept: application/json"};
            request.network_interface = port.network_interface;
            request.ipv4_only = true;  // Routers forward ports for IPv4; an IPv6 address would be tested instead
            try
            {
                const auto result = parse(HttpClient::fetch(request, stop, 64 * 1024, 15));
                if (result.state != State::Unknown) return result;
            }
            catch (const std::exception&) {}  // The next one may work
            if (stop) break;
        }
        return {};
    }

    // {"ip": "...", "reachable": true}, or just 1 or 0
    static Result parse(std::string text)
    {
        std::erase_if(text, [](unsigned char c) { return std::isspace(c); });
        if (text == "1" || text == "0") return {text == "1" ? State::Open : State::Closed, ""};
        Json::Value answer;
        const std::unique_ptr<Json::CharReader> reader(Json::CharReaderBuilder().newCharReader());
        if (!reader->parse(text.data(), text.data() + text.size(), &answer, nullptr) || !answer.isObject() || !answer["reachable"].isBool())
            return {};
        return {answer["reachable"].asBool() ? State::Open : State::Closed, answer["ip"].isString() ? answer["ip"].asString() : ""};
    }

private:
    std::vector<std::string> services_;
};

} // namespace tf::infrastructure
