# Installation and configuration

This guide describes the C++20 Drogon server, its runtime configuration,
and production deployment. Run commands from the repository root unless noted.

## Prerequisites

Choose one:

- **Docker:** Docker Engine and sufficient disk space for downloaded data.
  This repository's Dockerfile requires a locally compiled executable first.
- **Source:** Linux, C++20 compiler (built and tested with GCC 11.4),
  CMake 3.28+, Ninja, Git, and vcpkg with `VCPKG_ROOT` configured.
  The vcpkg manifest defines the C++ dependencies, including Drogon,
  SQLite3, GoogleTest, libtorrent, curl, and Argon2.

On Ubuntu 22.04 or 24.04, this installs what a build needs:

```bash
sudo apt install build-essential ninja-build git curl zip unzip tar pkg-config \
  autoconf automake libtool python3-pip ffmpeg
python3 -m pip install --user 'cmake>=3.28'   # 22.04 only; 24.04: sudo apt install cmake
git clone https://github.com/microsoft/vcpkg ~/vcpkg
~/vcpkg/bootstrap-vcpkg.sh
export VCPKG_ROOT=~/vcpkg
```

Do not use `git clone --depth 1` for vcpkg: it needs its history to find the pinned
library versions. pip puts CMake into `~/.local/bin`, which must be in `PATH`.

## Docker installation

The runtime Docker image copies `cpp/build/release/fetchstation` and the
web pages in `cpp/web`.
Build it before building the image:

```bash
export VCPKG_ROOT=/path/to/vcpkg
cd cpp
cmake --preset release
cmake --build --preset release
cd ..
docker build -t fetchstation cpp/
docker volume create fetchstation-data
docker run -d --name fetchstation -p 8080:8080 -p 8443:8443 \
  -v fetchstation-data:/var/lib/fetchstation fetchstation
docker logs fetchstation
```

Access https://localhost:8443 and continue with the
[first-run setup](#first-run-setup). Persist `/var/lib/fetchstation` to
retain the SQLite database, downloads, uploads, and backups.
The database directory must be writable by the runtime process.

The repository also contains `cpp/docker-compose.yml`, which also publishes
the BitTorrent and eD2k ports. This script builds the release binary, then
starts the container or updates a running one, and waits until it is healthy:

```bash
export VCPKG_ROOT=/path/to/vcpkg   # needed for the first build only
cpp/scripts/deploy.sh
```

`FS_HTTPS_PORT` and `FS_PORT` change the ports, for example
`FS_HTTPS_PORT=443 FS_PORT=80 cpp/scripts/deploy.sh`. To keep them, write them
to a file `cpp/.env`.

To do it by hand, build the release binary, then run
`docker compose up -d --build` from `cpp/`.

The image is based on Ubuntu 22.04. A binary built on a system with a newer C
library does not start in it: build on Ubuntu 22.04, or change the `FROM` line in
`cpp/Dockerfile` to match your system.

### Downloads on a network share or another drive

Docker keeps downloads on its own disk, usually the system disk. For large files,
put them on a Windows, Samba, NAS or NFS share, or on another drive:

1. `cp cpp/.env.example cpp/.env && chmod 600 cpp/.env`
2. In `cpp/.env`, uncomment `COMPOSE_FILE` and one of the three blocks, and fill in
   the address and sign-in.
3. Run `cpp/scripts/deploy.sh`. It checks that the share can be written to before it
   replaces a running server.

The server runs as user and group 999. The SMB settings take care of that. For a
local folder, run `sudo chown 999:999 /mnt/bigdisk/fetchstation`; on an NFS server,
allow that user to write. Use a folder inside the drive, not its mount point:
Docker then refuses to start if the drive is missing, instead of filling the
system disk.

The database, logs and backups stay in the local volumes, because SQLite is not
safe on network shares. Keep `download_root` as it is.

If earlier downloads are in the Docker volume, the script stops and prints the
command that copies them. After a change of the share settings it prints how to
remove the old connection; the files on the share are kept. Docker stores the SMB
password in the volume settings, where everyone who may use Docker can read it, so
use an account that can only reach this share.

## Updating

Get the new code, then run `cpp/scripts/deploy.sh` again. The script:

1. builds the server and the image while the old version keeps running;
2. backs up the database, which then appears under **Administration > Backups**;
3. replaces the container, which takes some seconds; running transfers continue
   afterwards;
4. waits until the new version answers. If it does not start, the previous
   version is started again;
5. removes the image of the previous version and prints the address, and whether
   an administrator still has to choose a password.

Docker reuses the Ubuntu packages of the last build, such as `ffmpeg` and
`python3`. From time to time, get their security fixes as well:

```bash
cpp/scripts/deploy.sh --refresh
```

The libraries inside the server are updated separately, see
[Updating the libraries](#updating-the-libraries).

Users, settings and downloads are in Docker volumes and are kept. The server
updates the database itself at its start, also after restoring an older backup.

Versions before HTTPS support used http://localhost:8080. That address now leads
to https://localhost:8443. An administrator whose password is still **admin**
must choose a new one at the next visit. Other passwords stay as they are.

Without the script, make a backup first:
`fetchstation --config path/to/config.toml --backup`. This also works while the
server is running.

### Updating the libraries

Drogon, libtorrent, curl, OpenSSL, SQLite and the others come from vcpkg and are
part of the program. `builtin-baseline` in `cpp/vcpkg.json` names the vcpkg
commit that their versions are taken from, so every build uses the same ones,
whatever the state of the vcpkg folder. Move it on purpose, every few months or
when a library has a security fix:

```bash
git -C "$VCPKG_ROOT" pull && "$VCPKG_ROOT/bootstrap-vcpkg.sh"
cd cpp
"$VCPKG_ROOT/vcpkg" x-update-baseline     # Changes only vcpkg.json
cmake --preset release                    # Builds the new libraries; lists the versions
cmake --build build/release --parallel 3  # The server and all tests
ctest --test-dir build/release --output-on-failure
scripts/deploy.sh
```

If the build or a test fails, `git checkout vcpkg.json` goes back to the previous
versions, which vcpkg usually still has in its cache. Commit `vcpkg.json` when
everything works.

## Editing the web pages

The pages are plain files, separate from the C++ code:

- `cpp/web/templates/*.html`: one file for each page. `layout.html` is the
  navigation bar and footer around them.
- `cpp/web/static/css/style.css` and `cpp/web/static/js/sse-client.js`

A changed file is used from the next request on, without a build or a restart.
With Docker Compose, uncomment the `./web` line in `cpp/docker-compose.yml` to
edit them in place; otherwise, rebuild the image.

Templates use a part of the Mustache syntax:

| Syntax | Meaning |
|---|---|
| `{{name}}` | A value, escaped for HTML. |
| `{{{name}}}` | A value inserted as HTML. Only for HTML that is already safe. |
| `{{json name}}` | A value for use inside `<script>`. |
| `{{#name}}...{{/name}}` | Repeated for each item in a list, or shown if the value is set. |
| `{{^name}}...{{/name}}` | Shown if the value is missing, empty, or 0. |
| `{{> file}}` | Inserts another template. |

The controllers in `cpp/src/infrastructure/web` supply the values. A template
that uses an unknown value gives an error page, and the log names the value.

## Source build

```bash
git clone https://github.com/tung987/fetchstation.git fetchstation
cd fetchstation
export VCPKG_ROOT=/path/to/vcpkg
cd cpp
cmake --preset default
cmake --build --preset default --parallel 4
ctest --preset default --output-on-failure
```

Then set the folders in `cpp/config.toml` to ones you can write to, and start
the server from `cpp/`:

```bash
./build/default/fetchstation --config config.toml
```

YouTube downloads need `ffmpeg`, and extracting archives needs `python3`.

A suitable `VCPKG_ROOT` must contain
`scripts/buildsystems/vcpkg.cmake`. vcpkg resolves dependencies
from `cpp/vcpkg.json`. An initial install may require system development
libraries and additional time.

## Configuration

The example file is [`cpp/config.toml`](../cpp/config.toml).
Pass it explicitly using `--config path/to/config.toml` or
`--config=path/to/config.toml`. Relative paths are resolved from
the current working directory.

### `[server]`

| Option | Example default | Description |
|---|---|---|
| `port` | `8080` | HTTP listener port. |
| `host` | `"0.0.0.0"` | Bind address for HTTP and HTTPS; use 127.0.0.1 behind a local reverse proxy. |
| `https_port` | `8443` | HTTPS listener port. 0 or no option turns HTTPS off. |
| `https_redirect` | `true` | Send browsers from HTTP to HTTPS and refuse other HTTP requests, except `/health`. |
| `tls_certificate`, `tls_key` | `""` | Certificate chain and private key, see [HTTPS](#https). |

### `[database]`

| Option | Example default | Description |
|---|---|---|
| `path` | `"/var/lib/fetchstation/fetchstation.db"` | SQLite database file location. |

### `[security]`

| Option | Example default | Description |
|---|---|---|
| `argon2_iterations` | `3` | Argon2id time cost. |
| `argon2_memory_kb` | `65536` | Argon2id memory cost in KiB. |

### `[protocols]`

| Option | Example default | Description |
|---|---|---|
| `bittorrent_enabled` | `true` | Enable libtorrent transfers. |
| `http_enabled` | `true` | Enable libcurl transfer protocols. |
| `youtube_enabled` | `true` | Enable YouTube downloads. Needs `ffmpeg`. |
| `ed2k_enabled` | `true` | Enable eD2k downloads. Off when the option is missing. |
| `ed2k_port` | `4662` | Incoming eD2k connections. Forward it on your router. |
| `ed2k_servers` | four public servers | eD2k servers as `"host:port"`, used to find sources. They are run by third parties, who see this server's address and what it asks for. |

### `[watch_directories]`

| Option | Example default | Description |
|---|---|---|
| `paths` | `[]` | Directories checked every 10 seconds for new `.torrent` and `.nzb` files. A file that was taken is renamed to `*.added`. |

### `[rss_feeds]`

| Option | Example default | Description |
|---|---|---|
| `urls` | `[]` | RSS or Atom feeds, read every 30 minutes. |

### `[scheduler]`

| Option | Example default | Description |
|---|---|---|
| `poll_interval_ms` | `1000` | Background queue/scheduler polling interval in milliseconds. |

### `[paths]`

| Option | Example default | Description |
|---|---|---|
| `download_root` | `"/var/lib/fetchstation/downloads"` | Root directory for downloaded data. |
| `upload_dir` | `"/var/lib/fetchstation/uploads"` | Uploaded `.torrent` files. |
| `state_dir` | `""` | Saved torrent progress; empty means `resume` beside the database. |
| `log_directory` | `"/var/lib/fetchstation/logs"` | Transfer logs. |
| `backup_dir` | `"/var/lib/fetchstation/backups"` | Directory for SQLite database backups. |
| `web_root` | found beside the program | Folder with the web pages. See [Editing the web pages](#editing-the-web-pages). |

Arrays must be written on one line. The configuration path can also be given in
the `FS_CONFIG_PATH` environment variable.

Admin settings are stored in SQLite and override the file. They take effect at
once, except the download root, temporary directory and polling interval, which
need a restart.

### Free disk space

Downloads pause when less than 5 GB are free on the disk of their folder, and new
ones wait. The transfer list shows the reason. They continue by themselves when there
is a tenth more than the limit. Change the limit under **Settings > Server**; 0 turns
it off. Transfers that a user paused stay paused, and seeding goes on.

### RSS feeds

No feeds are set up at first. Add them under **Administration > RSS feeds** or
in the file; those in the file are added again at each start. The **RSS** page
lists up to 50 of the latest items of each feed. They are only downloaded by
themselves if **Download new RSS items** is on under **Settings > Transfers**.
That leaves out the items a feed holds when it is first read.

These feeds offer free software:

- `https://distrowatch.com/news/torrents.xml`
- `https://archlinux.org/feeds/releases/`

**Settings > RSS filters** chooses which new items are downloaded. Each line is a rule:

| Rule | Matches titles |
| --- | --- |
| `ubuntu 24.04` | with both words, in any order, in upper or lower case |
| `ubuntu -beta` | with `ubuntu` but without `beta` |
| `feed:example.org iso` | with `iso`, in feeds with `example.org` in their address |

### Speed schedule

**Settings > Speed schedule** limits all transfers together during chosen hours. Running
transfers get equal parts, and a lower limit of a transfer still applies. The hours are
those of the server: set `TZ`, such as `TZ=Europe/Berlin`, in `cpp/.env` for Docker.
**Settings > About** shows the server's clock.

### Notifications

Fill in one or more services under **Settings > Notifications**, save, and use **Send a
test message**. Messages contain the names of downloads of all users. Everybody who
knows a topic on a public ntfy server can read it, so choose one that is hard to guess.
Passwords and tokens are stored in the database, and so also in its backups.

**Discord**: open *Edit channel > Integrations > Webhooks*, create a webhook and copy its
address.

**WhatsApp** uses the official Cloud API of Meta, which needs some preparation:

1. Create an app with WhatsApp at <https://developers.facebook.com>. Its *API Setup* page
   shows the **phone number ID** and a test number that can send to a few numbers that you
   confirm there.
2. Create a system user in the business settings and a permanent **access token** for it
   with the permission `whatsapp_business_messaging`. The token on the *API Setup* page
   ends after a day.
3. Enter your own number with country code and only digits under **Send WhatsApp to**.
4. WhatsApp delivers free text only within 24 hours after you last wrote to the sending
   number. For messages at any time, create a template of the category *Utility* with two
   values, such as `{{1}}: {{2}}` with some words around them, wait for its approval, and
   enter its name and language. Meta may charge for template messages.

### Usenet

You need an account with a Usenet provider. Enter its server, user name and password under
**Settings > Usenet**, and use no more connections than your account allows. Then add an
NZB file: upload it on the Transfers page, put it in a watched folder, or paste the link of
an indexer. Feeds that offer NZB files work as RSS feeds.

Each download becomes a folder named after the NZB file. Missing or damaged pieces are
repaired if the post has enough PAR2 data, which is only downloaded when needed. Then RAR,
7z and ZIP archives are unpacked and removed. If one cannot be unpacked, it is kept, and
`Not unpacked.txt` in the folder says why. A password in the NZB file is used.

Without Docker, install the two programs for this: `sudo apt install par2 unar`.

### eD2k and Kad

FetchStation finds sources through eD2k servers and Kad, which has no servers. The members
of both see the address of this server and which files it looks for. Turn Kad off under
**Settings > eD2k** if you do not want that.

Sharing is off by default. When you turn it on, others can download the eD2k files that are
started from then on, during the download and after it, as long as the file stays in its
place unchanged. Only share what you may distribute. Port 4662 must be open from the
internet; otherwise others cannot reach you and the files are not announced.

### Automatic backups

The database is saved every 24 hours, and the last 7 automatic backups are kept. Change
this under **Settings > Automatic backups**. The backups are on the same disk as the
database: copy some to another place as well.

### Storage limits

Set a limit for a user under **Administration > Users > Edit**. Finished downloads count
as long as their files exist, also after they are removed from the list. A file that was
moved or renamed no longer counts, and neither do files that were uploaded or extracted.
Downloads above the limit wait and continue by themselves when there is room.

### Torrents through a VPN or proxy

**Settings > Torrent connection** sends torrents, their trackers and web links to
`.torrent` files through one connection:

- **Network interface**, such as `tun0`: it must exist where the server runs. In Docker
  that is inside the container, for example by sharing the network of a VPN container.
  The names of trackers are still looked up by the system's normal DNS.
- **SOCKS5 proxy**, such as `proxy.example.com:1080`: names are looked up by the proxy.
  Others cannot connect to you, so sharing is slower.

If the connection is missing, torrents wait instead of using another. Downloads from web
servers, Usenet and torrent search are not affected by this setting.

### Protocol notes

- **The local network** is closed to web, FTP and SSH downloads of users who are not
  administrators: they could otherwise read the pages of your router or of services on the
  server. Such a download fails with a message. An administrator can still add it.
- **BitTorrent** listens on port 6881 (TCP and UDP). To see whether your router forwards it,
  use **Administration → System check → Test ports**. It asks ifconfig.co, or else
  portcheck.transmissionbt.com, to connect over IPv4. UDP cannot be tested that way.
- **YouTube** limits many videos, mostly longer ones, to verified browser
  sessions. Those fail with a message saying so. Short videos usually work.
- **SFTP and SCP** links carry the sign-in: `sftp://user:password@host/path`, with
  special characters as `%20` and the like. Paths start at the root of the server;
  `/~/` is the home folder. Keys for signing in are not supported. The server
  trusts the key of another server at the first contact and keeps it in
  `known_hosts` beside the database. If the key changes later, downloads from
  there fail until the old key is removed from that file. SCP cannot continue a
  paused download and starts over.
- **eD2k** finds sources through servers, Kad and the links themselves. There is no
  search by name: add `ed2k://` links.
- **Usenet** reads links that end in `.nzb` and the usual ones of indexers, such as
  `/api?t=get&id=...`. The key in such a link is stored with the transfer.

## Importing from TorrentFlux-NG

TorrentFlux-NG is the PHP application that FetchStation replaces. Create a dump
of its database and import it while the server is stopped:

```bash
mysqldump --skip-extended-insert torrentflux > legacy.sql
./fetchstation --migrate-dump legacy.sql --database /var/lib/fetchstation/fetchstation.db
```

Users keep their passwords, which are stored securely at their next login. The
dump does not contain the `.torrent` files or web links, so transfers without a
usable info hash are listed as failed and must be added again. The import can be
repeated without creating duplicates.

## First-run setup

1. Ensure the database, download, and backup directories exist and are writable.
2. Start the service, open `https://localhost:8443` and accept the certificate
   (see [HTTPS](#https)).
3. Sign in with **admin / admin**, the initial account of a new database.
4. Choose a new password of at least 8 characters. Nothing else works before,
   and all other sessions of the account end.
5. Review administrator settings, download paths, and enabled protocols.
6. Create named user accounts rather than sharing the bootstrap account.
7. Create a database backup before significant configuration changes.

Whoever signs in first chooses the password, so do this before others can reach
the server.

### Persistence

SQLite tables include users, sessions, remember tokens, transfers,
admin and user settings, transfer profiles, user cookies, file checksums,
transfer statistics history, activity logs, messages, RSS feeds,
and RSS feed items. Back up the SQLite database using application
backup facilities and keep the download data volume separately.

## HTTPS

The server speaks HTTPS on port 8443. At the first start it makes its own
certificate in the `tls` folder beside the database and keeps using it. The
connection is encrypted, but browsers warn at the first visit because nobody
vouches for the certificate.

To use a trusted certificate with Docker Compose:

1. Put the certificate chain and the key into `cpp/certs`, as PEM files without
   a passphrase. The container's user must be able to read them.
2. Uncomment the `./certs` line in `cpp/docker-compose.yml`.
3. Set the files in `cpp/config.toml`:

   ```toml
   tls_certificate = "/etc/fetchstation/certs/fullchain.pem"
   tls_key = "/etc/fetchstation/certs/privkey.pem"
   ```

4. Run `cpp/scripts/deploy.sh`. If the files do not work, the server says why
   and does not start. Restart it after a renewal.

## Reverse proxy with nginx

Bind the application to a trusted interface when possible and
configure a reverse proxy for the public hostname.

```nginx
server {
    listen 80;
    server_name transfers.example.com;

    location / {
        proxy_pass http://127.0.0.1:8080;
        proxy_http_version 1.1;
        proxy_set_header Host $host;
        proxy_set_header X-Real-IP $remote_addr;
        proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
        proxy_set_header X-Forwarded-Proto $scheme;
        proxy_set_header Upgrade $http_upgrade;
        proxy_set_header Connection "upgrade";
        proxy_read_timeout 3600s;
        client_max_body_size 1g;
    }
}
```

WebSocket upgrades require the `Upgrade` and `Connection` headers.
Long-lived SSE streams may also benefit from disabling response buffering
with `proxy_buffering off;` for `/api/events`.

nginx can also provide HTTPS. On Debian/Ubuntu, Certbot obtains a certificate
from Let's Encrypt:

```bash
sudo certbot --nginx -d transfers.example.com
```

The `X-Forwarded-Proto` header tells the server that the browser uses HTTPS.
Without it, or while nginx itself only speaks HTTP, requests are sent to port
8443: set `https_redirect = false` then. Block direct access to ports 8080 and
8443 with the firewall.

## Further reading

- [API reference](api-reference.md)
- [Project status](status.md)
- [Documentation index](README.md)
