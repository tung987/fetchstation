#pragma once

#include <arpa/inet.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace tf::infrastructure
{

struct HttpRequest
{
    std::string url;
    std::vector<std::string> headers;
    std::vector<std::string> cookies;  // Netscape cookie-file lines, so curl scopes them by domain
    std::string user_agent{"FetchStation/" FS_VERSION};
    std::string post_body;
    std::string network_interface;  // Name or IP address to use for this request only
    std::string socks_proxy, socks_user, socks_password;  // host:port of a SOCKS5 proxy, which also resolves names
    bool ipv4_only{false};
    bool public_only{false};  // Refuse addresses on this server and its own network
};

// Shared between a download and the thread that observes or stops it.
struct DownloadControl
{
    std::atomic<bool> stop{false};
    std::atomic<std::int64_t> downloaded{0};
    std::atomic<std::int64_t> total{0};
    std::atomic<std::int64_t> rate_limit{0};  // bytes per second; 0 is unlimited
};

struct DownloadStopped : std::runtime_error
{
    DownloadStopped() : std::runtime_error("stopped") {}
};

// Whether an address belongs to the Internet, rather than to this server or
// the network around it.
inline bool is_public_address(const sockaddr* address)
{
    const auto public_v4 = [](const std::uint8_t* b) {
        return !(b[0] == 0 || b[0] == 10 || b[0] == 127 || b[0] >= 224 || (b[0] == 100 && (b[1] & 0xC0) == 64) ||
                 (b[0] == 169 && b[1] == 254) || (b[0] == 172 && (b[1] & 0xF0) == 16) || (b[0] == 192 && b[1] == 168) ||
                 (b[0] == 192 && b[1] == 0 && b[2] == 0) || (b[0] == 198 && (b[1] & 0xFE) == 18));
    };
    if (address->sa_family == AF_INET)
        return public_v4(reinterpret_cast<const std::uint8_t*>(&reinterpret_cast<const sockaddr_in*>(address)->sin_addr));
    if (address->sa_family != AF_INET6) return false;
    const auto* b = reinterpret_cast<const std::uint8_t*>(&reinterpret_cast<const sockaddr_in6*>(address)->sin6_addr);
    static constexpr std::uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF}, nat64[12] = {0, 0x64, 0xFF, 0x9B};
    if (std::memcmp(b, mapped, 12) == 0 || std::memcmp(b, nat64, 12) == 0) return public_v4(b + 12);
    if (b[0] == 0x20 && b[1] == 0x02) return public_v4(b + 2);  // 6to4
    return (b[0] & 0xE0) == 0x20;
}

// The server answered with a status that retrying will not change.
struct HttpStatusError : std::runtime_error
{
    explicit HttpStatusError(long code)
        : std::runtime_error("Server returned HTTP " + std::to_string(code)), status(code) {}
    long status;
};

inline std::string percent_decode(std::string_view text)
{
    const auto digit = [](char c) {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
             : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    };
    std::string result;
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] == '%' && i + 2 < text.size() && digit(text[i + 1]) >= 0 && digit(text[i + 2]) >= 0)
        {
            result += static_cast<char>(digit(text[i + 1]) * 16 + digit(text[i + 2]));
            i += 2;
        }
        else result += text[i];
    }
    return result;
}

// Reduce a remote-supplied name to a single safe path component.
inline std::string safe_filename(std::string name)
{
    if (const auto slash = name.find_last_of("/\\"); slash != std::string::npos) name.erase(0, slash + 1);
    std::erase_if(name, [](unsigned char c) { return c < 32 || c == 127; });
    // Leading dots would hide the file or collide with our partial files.
    name.erase(0, name.find_first_not_of(". "));
    while (!name.empty() && name.back() == ' ') name.pop_back();
    if (name.size() > 200)
    {
        auto extension = std::filesystem::path(name).extension().string();
        if (extension.size() > 16) extension.clear();
        std::size_t keep = 200 - extension.size();
        while (keep > 0 && (static_cast<unsigned char>(name[keep]) & 0xC0) == 0x80) --keep;  // UTF-8 boundary
        name = name.substr(0, keep) + extension;
    }
    return name.empty() ? "download" : name;
}

class HttpClient
{
public:
    // Fetch a small document into memory. Throws on any failure.
    static std::string fetch(const HttpRequest& request, std::atomic<bool>& stop,
                             std::size_t max_bytes = 32 * 1024 * 1024, long timeout_seconds = 30)
    {
        struct Body { std::string text; std::size_t limit; } body{{}, max_bytes};
        Handle handle(request);
        curl_easy_setopt(handle.easy, CURLOPT_TIMEOUT, timeout_seconds);
        curl_easy_setopt(handle.easy, CURLOPT_WRITEDATA, &body);
        curl_easy_setopt(handle.easy, CURLOPT_WRITEFUNCTION,
            +[](char* data, std::size_t size, std::size_t count, void* user) -> std::size_t {
                auto& out = *static_cast<Body*>(user);
                if (out.text.size() + size * count > out.limit) return 0;
                out.text.append(data, size * count);
                return size * count;
            });
        const auto code = perform(handle.easy, stop, nullptr);
        if (code != CURLE_OK) throw std::runtime_error(handle.refused ? kLocalAddress : curl_easy_strerror(code));
        const long status = response_code(handle.easy);
        if (status >= 300) throw HttpStatusError(status);
        return std::move(body.text);
    }

    static constexpr const char* kProtocols = "http,https,ftp,ftps,sftp,scp";

    // Where to remember the keys of SSH servers. A server is trusted at the
    // first contact and refused if its key is another one later, before any
    // password is sent. Call this before the first download.
    static void set_known_hosts(const std::filesystem::path& file) { known_hosts() = file.string(); }

    // Who may download from this server's own network, by user id; everyone
    // until this is set. Call it before the first download.
    static void set_local_access(std::function<bool(const std::string&)> allowed) { local_access() = std::move(allowed); }
    static bool may_use_local(const std::string& user_id) { return !local_access() || local_access()(user_id); }

    struct Result
    {
        std::string suggested_name;  // From Content-Disposition, unsanitised
        std::string effective_url;
    };

    // Download to `part`, continuing from its current length when the server
    // confirms the content is unchanged. Retries transient errors. `offset`
    // is added to progress, for transfers made of several files.
    static Result download(const HttpRequest& request, const std::filesystem::path& part,
                           DownloadControl& control, std::int64_t offset = 0)
    {
        int failures = 0;
        while (true)
        {
            Sink sink(request.url, part, control, offset);
            const auto before = sink.position;
            const auto code = attempt(request, sink, control);
            if (code == CURLE_OK && sink.status < 400 && sink.error.empty())
            {
                sink.finish();
                return {sink.suggested_name, sink.effective_url};
            }
            if (!sink.error.empty()) throw std::runtime_error(sink.error);

            const bool transient_status = sink.status == 408 || sink.status == 429 || sink.status >= 500;
            if (sink.status == 416 && before > 0)
            {
                // Our partial data does not match what the server has now.
                std::filesystem::resize_file(part, 0);
            }
            else if (sink.status >= 400 && !transient_status) throw HttpStatusError(sink.status);
            else if (code == CURLE_PEER_FAILED_VERIFICATION && is_ssh(request.url))
                throw std::runtime_error("The server's SSH key has changed. Someone may be intercepting the connection. "
                                         "If the change is genuine, remove the old key from " + known_hosts());
            else if (sink.status < 400 && !transient(code)) throw std::runtime_error(curl_easy_strerror(code));

            if (sink.position > before) failures = 0;
            if (++failures > kMaxFailures)
            {
                if (sink.status >= 400) throw HttpStatusError(sink.status);
                throw std::runtime_error(std::string("Network error: ") + curl_easy_strerror(code));
            }
            wait(std::chrono::seconds(1 << (failures - 1)), control.stop);
        }
    }

    static void wait(std::chrono::milliseconds duration, std::atomic<bool>& stop)
    {
        const auto until = std::chrono::steady_clock::now() + duration;
        while (std::chrono::steady_clock::now() < until)
        {
            if (stop) throw DownloadStopped();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

private:
    static constexpr int kMaxFailures = 5;
    static constexpr const char* kLocalAddress = "This address is on the server's own network. Only administrators can download from there";

    static std::function<bool(const std::string&)>& local_access()
    {
        static std::function<bool(const std::string&)> allowed;
        return allowed;
    }

    static std::string& known_hosts()
    {
        static std::string file;
        return file;
    }

    static bool is_ssh(const std::string& url) { return url.starts_with("sftp:") || url.starts_with("scp:"); }

    static int check_host_key(CURL*, const curl_khkey*, const curl_khkey*, curl_khmatch match, void*)
    {
        return match == CURLKHMATCH_OK ? CURLKHSTAT_FINE
             : match == CURLKHMATCH_MISSING ? CURLKHSTAT_FINE_ADD_TO_FILE : CURLKHSTAT_REJECT;
    }

    struct Handle
    {
        CURL* easy;
        curl_slist* headers{};
        bool refused{false};

        explicit Handle(const HttpRequest& request)
        {
            static std::once_flag once;
            std::call_once(once, [] { curl_global_init(CURL_GLOBAL_ALL); });
            easy = curl_easy_init();
            if (!easy) throw std::runtime_error("Cannot initialise curl");
            curl_easy_setopt(easy, CURLOPT_URL, request.url.c_str());
            // Fails if curl was built without one of them; it would then allow all it knows.
            if (curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, kProtocols) != CURLE_OK)
            {
                curl_easy_cleanup(easy);
                throw std::runtime_error("This build of curl lacks a needed protocol");
            }
            // Never sign in elsewhere with keys that belong to this server's own account.
            curl_easy_setopt(easy, CURLOPT_SSH_AUTH_TYPES, static_cast<long>(CURLSSH_AUTH_PASSWORD | CURLSSH_AUTH_KEYBOARD));
            if (!known_hosts().empty())
            {
                curl_easy_setopt(easy, CURLOPT_SSH_KNOWNHOSTS, known_hosts().c_str());
                curl_easy_setopt(easy, CURLOPT_SSH_KEYFUNCTION, check_host_key);
            }
            curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, "http,https,ftp,ftps");
            curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(easy, CURLOPT_MAXREDIRS, 10L);
            curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 30L);
            curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 1L);
            curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, 60L);
            curl_easy_setopt(easy, CURLOPT_USERAGENT, request.user_agent.c_str());
            if (request.ipv4_only) curl_easy_setopt(easy, CURLOPT_IPRESOLVE, static_cast<long>(CURL_IPRESOLVE_V4));
            for (const auto& header : request.headers) headers = curl_slist_append(headers, header.c_str());
            if (!request.cookies.empty()) curl_easy_setopt(easy, CURLOPT_COOKIEFILE, "");
            for (const auto& cookie : request.cookies) curl_easy_setopt(easy, CURLOPT_COOKIELIST, cookie.c_str());
            if (!request.post_body.empty())
            {
                curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(request.post_body.size()));
                curl_easy_setopt(easy, CURLOPT_POSTFIELDS, request.post_body.c_str());
            }
            curl_easy_setopt(easy, CURLOPT_HTTPHEADER, headers);
            if (!request.network_interface.empty())
            {
                in_addr address{};
                const bool is_address = ::inet_pton(AF_INET, request.network_interface.c_str(), &address) == 1;
                curl_easy_setopt(easy, CURLOPT_INTERFACE, ((is_address ? "host!" : "if!") + request.network_interface).c_str());
            }
            // Checked for every connection, so that neither a redirect nor a
            // name that changes its address leads elsewhere.
            if (request.public_only && request.socks_proxy.empty())
            {
                curl_easy_setopt(easy, CURLOPT_PROXY, "");  // One from the environment would hide the address
                curl_easy_setopt(easy, CURLOPT_OPENSOCKETDATA, &refused);
                curl_easy_setopt(easy, CURLOPT_OPENSOCKETFUNCTION, +[](void* user, curlsocktype, curl_sockaddr* address) -> curl_socket_t {
                    if (is_public_address(&address->addr)) return ::socket(address->family, address->socktype | SOCK_CLOEXEC, address->protocol);
                    *static_cast<bool*>(user) = true;
                    return CURL_SOCKET_BAD;
                });
            }
            if (!request.socks_proxy.empty())
            {
                curl_easy_setopt(easy, CURLOPT_PROXY, ("socks5h://" + request.socks_proxy).c_str());
                curl_easy_setopt(easy, CURLOPT_NOPROXY, "");
                if (!request.socks_user.empty())
                {
                    curl_easy_setopt(easy, CURLOPT_PROXYUSERNAME, request.socks_user.c_str());
                    curl_easy_setopt(easy, CURLOPT_PROXYPASSWORD, request.socks_password.c_str());
                }
            }
        }
        ~Handle()
        {
            curl_easy_cleanup(easy);
            curl_slist_free_all(headers);
        }
        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;
    };

    static long response_code(CURL* easy)
    {
        long status = 0;
        curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
        return status;
    }

    // Like curl_easy_perform, but notices a stop request within 100 ms and
    // picks up rate limit changes while running.
    static CURLcode perform(CURL* easy, std::atomic<bool>& stop, std::atomic<std::int64_t>* rate_limit)
    {
        std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)> multi(curl_multi_init(), curl_multi_cleanup);
        if (!multi || curl_multi_add_handle(multi.get(), easy) != CURLM_OK) return CURLE_FAILED_INIT;
        std::int64_t applied = 0;
        CURLcode result = CURLE_OK;
        for (int running = 1; running;)
        {
            if (stop)
            {
                curl_multi_remove_handle(multi.get(), easy);
                throw DownloadStopped();
            }
            if (rate_limit && rate_limit->load() != applied)
            {
                applied = rate_limit->load();
                curl_easy_setopt(easy, CURLOPT_MAX_RECV_SPEED_LARGE, static_cast<curl_off_t>(applied));
            }
            if (curl_multi_perform(multi.get(), &running) != CURLM_OK) { result = CURLE_FAILED_INIT; break; }
            if (running) curl_multi_poll(multi.get(), nullptr, 0, 100, nullptr);
        }
        int remaining = 0;
        while (const CURLMsg* message = curl_multi_info_read(multi.get(), &remaining))
            if (message->msg == CURLMSG_DONE) result = message->data.result;
        curl_multi_remove_handle(multi.get(), easy);
        return result;
    }

    // The partial file, with a sidecar recording which version of the remote
    // content it holds so that a changed file is never spliced together.
    struct Sink
    {
        std::filesystem::path part, meta;
        DownloadControl& control;
        std::int64_t offset;
        std::int64_t position{0};
        bool http;
        int file{-1};
        bool started{false};
        long status{0};
        CURL* easy{};
        std::string validator, known_validator, content_range, suggested_name, effective_url, error;

        Sink(const std::string& url, const std::filesystem::path& path, DownloadControl& progress,
             std::int64_t base)
            : part(path), meta(path.string() + ".meta"), control(progress), offset(base),
              http(url.starts_with("http"))
        {
            file = ::open(part.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0644);
            if (file < 0) throw std::runtime_error("Cannot write to " + part.parent_path().string() + ": " + std::strerror(errno));
            struct stat info{};
            if (::fstat(file, &info) == 0) position = info.st_size;
            std::ifstream saved(meta);
            std::getline(saved, known_validator);
            // Without a validator there is no way to tell the content is unchanged.
            if (http && known_validator.empty()) position = 0;
            if (url.starts_with("scp:")) position = 0;  // SCP always sends the whole file
            control.downloaded = offset + position;
        }
        ~Sink() { if (file >= 0) ::close(file); }
        Sink(const Sink&) = delete;
        Sink& operator=(const Sink&) = delete;

        bool begin()
        {
            if (started) return true;
            started = true;
            status = response_code(easy);
            if (http && status >= 300) return true;
            if (http && status == 206)
            {
                if (!content_range.starts_with("bytes " + std::to_string(position) + "-"))
                {
                    error = "Server returned the wrong part of the file";
                    return false;
                }
            }
            else if (http) position = 0;  // The whole file is being sent
            if (::ftruncate(file, position) != 0 || ::lseek(file, position, SEEK_SET) < 0)
                return fail();
            if (http && validator != known_validator)
                std::ofstream(meta, std::ios::trunc) << validator << '\n';
            curl_off_t remaining = -1;
            curl_easy_getinfo(easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &remaining);
            if (remaining >= 0 && control.total < offset + position + remaining)
                control.total = offset + position + remaining;
            control.downloaded = offset + position;
            return true;
        }

        bool write(const char* data, std::size_t size)
        {
            if (!begin()) return false;
            if (http && status >= 300) return true;  // Discard error pages
            while (size > 0)
            {
                const auto written = ::write(file, data, size);
                if (written < 0 && errno == EINTR) continue;
                if (written <= 0) return fail();
                data += written;
                size -= static_cast<std::size_t>(written);
                position += written;
                control.downloaded = offset + position;
            }
            return true;
        }

        bool fail()
        {
            error = "Cannot write file: " + std::string(std::strerror(errno));
            return false;
        }

        void header(std::string_view line)
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.remove_suffix(1);
            if (line.starts_with("HTTP/"))  // A redirect starts a new set of headers
            {
                validator.clear(); content_range.clear(); suggested_name.clear();
                return;
            }
            const auto colon = line.find(':');
            if (colon == std::string_view::npos) return;
            std::string name(line.substr(0, colon));
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
            auto value = line.substr(colon + 1);
            value.remove_prefix(std::min(value.find_first_not_of(' '), value.size()));
            // Weak ETags do not promise byte equality, so they cannot validate a range.
            if (name == "etag" && !value.starts_with("W/")) validator = value;
            else if (name == "last-modified" && validator.empty()) validator = value;
            else if (name == "content-range") content_range = value;
            else if (name == "content-disposition") suggested_name = disposition_name(std::string(value));
        }

        void finish()
        {
            begin();  // An empty file never reaches write()
            if (control.total < control.downloaded) control.total = control.downloaded.load();
            if (::fsync(file) != 0 && errno != EINVAL) throw std::runtime_error("Cannot write file: " + std::string(std::strerror(errno)));
            std::error_code ignored;
            std::filesystem::remove(meta, ignored);
        }
    };

    static CURLcode attempt(const HttpRequest& request, Sink& sink, DownloadControl& control)
    {
        HttpRequest ranged = request;
        const bool resuming = sink.position > 0;
        if (sink.http && resuming)
        {
            ranged.headers.push_back("Range: bytes=" + std::to_string(sink.position) + "-");
            ranged.headers.push_back("If-Range: " + sink.known_validator);
        }
        Handle handle(ranged);
        sink.easy = handle.easy;
        if (!sink.http && resuming)
            curl_easy_setopt(handle.easy, CURLOPT_RESUME_FROM_LARGE, static_cast<curl_off_t>(sink.position));
        curl_easy_setopt(handle.easy, CURLOPT_WRITEDATA, &sink);
        curl_easy_setopt(handle.easy, CURLOPT_WRITEFUNCTION,
            +[](char* data, std::size_t size, std::size_t count, void* user) -> std::size_t {
                return static_cast<Sink*>(user)->write(data, size * count) ? size * count : 0;
            });
        if (sink.http)
        {
            curl_easy_setopt(handle.easy, CURLOPT_HEADERDATA, &sink);
            curl_easy_setopt(handle.easy, CURLOPT_HEADERFUNCTION,
                +[](char* data, std::size_t size, std::size_t count, void* user) -> std::size_t {
                    static_cast<Sink*>(user)->header({data, size * count});
                    return size * count;
                });
        }
        const auto code = perform(handle.easy, control.stop, &control.rate_limit);
        if (code != CURLE_OK && handle.refused) sink.error = kLocalAddress;
        sink.status = sink.http ? response_code(handle.easy) : 0;
        char* url = nullptr;
        if (curl_easy_getinfo(handle.easy, CURLINFO_EFFECTIVE_URL, &url) == CURLE_OK && url) sink.effective_url = url;
        if (code == CURLE_OK && sink.status < 300 && !sink.begin()) return CURLE_WRITE_ERROR;
        return code;
    }

    static bool transient(CURLcode code)
    {
        switch (code)
        {
            case CURLE_COULDNT_RESOLVE_HOST:
            case CURLE_COULDNT_CONNECT:
            case CURLE_OPERATION_TIMEDOUT:
            case CURLE_PARTIAL_FILE:
            case CURLE_GOT_NOTHING:
            case CURLE_SEND_ERROR:
            case CURLE_RECV_ERROR:
            case CURLE_HTTP2:
            case CURLE_HTTP2_STREAM:
            case CURLE_SSL_CONNECT_ERROR:
            case CURLE_SSH:
                return true;
            default:
                return false;
        }
    }

    static std::string disposition_name(const std::string& value)
    {
        std::string lower = value;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
        if (const auto extended = lower.find("filename*="); extended != std::string::npos)
        {
            auto encoded = value.substr(extended + 10, value.find(';', extended) - extended - 10);
            if (const auto quote = encoded.rfind('\''); quote != std::string::npos)
                return percent_decode(encoded.substr(quote + 1));
        }
        const auto plain = lower.find("filename=");
        if (plain == std::string::npos) return {};
        auto name = value.substr(plain + 9);
        if (name.starts_with('"')) return name.substr(1, name.find('"', 1) - 1);
        return name.substr(0, name.find(';'));
    }
};

} // namespace tf::infrastructure
