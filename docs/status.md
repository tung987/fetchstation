# Project status

Current version: 2.3.0, see the [changelog](../CHANGELOG.md). `project(... VERSION ...)`
in `cpp/CMakeLists.txt` sets it for the whole program.

Last assessed on 2026-12-23. All 282 C++ tests and the 145 checks of
`browser_e2e.py` pass. `browser_engine_test.py` was last run for 2.0.0.
The engines were also checked live: HTTP redirects, resume and crash recovery,
BitTorrent between two servers, a short YouTube video, and eD2k against
aMule 2.3.3.

## What works

| Area | Features |
|---|---|
| Transfers | BitTorrent and magnet links, HTTP(S), FTP(S), SFTP, SCP, YouTube, eD2k; queue, limits, priorities, reordering, saved profiles, logs |
| Sources | Torrent search, RSS feeds, watched folders, `.torrent` uploads, torrent creation |
| Files | Browse, sort and filter, play video and music, download, stream, move, rename, extract, checksums, SFV check, NFO viewer |
| Overview | Live dashboard, transfer history, bandwidth statistics, activity log, server monitor |
| People | Users and administrators, messages, profiles, display preferences, cookies for sites |
| Administration | Users, feeds, folders, settings, links, backups, maintenance, system check, transfer logs, processes |
| Security | HTTPS, new password at the first start, Argon2id passwords, sessions, remember-me, CSRF protection |
| Migration | Import of a database dump from TorrentFlux-NG (PHP) |

## Known limits

- **YouTube** refuses many videos, mostly longer ones, to anything but verified
  browser sessions. They fail with a message.
- **The player** plays what the browser can: MP4 (H.264), WebM, MP3, FLAC and
  the like. Nothing is converted, so AVI, WMV and many MKV files must be
  downloaded or opened in a program such as VLC. Administrators only: others
  reach their files through their transfers.
- **eD2k** is a small native download-only client. It has no Kad and does not
  share files. ADR-0001 planned a vendored aMule instead.
- **Migration** cannot recover links that the old database never stored.
- **Usenet** is not supported.
- **Login** slows down repeated wrong passwords per address: after 5 for one user
  name or 20 in all. Behind a reverse proxy all visitors share its address, so
  limit logins in the proxy as well. A new database starts with **admin / admin**, and
  whoever signs in first chooses the new password: do it before others can reach
  the server.
- **HTTPS** uses a certificate that browsers warn about, unless you supply one.
  A renewed certificate is used after a restart.

## Tests

```bash
cd cpp
cmake --preset default
cmake --build --preset default
ctest --preset default
```

| Tests | Count | What they do |
|---|---|---|
| Web integration (`WebIntegrationTest`) | 70 | HTTP requests against a running server |
| Other C++ tests | 212 | Engines against local servers and peers, scheduler, storage, migration, templates |
| `tests/browser_e2e.py` | 142 | Every page in a browser; the count grows with the number of transfers |
| `tests/browser_engine_test.py` | 57 | Real transfers through the browser; needs eD2k turned on |

- The browser tests need Playwright and a running server with a fresh database.
  Set `FS_BASE_URL` and `FS_DOWNLOADS` if it is not the default container.
- The web integration tests share one port and some temporary folders, so do not
  run several at once without isolating them.
- The SFTP and SCP tests need `python3` with `paramiko` and are skipped without it.
- `TorrentTransfer` tests can time out on a very busy machine. Run them alone
  before looking for a fault.
- `tests/ui_tour.py` takes screenshots of all pages for a look by eye, and
  `tests/theme_snapshots.py` of the main ones in each theme.

## Code layout

Dependencies point inward, as set out in
[ADR-0003](adr/0003-web-framework-architecture.md).

| Path | Contents |
|---|---|
| `cpp/src/main.cpp` | Wiring, start-up and background threads |
| `cpp/src/domain/` | Models without dependencies |
| `cpp/src/application/` | Services and the interfaces they need |
| `cpp/src/infrastructure/engines/` | libtorrent, libcurl, YouTube, eD2k, torrent search |
| `cpp/src/infrastructure/persistence/` | SQLite repositories and the schema |
| `cpp/src/infrastructure/web/` | Controllers, template engine, security gate |
| `cpp/web/` | HTML templates, CSS and JavaScript |
| `cpp/tests/` | GoogleTest and browser tests |

The [API reference](api-reference.md) lists every route with its handler, and
the [UI specification](ui-specification.md) describes the pages.

## Deployment

The Docker image packages a locally built release binary and the web files; it
does not compile anything. See [Installation](installation.md).

## Possible next steps

| Feature | Notes |
|---|---|
| eD2k Kad and uploads | The PHP version had them through aMule |
| News and changelog | The PHP version showed them in its administration |
