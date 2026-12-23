#pragma once

#include "../src/application/transfer_engine.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace tf::test
{

// A new directory that is deleted with its contents afterwards.
class TemporaryDirectory
{
public:
    TemporaryDirectory()
        : path(std::filesystem::temp_directory_path() / ("tf-test-" + std::to_string(std::random_device{}()) + std::to_string(::getpid())))
    {
        std::filesystem::create_directories(path);
    }
    ~TemporaryDirectory()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    std::vector<std::string> files() const
    {
        std::vector<std::string> names;
        for (const auto& entry : std::filesystem::directory_iterator(path)) names.push_back(entry.path().filename().string());
        std::sort(names.begin(), names.end());
        return names;
    }
    const std::filesystem::path path;
};

inline std::string read_file(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

inline std::string random_bytes(std::size_t size, unsigned seed = 1)
{
    std::mt19937 generator(seed);
    std::string data(size, '\0');
    for (auto& byte : data) byte = static_cast<char>(generator());
    return data;
}

inline int listen_on_loopback(std::uint16_t& port)
{
    const int descriptor = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int reuse = 1;
    ::setsockopt(descriptor, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof address;
    ::bind(descriptor, reinterpret_cast<sockaddr*>(&address), size);
    ::listen(descriptor, 16);
    ::getsockname(descriptor, reinterpret_cast<sockaddr*>(&address), &size);
    port = ntohs(address.sin_port);
    return descriptor;
}

// Poll an engine until a condition holds. False on timeout.
inline bool poll_until(tf::application::TransferEngine& engine, const std::function<bool()>& condition,
                       std::chrono::seconds timeout = std::chrono::seconds(20))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        engine.poll();
        if (condition()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

// Wait for a transfer to complete or fail and return its status.
inline tf::domain::TransferStatus wait_for_end(tf::application::TransferEngine& engine, const std::string& id)
{
    using tf::domain::TransferStatus;
    poll_until(engine, [&] {
        const auto status = engine.status(id);
        return status == TransferStatus::Completed || status == TransferStatus::Failed;
    });
    return engine.status(id).value_or(TransferStatus::Queued);
}

struct Request
{
    std::string method, target, head, body;
    std::string header(const std::string& name) const
    {
        const auto start = head.find("\r\n" + name + ": ");
        if (start == std::string::npos) return "";
        const auto value = start + name.size() + 4;
        return head.substr(value, head.find("\r\n", value) - value);
    }
};

struct Response
{
    int status{200};
    std::string body;
    std::map<std::string, std::string> headers{};
    // Send only this much of the body, then drop the connection.
    std::optional<std::size_t> cut_after{};
    // Pause between 64 KiB pieces, so that a test can act midway.
    std::chrono::milliseconds piece_delay{0};
};

// An HTTP server on a free loopback port.
class HttpServer
{
public:
    using Handler = std::function<Response(const Request&)>;

    explicit HttpServer(Handler handler) : handler_(std::move(handler)), socket_(listen_on_loopback(port_))
    {
        acceptor_ = std::thread([this] {
            while (true)
            {
                const int client = ::accept(socket_, nullptr, nullptr);
                if (client < 0) return;
                std::lock_guard lock(mutex_);
                clients_.emplace_back([this, client] { serve(client); ::close(client); });
            }
        });
    }
    ~HttpServer()
    {
        stopping_ = true;
        ::shutdown(socket_, SHUT_RDWR);
        acceptor_.join();
        ::close(socket_);
        for (auto& client : clients_) client.join();
    }
    std::string url(const std::string& path = "") const { return "http://127.0.0.1:" + std::to_string(port_) + path; }
    std::vector<Request> requests()
    {
        std::lock_guard lock(mutex_);
        return requests_;
    }

    // A body served with support for ranges, as real file servers do.
    static Response file(const Request& request, const std::string& body, const std::string& etag = "\"v1\"")
    {
        Response response{200, body, {{"ETag", etag}, {"Accept-Ranges", "bytes"}}};
        const auto range = request.header("Range");
        const auto condition = request.header("If-Range");
        if (!range.starts_with("bytes=") || (!condition.empty() && condition != etag)) return response;
        const auto start = std::stoull(range.substr(6));
        if (start >= body.size()) return {416, ""};
        response.status = 206;
        response.body = body.substr(start);
        response.headers["Content-Range"] = "bytes " + std::to_string(start) + "-" + std::to_string(body.size() - 1) + "/" + std::to_string(body.size());
        return response;
    }

private:
    void serve(int client)
    {
        timeval timeout{5, 0};
        ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
        std::string data;
        const auto receive = [&] {
            char buffer[8192];
            const auto count = ::recv(client, buffer, sizeof buffer, 0);
            if (count > 0) data.append(buffer, static_cast<std::size_t>(count));
            return count > 0;
        };
        while (data.find("\r\n\r\n") == std::string::npos) if (!receive()) return;
        Request request;
        const auto end = data.find("\r\n\r\n");
        request.head = data.substr(0, end + 2);
        request.method = data.substr(0, data.find(' '));
        const auto target = request.method.size() + 1;
        request.target = data.substr(target, data.find(' ', target) - target);
        const auto length = request.header("Content-Length");
        while (!length.empty() && data.size() < end + 4 + std::stoull(length)) if (!receive()) return;
        request.body = data.substr(end + 4);
        {
            std::lock_guard lock(mutex_);
            requests_.push_back(request);
        }
        const auto response = handler_(request);
        std::string out = "HTTP/1.1 " + std::to_string(response.status) + " X\r\nConnection: close\r\nContent-Length: " +
            std::to_string(response.body.size()) + "\r\n";
        for (const auto& [name, value] : response.headers) out += name + ": " + value + "\r\n";
        out += "\r\n" + response.body.substr(0, response.cut_after.value_or(response.body.size()));
        for (std::size_t sent = 0; sent < out.size() && !stopping_;)
        {
            const auto count = ::send(client, out.data() + sent, std::min<std::size_t>(65536, out.size() - sent), MSG_NOSIGNAL);
            if (count <= 0) return;
            sent += static_cast<std::size_t>(count);
            std::this_thread::sleep_for(response.piece_delay);
        }
    }

    Handler handler_;
    std::uint16_t port_{0};
    int socket_;
    std::atomic<bool> stopping_{false};
    std::mutex mutex_;
    std::vector<Request> requests_;
    std::vector<std::thread> clients_;
    std::thread acceptor_;
};

} // namespace tf::test
