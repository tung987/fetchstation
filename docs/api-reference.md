# HTTP API reference

Routes are extracted from `ADD_METHOD_TO` declarations under
`cpp/src/infrastructure/web/`. The methods, paths, and handler names
below reflect registered controller routes. `{1}` represents a path
parameter (usually an ID, filename, or settings category).

## Authentication and responses

Except for public login, health checks, and static assets, endpoints
are intended for authenticated users; administrator actions additionally
require admin privileges. Authentication uses the `fs_session` cookie.
Successful login returns `session_id` and `csrf_token` as JSON and sets
the session cookie. Every POST, PUT and DELETE request except login must
include the CSRF token in the `X-FS-CSRF` header.

After repeated wrong passwords, login answers 429 with a `Retry-After` header
in seconds and does not check the password.

Without a session, API routes answer 401 and pages redirect to `/login`. A
missing CSRF token or missing admin rights give 403. Errors are JSON:
`{"error": "the reason"}`.

With `https_redirect`, requests on the HTTP port are answered with a redirect
(307) to HTTPS, or with 426 if they are not GET or HEAD. `/health` stays on HTTP.

On a new database, the login answer of `admin` contains
`"password_change_required": true`. Until `PUT /api/profile/password` has set a
new password of at least 8 characters, for which `current_password` is not
needed, API routes answer 403 and pages redirect to `/first-password`.

An endpoint marked **Admin** is administrative even when its route
does not have `/api/` as a prefix. Parameter lists give known primary
inputs, not a complete schema for every optional request field.

```bash
# Sign in and keep the session cookie and the token. -k accepts the server's own
# certificate; leave it out if yours is trusted.
token=$(curl -sk -c cookies.txt -H 'Content-Type: application/json' \
  -d '{"username":"admin","password":"your-password"}' \
  https://localhost:8443/api/auth/login | sed 's/.*"csrf_token":"\([^"]*\)".*/\1/')

# Add a transfer; an empty destination means the default folder
curl -k -b cookies.txt -H "X-FS-CSRF: $token" -H 'Content-Type: application/json' \
  -d '{"source":"https://example.com/file.iso","destination":""}' \
  https://localhost:8443/api/transfers
```

## Auth

| Method | Path | Inputs | Response | Auth | Handler |
|---|---|---|---|---|---|
| POST | `/api/auth/login` | `password`, `remember_me`, `username` | JSON | Public | `auth_controller::login` |
| POST | `/api/auth/logout` | None | JSON | Session | `auth_controller::logout` |
| GET | `/login` | None | HTML | Public | `login_controller::login_page` |

## Transfers

| Method | Path | Inputs | Response | Auth | Handler |
|---|---|---|---|---|---|
| GET | `/` | None | HTML | Session | `dashboard_controller::dashboard` |
| GET | `/history` | None | HTML | Session | `history_controller::page` |
| GET | `/api/transfers/history` | None | JSON | Session | `history_controller::api` |
| GET | `/api/transfers` | None | JSON | Session | `transfer_controller::list_transfers` |
| POST | `/api/transfers` | `destination`, `source`, `profile_id` | JSON | Session | `transfer_controller::create_transfer` |
| POST | `/api/transfers/upload` | Multipart form: a `.torrent` or `.nzb` file, `destination` | JSON | Session | `transfer_controller::upload_torrent` |
| GET | `/api/transfers/{1}/metadata` | `{1} (path)` | Binary/file | Session | `transfer_controller::download_metadata` |
| GET | `/api/transfers/stats` | None | JSON | Session | `transfer_controller::all_transfer_stats` |
| GET | `/api/transfers/{1}/stats` | `{1} (path)` | JSON | Session | `transfer_controller::get_transfer_stats` |
| GET | `/api/transfers/{1}/checksums` | `{1} (path)` | JSON: per file `state` (`none`, `waiting`, `working`, `done`, `missing`, `failed`) and the sums that are known | Session | `transfer_controller::get_checksums` |
| POST | `/api/transfers/{1}/checksums` | `{1} (path)` | Same; calculates the missing ones in the background | Session, CSRF | `transfer_controller::start_checksums` |
| GET | `/api/transfers/{1}/files` | `{1} (path)` | JSON | Session | `transfer_controller::get_transfer_files` |
| GET | `/api/transfers/{1}/hosts` | `{1} (path)` | JSON | Session | `transfer_controller::get_transfer_hosts` |
| GET | `/api/transfers/{1}/scrape` | `{1} (path)` | JSON | Session | `transfer_controller::get_transfer_scrape` |
| GET | `/api/transfers/{1}/log` | `{1} (path)` | JSON | Session | `transfer_controller::get_transfer_log` |
| GET | `/api/transfers/{1}/settings` | `{1} (path)` | JSON | Session | `transfer_controller::get_transfer_settings` |
| POST | `/api/transfers/{1}/settings` | `{1} (path)`, `completion_activity`, `max_connections`, `max_download_rate`, `max_upload_rate`, `seed_ratio_limit` | JSON | Session | `transfer_controller::save_transfer_settings` |
| GET | `/api/transfers/{1}` | `{1} (path)` | JSON | Session | `transfer_controller::get_transfer` |
| GET | `/transfers/{1}` | `{1} (path)` | HTML | Session | `transfer_detail_controller::detail` |
| GET | `/transfers` | None | HTML | Session | `dashboard_controller::dashboard` |
| GET | `/transfers.rss` | None | RSS XML | Session | `transfer_rss_controller::feed` |

## Transfer Actions

| Method | Path | Inputs | Response | Auth | Handler |
|---|---|---|---|---|---|
| DELETE | `/api/transfers/{1}` | `{1} (path)` | JSON | Session | `transfer_controller::delete_transfer` |
| POST | `/api/transfers/{1}/reorder` | `{1} (path)`, `after_id` | JSON | Session | `transfer_controller::reorder_transfer` |
| POST | `/api/transfers/{1}/pause` | `{1} (path)` | JSON | Session | `transfer_controller::pause_transfer` |
| POST | `/api/transfers/{1}/resume` | `{1} (path)` | JSON | Session | `transfer_controller::resume_transfer` |
| POST | `/api/transfers/{1}/cancel` | `{1} (path)` | JSON | Session | `transfer_controller::cancel_transfer` |
| POST | `/api/transfers/{1}/dequeue` | `{1} (path)` | JSON | Session | `transfer_controller::dequeue_transfer` |
| POST | `/api/transfers/{1}/force-stop` | `{1} (path)` | JSON | Session | `transfer_controller::force_stop_transfer` |
| POST | `/api/transfers/{1}/restart` | `{1} (path)` | JSON | Session | `transfer_controller::restart_transfer` |
| POST | `/api/transfers/{1}/delete` | `{1} (path)`, `keep_data` | JSON | Session | `transfer_controller::delete_transfer_post` |
| POST | `/api/transfers/{1}/wipe` | `{1} (path)` | JSON | Session | `transfer_controller::wipe_transfer` |
| POST | `/api/transfers/{1}/files/priority` | `{1} (path)`, `file_index`, `priority` | JSON | Session | `transfer_controller::set_file_priority` |

## Profile

| Method | Path | Inputs | Response | Auth | Handler |
|---|---|---|---|---|---|
| GET | `/profile` | None | HTML | Session | `profile_controller::page` |
| GET | `/api/profile` | None | JSON | Session | `profile_controller::data` |
| GET | `/first-password` | None | HTML | Session | `profile_controller::first_password_page` |
| PUT | `/api/profile/username` | `username`, `current_password` | JSON | Session | `profile_controller::change_username` |
| PUT | `/api/profile/password` | `current_password`, `new_password` | JSON | Session | `profile_controller::change_password` |
| GET | `/api/profile/display` | None | JSON | Session | `profile_controller::get_display` |
| PUT | `/api/profile/display` | `rows_per_page`, `date_format`, `theme`, `language`, `hidden_columns` | JSON | Session | `profile_controller::put_display` |
| GET | `/api/profiles` | None | JSON | Session | `transfer_profile_controller::list` |
| POST | `/api/profiles` | `name`, `destination`, `max_upload_rate`, `max_download_rate`, `max_connections`, `seed_ratio_limit` | JSON | Session | `transfer_profile_controller::create` |
| PUT | `/api/profiles/{1}` | `{1} (path)`, `name`, `destination`, `max_upload_rate`, `max_download_rate`, `max_connections`, `seed_ratio_limit` | JSON | Session | `transfer_profile_controller::update` |
| DELETE | `/api/profiles/{1}` | `{1} (path)` | JSON | Session | `transfer_profile_controller::remove` |
| GET | `/admin/users/{1}/profiles` | `{1} (path)` | JSON | Admin | `transfer_profile_controller::admin_list` |
| GET | `/api/cookies` | None | JSON | Session | `user_cookie_controller::list` |
| POST | `/api/cookies` | `name`, `value`, `domain` | JSON | Session | `user_cookie_controller::create` |
| PUT | `/api/cookies/{1}` | `{1} (path)`, `name`, `value`, `domain` | JSON | Session | `user_cookie_controller::update` |
| DELETE | `/api/cookies/{1}` | `{1} (path)` | JSON | Session | `user_cookie_controller::remove` |
| GET | `/admin/users/{1}/cookies` | `{1} (path)` | JSON | Admin | `user_cookie_controller::admin_list` |

## Admin

| Method | Path | Inputs | Response | Auth | Handler |
|---|---|---|---|---|---|
| GET | `/admin/users` | None | JSON | Admin | `admin_controller::user_list` |
| POST | `/admin/users` | `password`, `role`, `storage_limit_gb` (optional), `username` | JSON | Admin | `admin_controller::add_user` |
| PUT | `/admin/users/{1}` | `{1} (path)`, `email`, `role`, `storage_limit_gb` (optional) | JSON | Admin | `admin_controller::edit_user` |
| DELETE | `/admin/users/{1}` | `{1} (path)` | JSON | Admin | `admin_controller::remove_user` |
| GET | `/admin/user-settings` | None | JSON | Admin | `admin_controller::user_settings` |
| GET | `/admin/protocols` | None | JSON | Admin | `admin_controller::protocol_config` |
| GET | `/admin/rss` | None | JSON | Admin | `admin_controller::rss_feeds` |
| POST | `/admin/rss` | `url` | JSON | Admin | `admin_controller::add_rss_feed` |
| DELETE | `/admin/rss` | `url (query)` | JSON | Admin | `admin_controller::remove_rss_feed` |
| GET | `/admin/watch-dirs` | None | JSON | Admin | `admin_controller::watch_directories` |
| POST | `/admin/watch-dirs` | `path` | JSON | Admin | `admin_controller::add_watch_directory` |
| DELETE | `/admin/watch-dirs` | `path (query)` | JSON | Admin | `admin_controller::remove_watch_directory` |
| POST | `/api/admin/cache/flush` | None | JSON | Admin | `admin_diagnostics_controller::flush_cache` |
| GET | `/api/admin/logs` | None | JSON | Admin | `admin_diagnostics_controller::list_logs` |
| GET | `/api/admin/logs/{1}` | `{1} (path)` | JSON | Admin | `admin_diagnostics_controller::read_log` |
| GET | `/api/admin/check` | None | JSON | Admin | `admin_diagnostics_controller::system_check` |
| POST | `/api/admin/check/ports` | None | JSON | Admin | `admin_diagnostics_controller::check_ports` |
| GET | `/api/admin/processes` | None | JSON | Admin | `admin_diagnostics_controller::list_processes` |
| POST | `/api/admin/processes/{1}/kill` | `{1} (path)` | JSON | Admin | `admin_diagnostics_controller::kill_process` |
| GET | `/admin` | None | HTML | Admin | `admin_html_controller::admin_page` |
| GET | `/admin/settings` | None | HTML | Admin | `admin_settings_controller::page` |
| GET | `/api/admin/settings/{1}` | `{1} (path)` | JSON | Admin | `admin_settings_controller::get_category` |
| PUT | `/api/admin/settings/{1}` | `{1} (path)` | JSON | Admin | `admin_settings_controller::put_category` |
| DELETE | `/api/admin/settings/{1}` | `{1} (path)` | JSON | Admin | `admin_settings_controller::reset_category` |
| POST | `/api/admin/notify/test` | None | JSON | Admin | `admin_settings_controller::test_notification` |
| POST | `/api/admin/backup/create` | None | JSON | Admin | `backup_controller::create` |
| GET | `/api/admin/backup/list` | None | JSON | Admin | `backup_controller::list` |
| GET | `/api/admin/backup/{1}` | `{1} (path)` | Binary/file | Admin | `backup_controller::download` |
| POST | `/api/admin/backup/restore` | `filename` | JSON | Admin | `backup_controller::restore` |
| POST | `/api/admin/maintenance/vacuum` | None | JSON | Admin | `maintenance_controller::vacuum` |
| POST | `/api/admin/maintenance/cleanup` | None | JSON | Admin | `maintenance_controller::cleanup` |
| POST | `/api/admin/maintenance/reset-stats` | None | JSON | Admin | `maintenance_controller::reset_stats` |
| POST | `/api/admin/maintenance/lock` | None | JSON | Admin | `maintenance_controller::lock` |
| GET | `/api/admin/maintenance` | None | JSON | Admin | `maintenance_controller::status` |
| POST | `/api/admin/maintenance/unlock` | None | JSON | Admin | `maintenance_controller::unlock` |

### Links and version

| Method | Path | Inputs | Response | Auth | Handler |
|---|---|---|---|---|---|
| GET | `/api/admin/links` | None | JSON | Admin | `admin_links_controller::list` |
| POST | `/api/admin/links` | `url`, `name`, `sort_order` | JSON | Admin | `admin_links_controller::create` |
| PUT | `/api/admin/links/{1}` | `{1} (path)`, `url`, `name`, `sort_order` | JSON | Admin | `admin_links_controller::update` |
| DELETE | `/api/admin/links/{1}` | `{1} (path)` | JSON | Admin | `admin_links_controller::remove` |
| GET | `/api/admin/version` | None | JSON | Admin | `admin_version_controller::version` |

## Messages

| Method | Path | Inputs | Response | Auth | Handler |
|---|---|---|---|---|---|
| POST | `/api/messages` | `recipient_id`, `subject`, `body` | JSON | Session | `message_controller::send` |
| GET | `/api/messages/inbox` | None | JSON | Session | `message_controller::inbox_api` |
| GET | `/api/messages/outbox` | None | JSON | Session | `message_controller::outbox_api` |
| GET | `/api/messages/unread` | None | JSON | Session | `message_controller::unread_api` |
| PUT | `/api/messages/{1}/read` | `{1} (path)` | JSON | Session | `message_controller::mark_read` |
| DELETE | `/api/messages/{1}` | `{1} (path)` | JSON | Session | `message_controller::remove` |
| GET | `/messages` | None | HTML | Session | `message_controller::inbox_page` |
| GET | `/messages/sent` | None | HTML | Session | `message_controller::outbox_page` |
| GET | `/messages/{1}` | `{1} (path)` | HTML | Session | `message_controller::detail_page` |

## RSS

| Method | Path | Inputs | Response | Auth | Handler |
|---|---|---|---|---|---|
| GET | `/rss` | None | HTML | Session | `rss_reader_controller::reader_page` |
| GET | `/api/rss/feeds` | None | JSON | Session | `rss_reader_controller::feed_list` |
| GET | `/api/rss/feeds/{1}/items` | `{1} (path)` | JSON | Session | `rss_reader_controller::feed_items` |
| POST | `/api/rss/feeds/{1}/refresh` | `{1} (path)` | JSON | Session | `rss_reader_controller::refresh` |
| POST | `/api/rss/items/{1}/transfer` | `{1} (path)` | JSON | Session | `rss_reader_controller::add_transfer` |

## Search

| Method | Path | Inputs | Response | Auth | Handler |
|---|---|---|---|---|---|
| GET | `/search` | None | HTML | Session | `search_controller::search_page` |
| POST | `/api/search` | `engines`, `query` | JSON | Session | `search_controller::search_api` |
| POST | `/api/search/transfer` | `url` | JSON | Session | `search_controller::add_transfer` |

## Files

| Method | Path | Inputs | Response | Auth | Handler |
|---|---|---|---|---|---|
| GET | `/dir` | `path` | HTML | Session | `directory_browser_controller::browse` |
| GET | `/api/files/download` | `path`, `transfer` | Binary/file | Session | `file_manager_controller::download` |
| GET | `/api/files/stream` | `path`, `transfer` | Binary/file | Session | `file_manager_controller::stream` |
| POST | `/api/files/delete` | `path`, `transfer`, `recursive` | JSON | Session | `file_manager_controller::remove_file` |
| POST | `/api/files/sfv-check` | `sfv_path` or `path` (its folder), `transfer` | JSON | Session | `file_manager_controller::sfv_check` |

`/api/files/stream` answers `Range` requests with 206, so players can seek.

Users who are not administrators must give their own finished `transfer` with these and the
tools below, and reach only the files that it wrote. A path is relative to the download folder,
or a name from `/api/transfers/{id}/files`. `/dir` lists only their own files.

## Tools

| Method | Path | Inputs | Response | Auth | Handler |
|---|---|---|---|---|---|
| GET | `/tools/move` | None | HTML | Session | `file_tools_controller::move_page` |
| GET | `/tools/rename` | None | HTML | Session | `file_tools_controller::rename_page` |
| GET | `/tools/uncomp` | None | HTML | Session | `file_tools_controller::uncomp_page` |
| GET | `/tools/nfo` | `path`, `transfer` | HTML | Session | `file_tools_controller::nfo_page` |
| POST | `/api/tools/move` | `source`, `destination`, `transfer` | JSON | Session | `file_tools_controller::move` |
| POST | `/api/tools/rename` | `source`, `new_name`, `transfer` | JSON | Session | `file_tools_controller::rename` |
| POST | `/api/tools/uncomp` | `archive_path`, `transfer` | JSON | Session | `file_tools_controller::uncomp` |
| GET | `/api/tools/folders` | `path` | JSON | Administrator | `file_tools_controller::folders` |
| POST | `/api/tools/folder` | `path` (its parent), `name` | JSON | Administrator | `file_tools_controller::new_folder` |
| POST | `/api/tools/copy` | `sources` (list), `folder` | JSON | Administrator | `file_tools_controller::copy` |
| GET | `/api/tools/copies` | None | JSON | Administrator | `file_tools_controller::copies` |
| POST | `/api/tools/copies/cancel` | `id` (stops it, or removes one that has ended) | JSON | Administrator | `file_tools_controller::cancel_copy` |
| GET | `/api/tools/nfo` | `path`, `transfer` | JSON | Session | `file_tools_controller::nfo` |
| GET | `/maketorrent` | None | HTML | Admin | `make_torrent_controller::maker_page` |
| POST | `/api/maketorrent` | `add_as_transfer`, `path`, `piece_length`, `private`, `tracker_url`, `web_seeds` | JSON | Admin | `make_torrent_controller::generate` |
| GET | `/api/maketorrent/download` | `id` | Binary/file | Admin | `make_torrent_controller::download` |

## Stats

| Method | Path | Inputs | Response | Auth | Handler |
|---|---|---|---|---|---|
| GET | `/stats` | None | HTML | Session | `stats_controller::page` |
| GET | `/api/stats/user/{1}/by-day` | `{1} (path)`, `end`, `start` | JSON | Session | `stats_controller::by_day` |
| GET | `/api/stats/user/{1}/by-month` | `{1} (path)`, `year` | JSON | Session | `stats_controller::by_month` |
| GET | `/api/stats/user/{1}/by-year` | `{1} (path)` | JSON | Session | `stats_controller::by_year` |
| GET | `/api/transfers/{1}/timeline` | `{1} (path)` | JSON | Session | `stats_controller::timeline` |
| GET | `/api/transfers/{1}/charts` | `{1} (path)` | JSON | Session | `stats_controller::timeline` |
| POST | `/api/stats/reset` | `user_id` (default: yourself) | JSON | Session | `stats_controller::reset` |

## Monitoring

| Method | Path | Inputs | Response | Auth | Handler |
|---|---|---|---|---|---|
| GET | `/activity` | `user`, `action`, `start`, `end`, `page`, `limit` | HTML | Session | `activity_controller::page` |
| GET | `/api/activity` | `user`, `action`, `start`, `end`, `page`, `limit` | JSON | Session | `activity_controller::api` |
| POST | `/api/activity/prune` | `retention_days` | JSON | Admin | `activity_controller::prune` |
| GET | `/api/events` | None | SSE stream | Session | `event_stream_controller::stream_events` |
| GET | `/health` | None | Text | Public | `health_controller::health` |
| GET | `/admin/monitor` | None | HTML | Admin | `server_monitor_controller::monitor_page` |
| GET | `/api/admin/monitor` | None | JSON | Admin | `server_monitor_controller::monitor_stats` |
| GET | `/css/style.css` | None | Static asset | Public | `static_asset_controller::serve_css_asset` |
| GET | `/js/sse-client.js` | None | Static asset | Public | `static_asset_controller::serve_sse_client_asset` |
| GET | `/img/logo.svg` | None | Static asset | Public | `static_asset_controller::serve_logo` |
| GET | `/img/icon.svg` | None | Static asset | Public | `static_asset_controller::serve_icon` |
| GET | `/img/icon.png` | None | Static asset | Public | `static_asset_controller::serve_phone_icon` |

## Live events

- **SSE:** `GET /api/events` provides a server-sent event stream.
- **WebSocket:** `/ws` uses the same session cookie and takes JSON messages:
  - `{"action":"subscribe","transfer_ids":["…"]}` limits events to those
    transfers; `unsubscribe` takes them off again.
  - `{"action":"get_stats"}`, with an optional `transfer_id`, returns the
    current numbers.

## Prototypes

Old dashboard drafts, kept for comparison: `/prototype/a`, `/prototype/b`,
`/prototype/c`, `/prototype/dashboard-a`, `/prototype/dashboard-b` and
`/prototype/dashboard-c`, all GET and HTML.

## Request notes

- User IDs, transfer IDs, category names, and resource identifiers
  are supplied through `{1}` placeholders when present.
- Transfer creation needs both `source` and `destination`. An empty
  `destination` means the default folder.
- In file requests, `transfer` is the ID of the transfer that owns the file.
  It is needed, but may be empty for administrators.
- Profile password changes use `current_password` and `new_password`, and end all other sessions of the user.
- File operations are constrained by the configured download root.
- The application supports both HTML pages and JSON APIs; use the
  documented response column to distinguish them.

Refer to the named controller handler for exact validation rules,
optional fields, and error response bodies. This reference documents
the route surface and primary parameters, not a versioned OpenAPI contract.

## Further reading

- [Installation and configuration](installation.md)
- [Documentation index](README.md)
