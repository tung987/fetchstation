<img src="cpp/web/static/img/logo.svg" alt="" width="96" height="96">

# FetchStation

**Manage downloads on your own server from any browser: BitTorrent, HTTP, FTP, SFTP, YouTube, eD2k and Usenet.**

A complete rewrite in C++20 of the PHP application
[TorrentFlux-NG](https://github.com/epsylon3/torrentflux). It is an independent
project, not maintained by the original authors.

![The Transfers page with running, paused and seeding downloads](docs/images/transfers.png)

| The files of a transfer | On a phone |
|---|---|
| ![The Files tab of a transfer, with the menu of a file open](docs/images/transfer-files.png)<br><br>**Files page, light theme**<br>![The Files page in the light theme](docs/images/files.png) | <img src="docs/images/phone.png" alt="The Transfers page on a phone" width="300"> |

## Features

### Transfers
- BitTorrent and magnet links, HTTP(S), FTP(S), SFTP, SCP, YouTube, eD2k with Kad, and Usenet with
  repair and unpacking.
- Queue with limits, priorities, reordering, seeding rules and saved profiles.
- Several links at once, `.torrent` and `.nzb` uploads, also by drag and drop.
- Torrent search on five sites (TorrentClaw needs a free API key), RSS feeds and watched folders.
- Torrent creation.

Some YouTube videos are [refused by YouTube](docs/installation.md#protocol-notes),
and Usenet needs an account with a provider. See all [known limits](docs/status.md#known-limits).

### Web interface
- Live transfer list with readable titles, time left and speed; filter it by downloading, paused or
  seeding, sort it, or drag it into your own order.
- A page for each transfer: live status and speed chart, files with priorities and checksums, peers, settings and log.
- Copy, move, rename and delete files and folders in the browser.
- Video and music player in the Files page, with subtitles.
- File browser with download, streaming, move, rename, extract and checksums.
- Transfer history, bandwidth statistics, activity log and messages between users.
- Light and dark themes, and layouts for phones.

### Administration
- Users, RSS feeds, watched folders and server settings.
- Notifications by WhatsApp, Telegram, Discord, ntfy, email or webhook, a speed schedule, RSS filters,
  storage limits per user, and a VPN or proxy for torrents.
- Automatic backups, maintenance, system check, server monitor and transfer logs.
- Downloads on a NAS, a network share (SMB or NFS) or another drive, with Docker.
- HTTPS, Argon2id password hashing, sessions and CSRF protection.
- [Import from TorrentFlux-NG](docs/installation.md#importing-from-torrentflux-ng).

## Quick start

You need Ubuntu 22.04 or a similar Linux, Docker with Compose, a C++20 compiler,
CMake 3.28+, Ninja and Git. [Prerequisites](docs/installation.md#prerequisites)
lists the commands that install them, and what to change on another system. Then,
in the folder of this project:

```bash
git clone https://github.com/microsoft/vcpkg ~/vcpkg   # Builds the libraries
~/vcpkg/bootstrap-vcpkg.sh
export VCPKG_ROOT=~/vcpkg
cpp/scripts/deploy.sh
```

This builds the server, starts it with Docker Compose and waits until it is
healthy. The first build also compiles the libraries, which can take an hour. Run the
script again to [update](docs/installation.md#updating): it backs up the database
first, and returns to the old version if the new one does not start.

Open https://localhost:8443 and sign in with **admin / admin**. The server then
asks for a new password, and does nothing else before you have chosen one. Do
this before others can reach the server.

The browser warns at the first visit, because the server made its own
certificate. To use a trusted one, run it behind nginx or without Docker, see
[Installation](docs/installation.md).

### Store large downloads elsewhere

Docker keeps downloads on the system disk by default. To use a NAS, a network share
or another drive, copy the example settings and fill in one of the three blocks:

```bash
cp cpp/.env.example cpp/.env && chmod 600 cpp/.env
nano cpp/.env          # Uncomment COMPOSE_FILE and one block
cpp/scripts/deploy.sh
```

The details, such as folder permissions and moving earlier downloads, are in
[Downloads on a network share](docs/installation.md#downloads-on-a-network-share-or-another-drive).

## First steps

1. Paste links on the **Transfers** page, or drop `.torrent` and `.nzb` files anywhere on it.
2. Find the result under **Files**.
3. Add RSS feeds and users under **Administration**. No feeds are set up at first.
4. Forward ports 6881 (BitTorrent, TCP and UDP) and 4662 (eD2k, TCP) on your
   router for better speeds, and test them under **Administration → System check**.

## Architecture

The project follows [ADR-0003](docs/adr/0003-web-framework-architecture.md):

```text
                 +---------------------+
                 | Domain              |
                 | Models and rules    |
                 +----------+----------+
                            ^
                 +----------+----------+
                 | Application         |
                 | Services and ports  |
                 +----------+----------+
                            ^
                 +----------+----------+
                 | Infrastructure      |
                 | Drogon, SQLite,     |
                 | protocol engines    |
                 +---------------------+
```

Dependencies point inward: infrastructure implements application contracts;
domain models do not depend on web or database frameworks.

## Technology

| Component | Technology |
|---|---|
| Language | C++20 |
| HTTP server | Drogon |
| Persistence | SQLite3 |
| BitTorrent | libtorrent |
| Network downloads | libcurl, libssh2 |
| Password storage | Argon2id |
| Browser UI | Server-rendered HTML templates, plain JavaScript |
| Real-time events | WebSocket, SSE |
| Build and dependencies | CMake, Ninja, vcpkg |
| Tests | GoogleTest, Playwright |
| Deployment | Docker, Linux |

## Project layout

| Path | Contents |
|---|---|
| `cpp/src/` | The server |
| `cpp/web/` | Web pages, CSS and JavaScript; editable without a build |
| `cpp/tests/` | C++ and browser tests |
| `cpp/config.toml` | Configuration |
| `docs/` | Documentation |

## Documentation

- [Installation and configuration](docs/installation.md)
- [Status, known limits and tests](docs/status.md)
- [HTTP API reference](docs/api-reference.md)
- [UI specification](docs/ui-specification.md)
- [All documents](docs/README.md)

## Testing

```bash
cd cpp
cmake --preset default
cmake --build --preset default
ctest --preset default
```

The browser tests are described under [Status](docs/status.md#tests).

## Contributing and security

[CONTRIBUTING.md](CONTRIBUTING.md) explains how to report bugs and send changes,
and [CHANGELOG.md](CHANGELOG.md) lists what is new. Please report security problems
privately, see [SECURITY.md](SECURITY.md); it also says how to run the server
safely.

## Licence

Copyright (C) 2026 the FetchStation contributors.

This program is free software: you can redistribute it and modify it under the
terms of the [GNU General Public License](LICENSE), version 3 or later. It comes
without any warranty. [THIRD_PARTY.md](THIRD_PARTY.md) names the original authors
and the libraries.

Download and share only what you have the right to.
