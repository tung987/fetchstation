#pragma once

#include "../http_client.hpp"
#include "../rss_feed_parser.hpp"

#include <curl/curl.h>
#include <poll.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// NZB files, yEnc articles and connections to news servers (NNTP, RFC 3977).
namespace tf::infrastructure::engines::usenet
{

struct Segment { std::string id; std::int64_t bytes{0}; int number{0}; };
struct NzbFile { std::string name; std::vector<Segment> segments; };
struct Nzb { std::string title, password; std::vector<NzbFile> files; };

// The file name in a subject such as: [1/9] - "movie.part1.rar" yEnc (1/50)
inline std::string name_from_subject(const std::string& subject)
{
    const auto first = subject.find('"'), last = subject.rfind('"');
    if (first != std::string::npos && last > first + 1) return safe_filename(subject.substr(first + 1, last - first - 1));
    std::string best;
    for (std::size_t start = 0; start < subject.size();)
    {
        const auto end = std::min(subject.find(' ', start), subject.size());
        const auto word = subject.substr(start, end - start);
        if (word.size() > best.size() && word.find('.') != std::string::npos) best = word;
        start = end + 1;
    }
    return best.empty() ? "" : safe_filename(best);
}

// Reads the whole list in one pass, since it can have hundreds of thousands of entries.
inline Nzb parse_nzb(std::string_view xml)
{
    Nzb nzb;
    std::string meta;
    bool found = false;
    for (std::size_t at = 0; (at = xml.find('<', at)) != std::string_view::npos;)
    {
        if (xml.substr(at).starts_with("<!--"))
        {
            at = xml.find("-->", at);
            if (at == std::string_view::npos) break;
            continue;
        }
        // Attributes may contain ">".
        auto end = at + 1;
        for (char quote = 0; end < xml.size() && (quote || xml[end] != '>'); ++end)
            if (quote ? xml[end] == quote : xml[end] == '"' || xml[end] == '\'') quote = quote ? 0 : xml[end];
        if (end >= xml.size()) break;
        const auto tag = xml.substr(at, end - at);
        const auto name = tag.substr(1, tag.find_first_of(" \t\r\n/", 2) - 1);
        const auto text = xml.substr(end + 1, std::min(xml.find('<', end), xml.size()) - end - 1);
        if (name == "nzb") found = true;
        else if (name == "meta")
        {
            const auto type = RssFeedParser::attribute(tag, "type");
            if (type == "password" && nzb.password.empty()) nzb.password = RssFeedParser::decode(text);
            else if ((type == "title" || type == "name") && nzb.title.empty()) nzb.title = RssFeedParser::decode(text);
        }
        else if (name == "file") nzb.files.push_back({name_from_subject(RssFeedParser::attribute(tag, "subject")), {}});
        else if (name == "segment" && !nzb.files.empty())
        {
            Segment segment;
            segment.id = RssFeedParser::decode(text);
            segment.bytes = std::clamp<std::int64_t>(std::atoll(RssFeedParser::attribute(tag, "bytes").c_str()), 1, 64 << 20);
            segment.number = std::atoi(RssFeedParser::attribute(tag, "number").c_str());
            // It becomes part of a command to the server.
            const bool valid = !segment.id.empty() && segment.id.size() < 250 &&
                std::all_of(segment.id.begin(), segment.id.end(), [](unsigned char c) { return c > 32 && c != 127 && c != '<' && c != '>'; });
            if (valid) nzb.files.back().segments.push_back(std::move(segment));
        }
        at = end + 1;
    }
    std::erase_if(nzb.files, [](const auto& file) { return file.segments.empty(); });
    if (!found) throw std::runtime_error("This is not an NZB file");
    if (nzb.files.empty()) throw std::runtime_error("The NZB file lists nothing to download");
    return nzb;
}

struct Article
{
    std::string name, data;
    std::uint64_t offset{0}, file_size{0};
};

// Decode an article, as received with its doubled leading dots. Nothing if it
// is not yEnc or is damaged.
inline std::optional<Article> decode_yenc(std::string_view text)
{
    const auto number = [](std::string_view line, std::string_view key, int base = 10) -> std::optional<std::uint64_t> {
        const auto at = line.find(key);
        if (at == std::string_view::npos) return std::nullopt;
        const std::string digits(line.substr(at + key.size(), 20));
        char* end = nullptr;
        const auto value = std::strtoull(digits.c_str(), &end, base);
        return end == digits.c_str() ? std::nullopt : std::optional<std::uint64_t>(value);
    };
    Article article;
    std::optional<std::uint64_t> size, first, last;
    bool started = false, multipart = false;
    while (!text.empty())
    {
        const auto end = std::min(text.find('\n'), text.size());
        auto line = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.starts_with("..")) line.remove_prefix(1);
        if (line.starts_with("=ybegin "))
        {
            const auto name = line.find(" name=");
            if (name != std::string_view::npos) article.name = safe_filename(std::string(line.substr(name + 6)));
            const auto numbers = line.substr(0, name);
            size = number(numbers, " size=");
            multipart = number(numbers, " part=").has_value();
            started = true;
        }
        else if (!started) continue;
        else if (line.starts_with("=ypart ")) { first = number(line, " begin="); last = number(line, " end="); }
        else if (line.starts_with("=yend"))
        {
            if (!size || *size > (1ull << 42) || (multipart && (!first || !last || *first == 0))) return std::nullopt;
            article.file_size = *size;
            article.offset = multipart ? *first - 1 : 0;
            const auto expected = multipart ? *last - article.offset : *size;
            if (article.data.size() != expected || article.offset + article.data.size() > article.file_size) return std::nullopt;
            auto checksum = number(line, " pcrc32=", 16);
            if (!checksum && !multipart) checksum = number(line, " crc32=", 16);
            if (checksum && *checksum != ::crc32(0, reinterpret_cast<const Bytef*>(article.data.data()), static_cast<uInt>(article.data.size())))
                return std::nullopt;
            return article;
        }
        else
            for (std::size_t i = 0; i < line.size(); ++i)
            {
                auto c = static_cast<unsigned char>(line[i]);
                if (c == '=' && i + 1 < line.size()) c = static_cast<unsigned char>(line[++i]) - 64;
                article.data += static_cast<char>(c - 42);
            }
    }
    return std::nullopt;
}

struct Server
{
    std::string host;
    int port{563};
    bool tls{true};
    std::string user, password;
    int connections{8};
    bool operator==(const Server&) const = default;
};

// The server refused us: a wrong password, or too many connections.
struct Refused : std::runtime_error { using std::runtime_error::runtime_error; };

// A signed-in connection to a news server. curl sets it up, so certificates
// are checked in the same way as for web downloads.
class Connection
{
public:
    Connection(const Server& server, std::atomic<bool>& stop) : easy_(curl_easy_init(), curl_easy_cleanup)
    {
        auto* easy = easy_.get();
        if (!easy) throw std::runtime_error("Cannot initialise curl");
        const auto url = (server.tls ? "https://" : "http://") + server.host + ":" + std::to_string(server.port);
        curl_easy_setopt(easy, CURLOPT_URL, url.c_str());
        curl_easy_setopt(easy, CURLOPT_CONNECT_ONLY, 1L);
        curl_easy_setopt(easy, CURLOPT_PROXY, "");  // One for web pages would not understand this
        curl_easy_setopt(easy, CURLOPT_SSL_ENABLE_ALPN, 0L);
        curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 20L);
        curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(easy, CURLOPT_XFERINFODATA, &stop);
        curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, +[](void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
            return *static_cast<std::atomic<bool>*>(user) ? 1 : 0;
        });
        if (const auto code = curl_easy_perform(easy); code != CURLE_OK)
        {
            if (stop) throw DownloadStopped();
            throw std::runtime_error(curl_easy_strerror(code));
        }
        const auto greeting = line(stop);
        if (!greeting.starts_with("20")) throw Refused(clean(greeting));
        if (server.user.empty()) return;
        auto answer = command("AUTHINFO USER " + server.user, stop);
        if (answer.starts_with("381")) answer = command("AUTHINFO PASS " + server.password, stop);
        if (!answer.starts_with("281")) throw Refused(clean(answer));
    }

    // The text of an article, or nothing if the server does not have it.
    std::optional<std::string> body(const std::string& id, std::atomic<bool>& stop)
    {
        const auto answer = command("BODY <" + id + ">", stop);
        if (answer.starts_with("480") || answer.starts_with("481") || answer.starts_with("482") || answer.starts_with("502"))
            throw Refused(clean(answer));
        if (answer.starts_with("42") || answer.starts_with("43") || answer.starts_with("451")) return std::nullopt;
        if (!answer.starts_with("222")) throw std::runtime_error("Unexpected answer: " + clean(answer));
        // Ends with a line that is only a dot
        for (std::size_t searched = 0;;)
        {
            if (buffer_.starts_with(".\r\n")) { buffer_.erase(0, 3); return std::string{}; }
            const auto end = buffer_.find("\r\n.\r\n", searched);
            if (end != std::string::npos)
            {
                auto text = buffer_.substr(0, end + 2);
                buffer_.erase(0, end + 5);
                return text;
            }
            if (buffer_.size() > kMaxArticle) throw std::runtime_error("The server sent an article that is too long");
            searched = buffer_.size() < 4 ? 0 : buffer_.size() - 4;
            receive(stop);
        }
    }

private:
    static constexpr std::size_t kMaxArticle = 64 << 20;

    static std::string clean(std::string text)
    {
        std::erase_if(text, [](unsigned char c) { return c < 32 || c > 126; });
        return text.substr(0, 200);
    }

    std::string command(std::string text, std::atomic<bool>& stop)
    {
        text += "\r\n";
        for (std::size_t sent = 0; sent < text.size();)
        {
            std::size_t count = 0;
            const auto code = curl_easy_send(easy_.get(), text.data() + sent, text.size() - sent, &count);
            sent += count;
            if (code == CURLE_AGAIN) wait(POLLOUT, stop);
            else if (code != CURLE_OK) throw std::runtime_error("The connection was lost");
        }
        return line(stop);
    }

    std::string line(std::atomic<bool>& stop)
    {
        std::size_t end;
        while ((end = buffer_.find("\r\n")) == std::string::npos)
        {
            if (buffer_.size() > 8192) throw std::runtime_error("This is not a news server");
            receive(stop);
        }
        auto text = buffer_.substr(0, end);
        buffer_.erase(0, end + 2);
        return text;
    }

    void receive(std::atomic<bool>& stop)
    {
        char chunk[65536];
        while (true)
        {
            std::size_t count = 0;
            const auto code = curl_easy_recv(easy_.get(), chunk, sizeof chunk, &count);
            if (code == CURLE_OK && count > 0) { buffer_.append(chunk, count); return; }
            if (code != CURLE_AGAIN) throw std::runtime_error("The connection was lost");
            wait(POLLIN, stop);
        }
    }

    void wait(short events, std::atomic<bool>& stop)
    {
        curl_socket_t socket = CURL_SOCKET_BAD;
        curl_easy_getinfo(easy_.get(), CURLINFO_ACTIVESOCKET, &socket);
        if (socket == CURL_SOCKET_BAD) throw std::runtime_error("The connection was lost");
        for (int i = 0; i < 300; ++i)
        {
            if (stop) throw DownloadStopped();
            pollfd entry{socket, events, 0};
            if (::poll(&entry, 1, 100) > 0) return;
        }
        throw std::runtime_error("The server does not answer");
    }

    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> easy_;
    std::string buffer_;
};

} // namespace tf::infrastructure::engines::usenet
