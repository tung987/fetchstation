#pragma once

#include "../../application/transfer_source.hpp"
#include "../../application/usenet_engine.hpp"
#include "usenet_protocol.hpp"
#include "usenet_unpacker.hpp"
#include "worker_engine.hpp"

#include <condition_variable>
#include <deque>
#include <regex>
#include <sstream>

namespace tf::infrastructure::engines
{

struct UsenetOptions
{
    usenet::Server server;
    bool unpack{true};
};

// Downloads what an NZB file lists from a news server, repairs it with its
// PAR2 files if needed, and unpacks it. The result is a folder with the name
// of the NZB file.
class UsenetEngine final : public WorkerEngine<tf::application::UsenetEngine>
{
public:
    explicit UsenetEngine(tf::application::EventBus& event_bus, UsenetOptions options = {})
        : WorkerEngine(event_bus), options_(std::move(options)) {}
    ~UsenetEngine() override { stop_all(); }

    void configure(UsenetOptions options)
    {
        std::lock_guard lock(pool_mutex_);
        if (!(options.server == options_.server)) { idle_.clear(); ++generation_; worked_ = {}; }
        options_ = std::move(options);
    }

    void poll() override
    {
        WorkerEngine::poll();
        // Servers limit the connections of an account, so do not keep them for nothing.
        std::lock_guard lock(pool_mutex_);
        std::erase_if(idle_, [](const auto& item) { return Clock::now() - item.since > std::chrono::seconds(20); });
    }

protected:
    void run(Job& job) override
    {
        if (options().server.host.empty())
            throw std::runtime_error("No Usenet server is set up. An administrator can do this under Settings, Usenet");
        std::string title;
        auto nzb = load(job, title);
        if (const auto start = title.find("{{"), end = title.rfind("}}"); start != std::string::npos && end != std::string::npos && end > start)
        {
            // A common way to pass on the password: "name{{password}}"
            if (nzb.password.empty()) nzb.password = title.substr(start + 2, end - start - 2);
            title.erase(start, end + 2 - start);
        }
        if (title.empty() || title == "download") title = nzb.title;
        if (title.empty()) title = std::filesystem::path(nzb.files.front().name).stem().string();
        title = safe_filename(title);

        Work work(job, std::move(nzb), partial_path(job.transfer, "usenet"), partial_path(job.transfer, "parts"));
        try { fetch(work, false); }
        catch (...)
        {
            if (job.control.downloaded == 0) work.discard();
            throw;
        }
        if (!work.repaired) mend(work);

        if (options().unpack)
        {
            job.set_state("unpacking");
            const auto problem = usenet::unpack(work.folder, work.scratch, work.nzb.password, job.control.stop);
            if (!problem.empty()) std::ofstream(work.folder / "Not unpacked.txt") << problem;
        }
        finish_folder(job, work, title);
    }

private:
    using Clock = std::chrono::steady_clock;
    static constexpr int kMaxFailures = 6;

    // A download on disk. Pieces go straight to their place in numbered files,
    // which get their names when all have arrived. A log of what is done lets
    // the download continue after a pause or a restart.
    struct Work
    {
        Job& job;
        usenet::Nzb nzb;
        const std::filesystem::path root, folder, pieces_folder, scratch, log_path;
        std::vector<bool> spare;               // Recovery data that is only fetched if needed
        std::vector<std::vector<bool>> done;
        std::vector<std::string> names;
        bool finished[2]{false, false};
        bool repaired{false};
        std::atomic<std::int64_t> missing{0};
        std::int64_t pieces{0};
        std::mutex mutex;

        Work(Job& owner, usenet::Nzb list, std::filesystem::path place, std::filesystem::path log)
            : job(owner), nzb(std::move(list)), root(std::move(place)), folder(root / "files"), pieces_folder(root / "pieces"),
              scratch(root / "unpacked"), log_path(std::move(log)), names(nzb.files.size())
        {
            std::filesystem::create_directories(folder);
            std::filesystem::create_directories(pieces_folder);
            static const std::regex volume(R"(\.vol\d+[+-]\d+\.par2$)", std::regex::icase);
            std::int64_t total = 0, have = 0;
            bool everything_spare = true;
            for (const auto& file : nzb.files)
            {
                spare.push_back(std::regex_search(file.name, volume));
                everything_spare = everything_spare && spare.back();
                done.emplace_back(file.segments.size(), false);
            }
            if (everything_spare) std::fill(spare.begin(), spare.end(), false);

            std::ifstream saved(log_path);
            for (std::string line; std::getline(saved, line);)
            {
                std::istringstream fields(line);
                std::string kind;
                std::size_t file = 0, segment = 0;
                fields >> kind >> file;
                if (kind == "finished" && file < 2) finished[file] = true;
                else if (kind == "repaired") repaired = true;
                else if (file >= done.size()) continue;
                else if (kind == "piece" && fields >> segment && segment < done[file].size()) done[file][segment] = true;
                else if (kind == "name") { fields.get(); std::getline(fields, names[file]); names[file] = safe_filename(names[file]); }
                else if (kind == "lost" && fields >> segment) missing = static_cast<std::int64_t>(segment);
            }
            for (std::size_t i = 0; i < done.size(); ++i)
                for (std::size_t j = 0; j < done[i].size(); ++j)
                {
                    if (!spare[i]) ++pieces;
                    if (!spare[i] || finished[1]) total += nzb.files[i].segments[j].bytes;
                    if (done[i][j]) have += nzb.files[i].segments[j].bytes;
                }
            job.control.total = std::max(total, have);
            job.control.downloaded = have;
            log_.open(log_path, std::ios::app);
        }

        bool has_spare() const { return !finished[1] && std::find(spare.begin(), spare.end(), true) != spare.end(); }
        void note(const std::string& line) { log_ << line << std::endl; }

        void store(std::size_t file, std::size_t segment, const usenet::Article& article)
        {
            const auto path = pieces_folder / std::to_string(file);
            const int target = ::open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0644);
            bool written = target >= 0;
            for (std::size_t at = 0; written && at < article.data.size();)
            {
                const auto count = ::pwrite(target, article.data.data() + at, article.data.size() - at, static_cast<off_t>(article.offset + at));
                if (count > 0) at += static_cast<std::size_t>(count);
                else if (count == 0 || errno != EINTR) written = false;
            }
            const auto reason = std::string(std::strerror(errno));
            if (target >= 0) ::close(target);
            if (!written) throw StorageError("Cannot write file: " + reason);
            std::lock_guard lock(mutex);
            if (names[file].empty() && !article.name.empty())
            {
                names[file] = article.name;
                note("name " + std::to_string(file) + " " + names[file]);
            }
            done[file][segment] = true;
            note("piece " + std::to_string(file) + " " + std::to_string(segment));
            job.control.downloaded += nzb.files[file].segments[segment].bytes;
        }

        // Give the arrived files their names.
        void place()
        {
            for (std::size_t i = 0; i < names.size(); ++i)
            {
                const auto from = pieces_folder / std::to_string(i);
                if (!std::filesystem::exists(from)) continue;
                const auto name = !names[i].empty() ? names[i] : !nzb.files[i].name.empty() ? nzb.files[i].name : "file " + std::to_string(i + 1);
                auto target = folder / name;
                for (int number = 1; std::filesystem::exists(target); ++number)
                    target = folder / (std::filesystem::path(name).stem().string() + " (" + std::to_string(number) + ")" + std::filesystem::path(name).extension().string());
                std::filesystem::rename(from, target);
            }
        }

        void discard()
        {
            log_.close();
            std::error_code ignored;
            std::filesystem::remove_all(root, ignored);
            std::filesystem::remove(log_path, ignored);
        }

    private:
        std::ofstream log_;
    };

    struct StorageError : std::runtime_error { using std::runtime_error::runtime_error; };

    UsenetOptions options()
    {
        std::lock_guard lock(pool_mutex_);
        return options_;
    }

    usenet::Nzb load(Job& job, std::string& title)
    {
        std::filesystem::path path(job.transfer.source);
        title = tf::application::nzb_title(job.transfer.source);
        const bool remote = tf::application::is_remote_source(job.transfer.source);
        if (remote)
        {
            path = partial_path(job.transfer, "nzb");
            const auto name_path = partial_path(job.transfer, "nzbname");
            std::error_code error;
            if (!std::filesystem::exists(name_path, error))  // Indexers count every request
            {
                HttpRequest request;
                request.url = job.transfer.source;
                request.public_only = !HttpClient::may_use_local(job.transfer.owner_user_id);
                const auto part = partial_path(job.transfer, "nzbpart");
                const auto result = HttpClient::download(request, part, job.control);
                job.control.downloaded = job.control.total = 0;
                std::filesystem::rename(part, path);
                std::ofstream(name_path) << (result.suggested_name.ends_with(".nzb") ? result.suggested_name
                    : job.transfer.source.substr(0, job.transfer.source.find_first_of("?&#")).ends_with(".nzb")
                        ? percent_decode(job.transfer.source.substr(0, job.transfer.source.find_first_of("?&#"))) : "");
            }
            std::ifstream saved(name_path);
            title = tf::application::nzb_title(std::string{std::istreambuf_iterator<char>(saved), std::istreambuf_iterator<char>()});
        }
        std::error_code error;
        const auto size = std::filesystem::file_size(path, error);
        if (error) throw std::runtime_error("The NZB file is no longer there");
        try
        {
            if (size > 256 * 1024 * 1024) throw std::runtime_error("This is not an NZB file");
            std::ifstream file(path, std::ios::binary);
            return usenet::parse_nzb(std::string{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()});
        }
        catch (const std::exception&)
        {
            // Such as a page that says the limit of the day is reached: ask again at a retry.
            if (remote) for (const auto* suffix : {"nzb", "nzbname"}) std::filesystem::remove(partial_path(job.transfer, suffix), error);
            throw;
        }
    }

    // Check the files and repair them, fetching the recovery data only if needed.
    void mend(Work& work)
    {
        auto& job = work.job;
        job.set_state("checking");
        auto result = usenet::repair(work.folder, job.control.stop);
        if (work.has_spare() && (result == usenet::Repair::Damaged || (result == usenet::Repair::NothingToCheck && work.missing > 0)))
        {
            const auto missing = work.missing.load();
            fetch(work, true);
            work.missing = missing;  // Holes in the recovery data itself are no loss
            job.set_state("repairing");
            result = usenet::repair(work.folder, job.control.stop);
        }
        if (result == usenet::Repair::NoProgram && work.missing > 0)
            throw std::runtime_error("The download is damaged, and the program par2, which can repair it, is not installed on the server");
        if (result == usenet::Repair::Damaged || (work.missing > 0 && result != usenet::Repair::Fine))
        {
            // Of no use to anyone. A retry starts again, perhaps at another server.
            work.discard();
            throw std::runtime_error(work.missing == 0 ? "The download is damaged and cannot be repaired"
                : std::to_string(work.missing) + " of " + std::to_string(work.pieces) +
                  " pieces are no longer on the server, and the rest is not enough to repair the download");
        }
        work.note("repaired 0");
        work.repaired = true;
    }

    // Download all files, or the recovery data that was left out before.
    void fetch(Work& work, bool spare)
    {
        if (!work.finished[spare])
        {
            struct Piece { std::size_t file, segment; };
            std::deque<Piece> waiting;
            for (std::size_t i = 0; i < work.done.size(); ++i)
                for (std::size_t j = 0; j < work.done[i].size(); ++j)
                {
                    if (work.spare[i] != spare) continue;
                    if (spare) work.job.control.total += work.nzb.files[i].segments[j].bytes;
                    if (!work.done[i][j]) waiting.push_back({i, j});
                }
            if (!spare) work.missing = 0;
            auto& stop = work.job.control.stop;
            std::mutex mutex;
            std::exception_ptr failure;
            std::atomic<bool> give_up{false};
            Clock::time_point next_free = Clock::now();
            const auto worker = [&] {
                try
                {
                    while (!give_up)
                    {
                        Piece piece;
                        {
                            std::lock_guard lock(mutex);
                            if (waiting.empty()) return;
                            piece = waiting.front();
                            waiting.pop_front();
                        }
                        const auto& segment = work.nzb.files[piece.file].segments[piece.segment];
                        if (const auto limit = work.job.control.rate_limit.load(); limit > 0)
                        {
                            Clock::time_point start;
                            {
                                std::lock_guard lock(mutex);
                                start = std::max(next_free, Clock::now());
                                next_free = start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(static_cast<double>(segment.bytes) / limit));
                            }
                            while (Clock::now() < start && !give_up)
                                HttpClient::wait(std::chrono::milliseconds(std::min<std::int64_t>(200, std::chrono::duration_cast<std::chrono::milliseconds>(start - Clock::now()).count() + 1)), stop);
                        }
                        if (const auto article = get(segment.id, stop, give_up, work.job)) work.store(piece.file, piece.segment, *article);
                        else ++work.missing;
                    }
                }
                catch (...)
                {
                    std::lock_guard lock(mutex);
                    if (!failure) failure = std::current_exception();
                    give_up = true;
                }
            };
            work.job.set_state(spare ? "downloading repair data" : "downloading");
            std::vector<std::thread> threads;
            const auto count = std::min<std::size_t>(waiting.size(), static_cast<std::size_t>(std::max(1, options().server.connections)));
            for (std::size_t i = 0; i < count; ++i) threads.emplace_back(worker);
            for (auto& thread : threads) thread.join();
            work.job.peers = 0;
            if (failure) std::rethrow_exception(failure);
            if (!spare) work.note("lost 0 " + std::to_string(work.missing));
            work.note(spare ? "finished 1" : "finished 0");
            work.finished[spare] = true;
        }
        // Also after a restart, in case it stopped just before this.
        work.place();
    }

    // One decoded article, or nothing if the server has no good copy.
    std::optional<usenet::Article> get(const std::string& id, std::atomic<bool>& stop, std::atomic<bool>& give_up, Job& job)
    {
        int damaged = 0;
        for (int failures = 0;;)
        {
            std::string reason;
            bool refused = false;
            try
            {
                auto connection = acquire(stop, give_up);
                if (!connection) throw DownloadStopped();
                const Counting counting(job.peers);
                const auto text = connection->body(id, stop);
                release(std::move(connection));
                if (!text) return std::nullopt;
                if (auto article = usenet::decode_yenc(*text)) return article;
                if (++damaged >= 2) return std::nullopt;
                continue;
            }
            catch (const DownloadStopped&) { throw; }
            catch (const usenet::Refused& error) { reason = error.what(); refused = true; }
            catch (const std::exception& error) { reason = error.what(); }
            // Too many connections is no problem while others work, or did just now.
            if (refused && works()) { HttpClient::wait(std::chrono::seconds(1), stop); continue; }
            if (refused && failures >= 1) throw std::runtime_error("The Usenet server refused the sign-in: " + reason);
            if (++failures >= kMaxFailures) throw std::runtime_error("Cannot download from the Usenet server: " + reason);
            HttpClient::wait(std::chrono::seconds(std::min(1 << failures, 15)), stop);
        }
    }

    struct Counting
    {
        std::atomic<int>& value;
        explicit Counting(std::atomic<int>& counter) : value(counter) { ++value; }
        ~Counting() { --value; }
    };

    // Connections are shared by all transfers, because the server counts them
    // per account.
    struct Pooled
    {
        UsenetEngine* engine;
        int generation;
        std::unique_ptr<usenet::Connection> connection;
        ~Pooled()
        {
            if (!engine) return;  // Given back
            std::lock_guard lock(engine->pool_mutex_);
            --engine->open_;
            if (connection) --engine->working_;
            engine->pool_changed_.notify_one();
        }
        std::optional<std::string> body(const std::string& id, std::atomic<bool>& stop) { return connection->body(id, stop); }
    };
    struct Idle { std::unique_ptr<usenet::Connection> connection; Clock::time_point since; };

    bool works()
    {
        std::lock_guard lock(pool_mutex_);
        return working_ > 0 || (worked_ != Clock::time_point{} && Clock::now() - worked_ < std::chrono::minutes(1));
    }

    std::unique_ptr<Pooled> acquire(std::atomic<bool>& stop, std::atomic<bool>& give_up)
    {
        std::unique_ptr<Pooled> result;
        usenet::Server server;
        {
            std::unique_lock lock(pool_mutex_);
            while (open_ >= std::max(1, options_.server.connections))
            {
                if (stop || give_up) return nullptr;
                pool_changed_.wait_for(lock, std::chrono::milliseconds(100));
            }
            ++open_;
            result.reset(new Pooled{this, generation_, nullptr});
            server = options_.server;
            if (!idle_.empty())
            {
                result->connection = std::move(idle_.back().connection);
                idle_.pop_back();
                ++working_;
                return result;
            }
        }
        auto connection = std::make_unique<usenet::Connection>(server, stop);
        std::lock_guard lock(pool_mutex_);
        result->connection = std::move(connection);
        ++working_;
        return result;
    }

    void release(std::unique_ptr<Pooled> used)
    {
        std::lock_guard lock(pool_mutex_);
        if (used->generation == generation_) idle_.push_back({std::move(used->connection), worked_ = Clock::now()});
        else used->connection.reset();
        --working_;
        --open_;
        pool_changed_.notify_one();
        used->engine = nullptr;
    }

    static void finish_folder(Job& job, Work& work, const std::string& title)
    {
        namespace fs = std::filesystem;
        std::int64_t size = 0;
        for (const auto& entry : fs::recursive_directory_iterator(work.folder)) if (entry.is_regular_file()) size += static_cast<std::int64_t>(entry.file_size());
        for (int number = 0; number < 10000; ++number)
        {
            const auto target = directory_of(job.transfer) / (number == 0 ? title : title + " (" + std::to_string(number) + ")");
            // Making the folder first reserves the name; the move then replaces it.
            if (::mkdir(target.c_str(), 0755) != 0)
            {
                if (errno == EEXIST) continue;
                throw std::runtime_error("Cannot save " + target.string() + ": " + std::strerror(errno));
            }
            fs::rename(work.folder, target);
            work.discard();
            std::error_code ignored;
            for (const auto* suffix : {"nzb", "nzbname"}) fs::remove(partial_path(job.transfer, suffix), ignored);
            job.control.total = job.control.downloaded = size;
            std::lock_guard lock(job.mutex);
            job.output = target.string();
            return;
        }
        throw std::runtime_error("Too many folders named " + title);
    }

    UsenetOptions options_;
    std::mutex pool_mutex_;
    std::condition_variable pool_changed_;
    std::vector<Idle> idle_;
    Clock::time_point worked_{};  // When the server last answered with an article
    int open_{0}, working_{0}, generation_{0};
};

} // namespace tf::infrastructure::engines
