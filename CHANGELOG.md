# Changelog

Versions follow [Semantic Versioning](https://semver.org).

## 2.1.0

### Added

- Docker: downloads can be kept on an SMB or NFS share or another drive, set in
  `cpp/.env`. The deploy script checks the share before it replaces the server.

## 2.0.0

The first public version of FetchStation: a rewrite in C++ of the PHP application
TorrentFlux-NG 1.0git, which was based on torrentflux-b4rt 1.0 beta 2. The number
continues from there.

### Changed from the PHP version

- One server program does everything. PHP, a web server, MySQL and separate
  download programs are no longer needed.
- Torrents use libtorrent, and the database is SQLite.
- All pages are new, with light and dark themes and layouts for phones.
- Passwords are stored with Argon2id. Old ones are converted at the next login.

### Added

- SFTP, SCP, YouTube and eD2k downloads.
- Live updates of the transfer list.
- A video and music player with subtitles.
- HTTPS, with a certificate made at the first start.
- A new administrator password required at the first start.
- A deploy script that backs up first and returns to the old version if the new
  one does not start.
- Import of users and transfers from the PHP version's database.

### Not carried over

- Usenet, the eD2k Kad network and sharing files over eD2k.
- News and changelog in the administration.

See all [known limits](docs/status.md#known-limits).
