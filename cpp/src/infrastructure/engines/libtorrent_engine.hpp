#pragma once

#include "../../application/bittorrent_engine.hpp"
#include "../../application/event_bus.hpp"
#include "../http_client.hpp"

#include <libtorrent/add_torrent_params.hpp>
#include <libtorrent/alert_types.hpp>
#include <libtorrent/extensions.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/read_resume_data.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/settings_pack.hpp>
#include <libtorrent/torrent_handle.hpp>
#include <libtorrent/torrent_info.hpp>
#include <libtorrent/torrent_status.hpp>
#include <libtorrent/write_resume_data.hpp>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace tf::infrastructure::engines
{

// The connection that torrents use instead of the normal one.
struct TorrentNetwork
{
    std::string network_interface;  // Name or IPv4 address, such as that of a VPN
    std::string proxy_host;         // SOCKS5
    int proxy_port{0};
    std::string proxy_user, proxy_password;
    bool operator==(const TorrentNetwork&) const = default;
};

// Sources are magnet links, local .torrent files, or http(s) links to one.
//
// With a state directory, progress is saved there so that torrents continue
// after a restart without checking every piece again.
class LibTorrentEngine final : public tf::application::BitTorrentEngine
{
public:
    explicit LibTorrentEngine(tf::application::EventBus& event_bus,
                              std::filesystem::path state_directory = {}, TorrentNetwork network = {})
        : event_bus_(event_bus), state_directory_(std::move(state_directory)), network_(std::move(network))
    {
        libtorrent::settings_pack settings;
        settings.set_int(libtorrent::settings_pack::alert_mask,
                         libtorrent::alert_category::status | libtorrent::alert_category::storage |
                         libtorrent::alert_category::error);
        settings.set_int(libtorrent::settings_pack::connections_limit, 500);
        // A magnet link is held for a moment when its file list arrives, which ends all
        // connections. With the usual 60 seconds, it then stands still for a minute.
        settings.set_int(libtorrent::settings_pack::min_reconnect_time, 10);
        apply_network(settings, network_);  // From the start, so that nothing leaves another way
        session_ = std::make_unique<libtorrent::session>(std::move(settings));
        if (!state_directory_.empty())
        {
            std::error_code ignored;
            std::filesystem::create_directories(state_directory_, ignored);
        }
    }

    // May be called at any time and from any thread. Existing connections are
    // closed, because they use the old way.
    void configure_network(const TorrentNetwork& network)
    {
        std::lock_guard lock(network_mutex_);
        if (network == network_) return;
        network_ = network;
        libtorrent::settings_pack settings;
        apply_network(settings, network);
        session_->pause();
        session_->apply_settings(std::move(settings));
        // Peers that failed the old way would only be tried again after minutes.
        // Resuming asks the trackers for them again.
        for (auto& torrent : session_->get_torrents()) torrent.clear_peers();
        session_->resume();
    }

    ~LibTorrentEngine() override
    {
        for (auto& [id, torrent] : torrents_) stop_fetch(torrent);
        session_->pause();
        for (auto& [id, torrent] : torrents_) request_save(torrent);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (saves_pending_ > 0 && std::chrono::steady_clock::now() < deadline)
        {
            session_->wait_for_alert(std::chrono::milliseconds(200));
            handle_alerts();
        }
    }

    void start(const tf::domain::Transfer& transfer) override
    {
        if (const auto it = torrents_.find(transfer.id); it != torrents_.end())
        {
            if (it->second.status == Status::Running || it->second.status == Status::Paused) return;
            remove(it->second, false);
            torrents_.erase(it);
        }
        auto& torrent = torrents_[transfer.id];
        torrent.transfer = transfer;
        // A completed transfer is only started again to continue seeding it.
        torrent.completed = transfer.status == Status::Completed;
        torrent.hold = std::make_shared<Hold>();
        try
        {
            const auto& source = transfer.source;
            if (auto saved = load_resume_data(transfer.id))
            {
                torrent.hold.reset();  // Passed before
                add(torrent, std::move(*saved));
            }
            else if (source.starts_with("magnet:")) add(torrent, libtorrent::parse_magnet_uri(source));
            else if (source.starts_with("http://") || source.starts_with("https://")) begin_fetch(torrent);
            else add(torrent, load_file(source));
        }
        catch (const std::exception& error) { torrent.pending_error = describe(error); }
        publish(transfer.id, Event::Started);
    }

    void pause(const std::string& id) override
    {
        auto* torrent = find(id);
        if (!torrent || torrent->status != Status::Running) return;
        torrent->status = Status::Paused;
        if (torrent->handle.is_valid())
        {
            if (!torrent->hold) torrent->handle.pause();  // Otherwise it stops by itself before any data
            request_save(*torrent);
        }
        publish(id, Event::Paused);
    }

    void resume(const std::string& id) override
    {
        auto* torrent = find(id);
        if (!torrent || torrent->status != Status::Paused) return;
        torrent->status = Status::Running;
        if (torrent->handle.is_valid() && !torrent->hold) torrent->handle.resume();
        publish(id, Event::Resumed);
    }

    void cancel(const std::string& id) override
    {
        auto* torrent = find(id);
        if (!torrent) return;
        remove(*torrent, false);
        torrent->status = Status::Failed;
        delete_state(id);
        publish(id, Event::Removed);
    }

    void forget(const tf::domain::Transfer& transfer) override
    {
        if (auto* torrent = find(transfer.id)) remove(*torrent, false);
        torrents_.erase(transfer.id);
        limits_.erase(transfer.id);
        delete_state(transfer.id);
    }

    std::string torrent_id(const tf::domain::Transfer& transfer) override
    {
        const auto text = [](const libtorrent::info_hash_t& hashes) {
            std::ostringstream result;
            if (hashes.has_v1()) result << hashes.v1;
            else if (hashes.has_v2()) result << hashes.v2;
            return result.str();
        };
        if (const auto* torrent = find(transfer.id); torrent && torrent->handle.is_valid()) return text(torrent->handle.info_hashes());
        try
        {
            const auto& source = transfer.source;
            if (source.starts_with("magnet:")) return text(libtorrent::parse_magnet_uri(source).info_hashes);
            if (!source.starts_with('/')) return {};
            const auto params = load_file(source);
            return text(params.ti ? params.ti->info_hashes() : params.info_hashes);
        }
        catch (const std::exception&) { return {}; }  // Starting it tells what is wrong
    }

    bool remove_data(const tf::domain::Transfer& transfer) override
    {
        if (!file_of_others(transfer).empty()) return false;
        auto* torrent = find(transfer.id);
        if (!torrent || !torrent->handle.is_valid())
        {
            // Not loaded, so load it paused to learn which files it owns.
            try
            {
                libtorrent::add_torrent_params params;
                if (auto saved = load_resume_data(transfer.id)) params = std::move(*saved);
                else if (transfer.source.ends_with(".torrent") && transfer.source.starts_with('/')) params = load_file(transfer.source);
                else return transfer.status != Status::Completed;  // Nothing was downloaded
                torrent = &torrents_[transfer.id];
                torrent->transfer = transfer;
                add(*torrent, std::move(params), true);
            }
            catch (const std::exception&) { torrents_.erase(transfer.id); return transfer.status != Status::Completed; }
        }
        // Without metadata, such as a magnet link still resolving, no files exist.
        remove(*torrent, true);
        torrents_.erase(transfer.id);
        delete_state(transfer.id);
        return true;
    }

    std::optional<tf::domain::TransferStatus> status(const std::string& id) override
    {
        const auto* torrent = find(id);
        return torrent ? std::optional(torrent->status) : std::nullopt;
    }

    std::optional<tf::domain::TransferStats> stats(const std::string& id) override
    {
        const auto* torrent = find(id);
        if (!torrent || torrent->status == Status::Failed) return std::nullopt;
        return torrent->stats;
    }

    std::string error(const std::string& id) override
    {
        const auto* torrent = find(id);
        return torrent ? torrent->error : "";
    }

    void set_limits(const std::string& id, const tf::domain::TransferLimits& limits) override
    {
        limits_[id] = limits;
        if (auto* torrent = find(id)) apply_limits(*torrent);
    }

    bool seeding(const std::string& id) override
    {
        const auto* torrent = find(id);
        return torrent && torrent->seeding;
    }

    void stop_seeding(const std::string& id) override
    {
        auto* torrent = find(id);
        if (!torrent || !torrent->seeding) return;
        torrent->seeding = false;
        // Keep the resume data: it records which files belong to the torrent.
        request_save(*torrent);
        if (torrent->handle.is_valid()) torrent->handle.pause();
        std::error_code ignored;
        if (!state_directory_.empty()) std::filesystem::remove(state_file(id, ".seeding"), ignored);
    }

    void release(const std::string& id) override
    {
        auto* torrent = find(id);
        if (!torrent || torrent->seeding || torrent->status != Status::Completed) return;
        remove(*torrent, false);
        torrents_.erase(id);
    }

    bool should_resume_seeding(const std::string& id) override
    {
        std::error_code ignored;
        return !state_directory_.empty() && std::filesystem::exists(state_file(id, ".seeding"), ignored);
    }

    std::vector<tf::application::TorrentFileEntry> files(const std::string& id) override
    {
        std::vector<tf::application::TorrentFileEntry> result;
        const auto* torrent = find(id);
        if (!torrent)
        {
            // Finished and unloaded; its saved state still lists the files.
            const auto saved = load_resume_data(id);
            if (!saved || !saved->ti) return result;
            const auto& storage = saved->ti->layout();
            const bool all = saved->have_pieces.all_set();
            // The share of the pieces with a part of the file that are there
            const auto progress = [&](libtorrent::file_index_t index) {
                if (all || storage.file_size(index) == 0) return 1.0;
                const auto first = storage.map_file(index, 0, 1).piece, last = storage.map_file(index, storage.file_size(index) - 1, 1).piece;
                int count = 0, found = 0;
                for (auto piece = first; piece <= last; ++piece, ++count)
                    if (static_cast<int>(piece) < saved->have_pieces.size() && saved->have_pieces[piece]) ++found;
                return static_cast<double>(found) / count;
            };
            for (const auto index : storage.file_range())
            {
                if (storage.pad_file_at(index)) continue;
                const auto position = static_cast<std::size_t>(static_cast<int>(index));
                const int priority = position < saved->file_priorities.size()
                    ? static_cast<int>(static_cast<std::uint8_t>(saved->file_priorities[position])) : 4;
                result.push_back({storage.file_path(index), storage.file_size(index), progress(index), priority});
            }
            return result;
        }
        const auto info = torrent->handle.is_valid() ? torrent->handle.torrent_file() : nullptr;
        if (!info) return result;
        const auto& storage = info->layout();
        const auto progress = torrent->handle.file_progress();
        const auto priorities = torrent->handle.get_file_priorities();
        for (int i = 0; i < storage.num_files(); ++i)
        {
            const auto index = libtorrent::file_index_t{i};
            const auto position = static_cast<std::size_t>(i);
            tf::application::TorrentFileEntry file;
            file.name = storage.file_path(index);
            file.size = storage.file_size(index);
            file.progress = file.size > 0 && position < progress.size()
                ? std::min(1.0, static_cast<double>(progress[position]) / file.size) : 0.0;
            file.priority = position < priorities.size()
                ? static_cast<int>(static_cast<std::uint8_t>(priorities[position])) : 4;
            result.push_back(std::move(file));
        }
        return result;
    }

    bool set_file_priority(const std::string& id, int file_index, int priority) override
    {
        const auto* torrent = find(id);
        if (!torrent || !torrent->handle.is_valid() || file_index < 0 ||
            (priority != 0 && priority != 4 && priority != 7)) return false;
        const auto info = torrent->handle.torrent_file();
        if (!info || file_index >= info->num_files()) return false;
        torrent->handle.file_priority(libtorrent::file_index_t{file_index},
                                      libtorrent::download_priority_t{static_cast<std::uint8_t>(priority)});
        return true;
    }

    std::vector<tf::application::TorrentPeer> hosts(const std::string& id) override
    {
        const auto* torrent = find(id);
        if (!torrent || !torrent->handle.is_valid()) return {};
        std::vector<libtorrent::peer_info> peers;
        torrent->handle.get_peer_info(peers);
        std::vector<tf::application::TorrentPeer> result;
        result.reserve(peers.size());
        for (const auto& peer : peers)
        {
            tf::application::TorrentPeer entry;
            entry.ip = peer.remote_endpoint().address().to_string();
            entry.client = peer.client;
            entry.download_rate = peer.down_speed;
            entry.upload_rate = peer.up_speed;
            entry.progress = peer.progress;
            entry.flags = std::to_string(static_cast<std::uint32_t>(peer.flags));
            result.push_back(std::move(entry));
        }
        return result;
    }

    tf::application::TorrentScrape scrape(const std::string& id) override
    {
        const auto* torrent = find(id);
        if (!torrent || !torrent->handle.is_valid()) return {};
        const auto status = torrent->handle.status();
        tf::application::TorrentScrape result;
        result.complete = std::max(0, status.num_complete);
        result.incomplete = std::max(0, status.num_incomplete);
        const auto trackers = torrent->handle.trackers();
        if (!trackers.empty()) result.tracker_url = trackers.front().url;
        return result;
    }

    void poll() override
    {
        handle_alerts();
        const auto now = std::chrono::steady_clock::now();
        const bool save_due = now - last_save_ >= std::chrono::minutes(1);
        if (save_due) last_save_ = now;
        for (auto& [id, torrent] : torrents_)
        {
            if (torrent.fetch && torrent.fetch->done) finish_fetch(torrent);
            if (torrent.status == Status::Running && !torrent.pending_error.empty())
            {
                fail(id, torrent, torrent.pending_error);
                continue;
            }
            if (!torrent.handle.is_valid() || torrent.status == Status::Failed) continue;
            update(id, torrent);
            if (save_due && torrent.handle.need_save_resume_data()) request_save(torrent);
        }
    }

    // Connect to a known peer directly, without waiting for a tracker.
    void connect_peer(const std::string& id, const std::string& address, std::uint16_t port)
    {
        if (auto* torrent = find(id); torrent && torrent->handle.is_valid())
            torrent->handle.connect_peer({libtorrent::make_address(address), port});
    }

    std::uint16_t listen_port() const { return session_->listen_port(); }

private:
    using Status = tf::domain::TransferStatus;
    using Event = tf::domain::TransferEventType;

    static void apply_network(libtorrent::settings_pack& settings, const TorrentNetwork& network)
    {
        using pack = libtorrent::settings_pack;
        const auto& interface = network.network_interface;
        settings.set_str(pack::listen_interfaces, interface.empty() ? "0.0.0.0:6881,[::]:6881" : interface + ":6881");
        settings.set_str(pack::outgoing_interfaces, interface);

        const bool proxy = !network.proxy_host.empty();
        settings.set_int(pack::proxy_type, !proxy ? pack::none : network.proxy_user.empty() ? pack::socks5 : pack::socks5_pw);
        settings.set_str(pack::proxy_hostname, network.proxy_host);
        settings.set_int(pack::proxy_port, network.proxy_port);
        settings.set_str(pack::proxy_username, network.proxy_user);
        settings.set_str(pack::proxy_password, network.proxy_password);
        settings.set_bool(pack::proxy_hostnames, true);
        settings.set_bool(pack::proxy_peer_connections, true);
        settings.set_bool(pack::proxy_tracker_connections, true);
        // These would go around the proxy.
        for (const auto option : {pack::enable_upnp, pack::enable_natpmp, pack::enable_lsd,
                                  pack::enable_incoming_tcp, pack::enable_incoming_utp})
            settings.set_bool(option, !proxy);
    }

    // A .torrent being downloaded from a web link
    struct Fetch
    {
        std::atomic<bool> stop{false}, done{false};
        std::string content, error;
        std::thread thread;
    };

    // Stops a new torrent when it has looked for its files, before it writes
    // any data. libtorrent would replace whatever has the same name.
    struct Hold final : libtorrent::torrent_plugin
    {
        libtorrent::torrent_handle handle;
        std::atomic<bool> reached{false};
        void on_files_checked() override  // Before it may use any connection
        {
            using State = libtorrent::torrent_status;
            const auto state = handle.status({}).state;
            // Also called when the torrent is added, before it has looked.
            if (reached || (state != State::downloading && state != State::finished && state != State::seeding)) return;
            handle.pause();
            reached = true;
        }
    };

    struct Torrent
    {
        tf::domain::Transfer transfer;
        libtorrent::torrent_handle handle;
        Status status{Status::Running};
        tf::domain::TransferStats stats;
        std::string error, pending_error;
        std::unique_ptr<Fetch> fetch;
        bool completed{false}, seeding{false};
        std::shared_ptr<Hold> hold;  // Until its files are found not to be in the way
    };

    Torrent* find(const std::string& id)
    {
        const auto it = torrents_.find(id);
        return it == torrents_.end() ? nullptr : &it->second;
    }

    static std::string describe(const std::exception& error)
    {
        const auto* system = dynamic_cast<const boost::system::system_error*>(&error);
        if (system && system->code() == libtorrent::errors::make_error_code(libtorrent::errors::duplicate_torrent))
            return "This torrent is already in the transfer list";
        return std::string("Cannot open torrent: ") + error.what();
    }

    static libtorrent::add_torrent_params load_buffer(const std::string& content)
    {
        return libtorrent::load_torrent_buffer(libtorrent::span<char const>(content.data(), static_cast<std::ptrdiff_t>(content.size())),
                                               libtorrent::load_torrent_limits{});
    }

    static libtorrent::add_torrent_params load_file(const std::string& path)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file) throw std::runtime_error("file not found");
        return load_buffer({std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()});
    }

    // A file with a name of the torrent that the torrent did not write, if any.
    // Anyone can make a torrent that lists any names.
    std::string file_of_others(const tf::domain::Transfer& transfer)
    {
        auto listed = files(transfer.id);
        if (listed.empty() && transfer.source.starts_with('/') && transfer.source.ends_with(".torrent"))
        {
            try
            {
                const auto params = load_file(transfer.source);
                const auto& storage = params.ti->layout();
                for (const auto index : storage.file_range())
                    if (!storage.pad_file_at(index)) listed.push_back({storage.file_path(index), storage.file_size(index), 0.0, 4});
            }
            catch (const std::exception&) {}  // Then nothing is deleted either
        }
        const auto found = std::find_if(listed.begin(), listed.end(), [&](const auto& file) {
            std::error_code error;
            const auto path = std::filesystem::path(transfer.destination) / file.name;
            const auto size = std::filesystem::file_size(path, error);
            return !error && size > 0 && (file.size == 0 || file.priority == 0 || file.progress <= 0.0);
        });
        return found == listed.end() ? "" : found->name;
    }

    void add(Torrent& torrent, libtorrent::add_torrent_params params, bool paused = false)
    {
        params.save_path = torrent.transfer.destination;
        // The scheduler decides what runs, so libtorrent's own queue must not
        // restart a torrent the user paused.
        params.flags &= ~(libtorrent::torrent_flags::auto_managed | libtorrent::torrent_flags::paused);
        params.flags |= libtorrent::torrent_flags::duplicate_is_error;
        if (torrent.hold)
            params.extensions.push_back([hold = torrent.hold](const libtorrent::torrent_handle& handle, libtorrent::client_data_t) {
                hold->handle = handle;
                return hold;
            });
        else if (paused || torrent.status == Status::Paused) params.flags |= libtorrent::torrent_flags::paused;
        release_ended(torrent, params.ti ? params.ti->info_hashes() : params.info_hashes);
        torrent.handle = session_->add_torrent(std::move(params));
        apply_limits(torrent);
    }

    // Ended torrents stay loaded, but must not prevent the same one from being added again.
    // Their saved state remains, as after a restart.
    void release_ended(const Torrent& added, const libtorrent::info_hash_t& hashes)
    {
        for (auto it = torrents_.begin(); it != torrents_.end(); ++it)
        {
            auto& [id, other] = *it;
            const bool ended = !other.seeding && (other.completed || other.status == Status::Failed);
            if (&other == &added || !ended || !other.handle.is_valid() || other.handle.info_hashes() != hashes) continue;
            remove(other, false);
            torrents_.erase(it);
            return;
        }
    }

    void apply_limits(Torrent& torrent)
    {
        const auto it = limits_.find(torrent.transfer.id);
        if (it == limits_.end() || !torrent.handle.is_valid()) return;
        const auto rate = [](std::int64_t value) {
            return value > 0 ? static_cast<int>(std::min<std::int64_t>(value, std::numeric_limits<int>::max())) : -1;
        };
        torrent.handle.set_download_limit(rate(it->second.max_download_rate));
        torrent.handle.set_upload_limit(rate(it->second.max_upload_rate));
        torrent.handle.set_max_connections(it->second.max_connections > 0 ? std::max(2, it->second.max_connections) : -1);
    }

    void update(const std::string& id, Torrent& torrent)
    {
        const auto current = torrent.handle.status();
        if (current.errc)
        {
            if (torrent.status == Status::Running) fail(id, torrent, current.errc.message());
            return;
        }
        if (torrent.hold && torrent.hold->reached)
        {
            torrent.hold.reset();
            if (const auto name = file_of_others(torrent.transfer); !name.empty())
            {
                fail(id, torrent, "“" + name + "” is already there and is another file. Choose another folder");
                return;
            }
            if (torrent.status == Status::Running) torrent.handle.resume();
            return;
        }
        auto& stats = torrent.stats;
        const auto previous = stats.downloaded_bytes;
        stats.progress = current.progress;
        stats.total_bytes = current.total_wanted;
        stats.downloaded_bytes = current.total_wanted_done;
        stats.uploaded_bytes = current.all_time_upload;
        stats.download_rate = current.download_payload_rate;
        stats.upload_rate = current.upload_payload_rate;
        stats.num_seeds = current.num_seeds;
        stats.num_peers = current.num_peers;
        stats.eta_seconds = stats.download_rate > 0
            ? static_cast<double>(stats.total_bytes - stats.downloaded_bytes) / stats.download_rate : -1.0;
        stats.state = torrent.status == Status::Paused ? "paused" : state_name(current.state);

        if (torrent.status == Status::Paused) return;
        const bool finished = current.has_metadata && current.is_finished &&
            (current.state == libtorrent::torrent_status::finished || current.state == libtorrent::torrent_status::seeding);
        if (torrent.seeding)
        {
            const auto limits = limits_.find(id);
            const double ratio = limits == limits_.end() ? 0 : limits->second.seed_ratio_limit;
            const double size = static_cast<double>(std::max(current.all_time_download, current.total_wanted));
            const bool unwanted = limits != limits_.end() && !limits->second.seed_on_complete;  // Turned off meanwhile
            if (unwanted || (ratio > 0 && size > 0 && current.all_time_upload >= ratio * size)) stop_seeding(id);
        }
        else if (finished && torrent.status == Status::Running)
        {
            torrent.status = Status::Completed;
            request_save(torrent);
            const auto limits = limits_.find(id);
            torrent.seeding = limits == limits_.end() || limits->second.seed_on_complete;
            std::error_code ignored;
            if (!torrent.seeding)
            {
                torrent.handle.pause();
                if (!state_directory_.empty()) std::filesystem::remove(state_file(id, ".seeding"), ignored);
            }
            else if (!state_directory_.empty()) std::ofstream(state_file(id, ".seeding"));
            if (!torrent.completed) publish(id, Event::Completed);
            torrent.completed = true;
        }
        else if (stats.downloaded_bytes != previous) publish(id, Event::ProgressUpdated);
    }

    static const char* state_name(libtorrent::torrent_status::state_t state)
    {
        switch (state)
        {
            case libtorrent::torrent_status::checking_files:
            case libtorrent::torrent_status::checking_resume_data: return "checking files";
            case libtorrent::torrent_status::downloading_metadata: return "fetching metadata";
            case libtorrent::torrent_status::finished:
            case libtorrent::torrent_status::seeding: return "seeding";
            default: return "downloading";
        }
    }

    void fail(const std::string& id, Torrent& torrent, const std::string& reason)
    {
        remove(torrent, false);
        torrent.status = Status::Failed;
        torrent.error = reason;
        publish(id, Event::Failed);
    }

    void remove(Torrent& torrent, bool delete_files)
    {
        stop_fetch(torrent);
        torrent.seeding = false;
        if (torrent.handle.is_valid())
            session_->remove_torrent(torrent.handle, delete_files ? libtorrent::session::delete_files : libtorrent::remove_flags_t{});
        torrent.handle = {};
    }

    void begin_fetch(Torrent& torrent)
    {
        torrent.stats.state = "fetching torrent file";
        torrent.fetch = std::make_unique<Fetch>();
        HttpRequest request;
        request.url = torrent.transfer.source;
        request.public_only = !HttpClient::may_use_local(torrent.transfer.owner_user_id);
        {
            std::lock_guard lock(network_mutex_);
            request.network_interface = network_.network_interface;
            if (!network_.proxy_host.empty()) request.socks_proxy = network_.proxy_host + ":" + std::to_string(network_.proxy_port);
            request.socks_user = network_.proxy_user;
            request.socks_password = network_.proxy_password;
        }
        torrent.fetch->thread = std::thread([fetch = torrent.fetch.get(), request = std::move(request)] {
            try
            {
                fetch->content = HttpClient::fetch(request, fetch->stop);
            }
            catch (const std::exception& error) { fetch->error = error.what(); }
            fetch->done = true;
        });
    }

    void finish_fetch(Torrent& torrent)
    {
        torrent.fetch->thread.join();
        const auto fetch = std::move(torrent.fetch);
        try
        {
            if (!fetch->error.empty()) throw std::runtime_error(fetch->error);
            add(torrent, load_buffer(fetch->content));
        }
        catch (const std::exception& error) { torrent.pending_error = describe(error); }
    }

    static void stop_fetch(Torrent& torrent)
    {
        if (!torrent.fetch) return;
        torrent.fetch->stop = true;
        torrent.fetch->thread.join();
        torrent.fetch.reset();
    }

    // Resume data

    std::filesystem::path state_file(const std::string& id, const char* extension) const
    {
        return state_directory_ / (id + extension);
    }

    std::optional<libtorrent::add_torrent_params> load_resume_data(const std::string& id) const
    {
        if (state_directory_.empty()) return std::nullopt;
        std::ifstream file(state_file(id, ".resume"), std::ios::binary);
        if (!file) return std::nullopt;
        const std::vector<char> content{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        libtorrent::error_code error;
        auto params = libtorrent::read_resume_data(content, error);
        return error ? std::nullopt : std::optional(std::move(params));  // Unreadable: start from the source
    }

    void request_save(Torrent& torrent)
    {
        if (state_directory_.empty() || !torrent.handle.is_valid() || torrent.hold) return;
        torrent.handle.save_resume_data(libtorrent::torrent_handle::save_info_dict);
        ++saves_pending_;
    }

    void delete_state(const std::string& id)
    {
        if (state_directory_.empty()) return;
        std::error_code ignored;
        for (const auto* extension : {".resume", ".seeding"}) std::filesystem::remove(state_file(id, extension), ignored);
    }

    void handle_alerts()
    {
        std::vector<libtorrent::alert*> alerts;
        session_->pop_alerts(&alerts);
        for (const auto* alert : alerts)
        {
            if (const auto* saved = libtorrent::alert_cast<libtorrent::save_resume_data_alert>(alert))
            {
                --saves_pending_;
                for (const auto& [id, torrent] : torrents_)
                {
                    if (torrent.handle != saved->handle) continue;
                    const auto content = libtorrent::write_resume_data_buf(saved->params);
                    // Replace atomically so a crash cannot leave half a file.
                    const auto path = state_file(id, ".resume"), temporary = state_file(id, ".tmp");
                    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
                    file.write(content.data(), static_cast<std::streamsize>(content.size()));
                    file.close();
                    std::error_code ignored;
                    if (file) std::filesystem::rename(temporary, path, ignored);
                    break;
                }
            }
            else if (libtorrent::alert_cast<libtorrent::save_resume_data_failed_alert>(alert)) --saves_pending_;
        }
    }

    void publish(const std::string& id, Event type)
    {
        event_bus_.publish({id, type, std::chrono::system_clock::now()});
    }

    tf::application::EventBus& event_bus_;
    std::filesystem::path state_directory_;
    std::map<std::string, Torrent> torrents_;
    std::map<std::string, tf::domain::TransferLimits> limits_;
    int saves_pending_{0};
    std::chrono::steady_clock::time_point last_save_{std::chrono::steady_clock::now()};
    std::mutex network_mutex_;
    TorrentNetwork network_;
    std::unique_ptr<libtorrent::session> session_;
};

} // namespace tf::infrastructure::engines
