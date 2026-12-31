# Changelog

Versions follow [Semantic Versioning](https://semver.org).

## 2.15.0

### Changed

- The page of a transfer looks and works like the transfer list: time left, progress, speed and the action
  buttons are at the top and stay up to date. Five tabs replace ten: Overview, Files, Peers, Settings and Log.
  Earlier addresses, such as `#hosts`, still work.
- Speed limits of a transfer are in KB/s, as in the settings, instead of bytes per second.
- Checksums are calculated in the background when you ask for them, and show their progress.
  `GET /api/transfers/{id}/checksums` only tells what is known; a `POST` starts the calculation.

### Fixed

- Checksums failed for all files if one was skipped, moved or deleted, and large files kept the page loading
  and the server busy.
- Torrents from magnet links stood still for up to a minute after their file list arrived.
- The peers of a torrent no longer include its seeds a second time.
- The transfer list no longer asks for the statistics of finished downloads every ten seconds.

## 2.14.0

### Added

- A logo: a sheepdog that fetches, with a download arrow as the white stripe on its face. It is in the
  title, on the sign-in page, in the browser tab and on the home screen of phones.

### Fixed

- The links at the top fit in one line in every window. In narrow ones the last of them were cut off.

## 2.13.0

### Changed

- Torrent search shows up to 500 results instead of 50, with a button for the next 50.
  How many there are depends on the sites.

### Fixed

- The Admin menu stays open while the mouse moves down into it. A small gap below the button closed it.

## 2.12.0

### Added

- Torrent search on DMHY (share.dmhy.org), mostly for anime. It does not tell sizes or seeds, so those
  show as "—". If search settings were saved before, turn it on under Administration, Search engines.

## 2.11.0

### Added

- Administration, System check: a button tests whether the BitTorrent and eD2k ports can be reached
  from the internet, and says what to do if not. A service outside connects to them, so it only runs on demand.

### Fixed

- A download that finishes while the Transfers page is open shows 100%. Its bar stopped at the last
  number from before the end, such as 99.5%, until the page was loaded again.

## 2.10.0

### Added

- Torrent search on TorrentClaw, with magnet links. It needs a free API key, which an administrator
  enters under Settings, Search engines. Without a key it is not offered on the Search page.

### Changed

- The Files and Checksums tabs of a transfer look and work like the Files page: file icons, a download
  button and a menu for the other actions. Checksums no longer run off the page.
- The Search page says why a site gave no results if the key was not accepted or there were too many searches.

### Fixed

- The page of a torrent offers its .torrent file again, if one was uploaded. File priorities show for torrents only.

## 2.9.2

### Changed

- Addresses that do not exist show a page of FetchStation with a way back, and API routes answer
  in JSON. The page before named the web framework and its version.
- The sign-in page no longer shows the version of FetchStation.

## 2.9.1

Security fixes. Everyone should update, above all servers with several accounts.

### Security

- Downloaded files could be opened as pages of the site under `/downloads/`. A web page in a
  torrent could then act in the name of whoever opened it, administrators included, and signed-in
  users could read text, pictures and pages of others. Such addresses now answer 404.
- Users who are not administrators could move, rename, read and extract files of others with the
  tools of a transfer of their own. They now reach only the files that their finished transfers
  really wrote.
- Deleting a torrent with its files could delete files of others, if the torrent was made to list
  their names. Only files that the torrent downloaded are deleted.
- A new torrent no longer replaces other files that happen, or were chosen, to have the same
  names. It fails with a message, and can be added again with another folder.
- A new password signs out all other devices, also those with **Remember me**.
- The Files page shows users who are not administrators only their own finished downloads, and
  only administrators can make torrents.
- Downloads of users who are not administrators no longer reach the server itself or its local
  network, also not through a redirect. Administrators can still download from there.
- Signing in takes as long for unknown usernames as for known ones, and pages are sent with
  `Content-Security-Policy` and other protective headers.

### Fixed

- The Files tab of a transfer works for users who are not administrators, and for transfers that
  are not saved directly in the download folder.

## 2.9.0

### Added

- Files and folders can be copied in the Files page, several at once. Copies run on the server,
  one after another, and show their progress, speed and time left. They can be stopped, and go on
  when the page is closed. On file systems such as Btrfs a copy is made at once and takes no
  extra space until one of the two is changed.
- People can change their own username in Profile, with their password. The account and everything
  in it stay the same. With home folders turned on, new downloads go to a folder with the new name.

## 2.8.0

### Added

- The Files page can move and rename folders as well as files, make new folders, and move or
  delete several items at once. The folder to move to is chosen from a list.
- Finished transfers follow their files: **Open folder**, deleting with files and storage limits
  still work after a move.

### Changed

- Files that a transfer is still downloading or seeding are not moved or renamed.
- Moving and renaming tell what is wrong in plain words.

### Fixed

- Moving a file could replace another one that appeared at the same moment.

## 2.7.0

### Added

- **Stop seeding at ratio** under **Settings > Queue and seeding** ends seeding for every torrent
  that has no ratio of its own, including those that are seeding now. It is off at first.
- **Stop all seeding** above the list on the Transfers page.

### Changed

- A ratio of 0 in a transfer or a profile now means the server setting instead of no limit.
- Turning off seeding in the settings also ends torrents that are seeding already.

### Fixed

- **Stop Selected** did nothing for torrents that were seeding.
- The list still said that a torrent was seeding after that had ended by itself.

## 2.6.0

### Added

- Films and series are listed with a readable title, such as **Paper Plane (2026)**, and the
  quality, source and languages below it. The full name is shown if the title is unclear or
  two transfers would look the same, and when pointing at a title. Files are not renamed.
- Each transfer also tells how much of it is done, its upload speed, how much was uploaded with
  the ratio, what kind it is, when it was added and into which folder below the download folder.
- `.torrent` and `.nzb` files and links can be dropped anywhere on the Transfers page.
- Transfers that wait say why, such as that nobody with the file was found.

### Changed

- Links and files are added in one box. Titles and times in the list are smaller.

## 2.5.0

### Changed

- Every transfer in the list starts with the time that is left, or says that it is ready,
  paused or waiting. Its progress bar is wide, and its size, speed and peers are below it.
- Each transfer has one main button, **Pause**, **Resume**, **Start**, **Restart** or
  **Open folder**. The other actions are in the **⋯** menu next to it.
- Deleting asks with buttons, **Keep files** or **Delete files too**. There is nothing to type.
- Filters for downloading, queued, paused and seeding transfers replace the five boxes and
  **Hide seeding**. The top of the page shows the total speeds and the free disk space.
- On a phone the whole list fits the screen, without scrolling sideways.
- **Sort by** replaces the column headings.

## 2.4.5

### Fixed

- Long names in the transfer list are shown on up to three lines. They were cut too early,
  and in the middle of a character, which showed a ◆ with a question mark in Chinese names.

## 2.4.4

### Added

- Torrents that are seeding are shown under **Transfers**, with their upload speed and a
  **Stop seeding** button, and are marked in the history.
- Every transfer in the history has a **Delete** button, which keeps the downloaded files
  or deletes them too. **Download again** asks first.

### Fixed

- **Download again** works for torrents that are still seeding or that stopped seeding.
- The list says when files are being checked, as the progress is then that of the check.
- Adding a torrent again is no longer shown as an error: the page says how many were added
  and how many were already there. Finished torrents that are still seeding are named as such.

## 2.4.3

### Added

- **Clear failed** in the history removes all failed transfers at once. Finished files stay.

### Changed

- A torrent that is already in the list is refused at once with a message, also when it
  comes from a magnet link, instead of being added and then failing.

## 2.4.2

### Added

- Several magnet links, URLs or eD2k links can be added at once, one per line. Links that
  cannot be added stay in the box with the reason.

### Fixed

- Uploaded torrents show their real name instead of random letters, also those that are
  already in the list. Torrents from links show it once it is known.
- Uploaded torrent and NZB files appear in the list, with their progress, without
  reloading the page by hand.
- Adding a torrent twice says that it is already in the list.

## 2.4.1

### Fixed

- Pages without colours and layout in some browsers: the style sheet, the script and
  the pages were sent with two content types.

## 2.4.0

### Added

- Usenet downloads from NZB files: upload them, put them in a watched folder, or use the
  link of an indexer or RSS feed. Damaged downloads are repaired with PAR2 data, and RAR,
  7z and ZIP archives are unpacked. Enter your news server under **Settings > Usenet**.
- eD2k finds sources through Kad, the network without servers, and can share the files
  it downloads. Sharing is off by default: turn it on under **Settings > eD2k**.
- Notifications by WhatsApp and Discord.

### Changed

- The Docker image contains `par2` and `unar`. An installation without Docker needs them
  to repair and unpack Usenet downloads.

### Fixed

- eD2k downloads with a speed limit are no longer much slower than the limit.

## 2.3.0

### Added

- Notifications by Telegram, ntfy, email or a webhook when a download finishes, fails
  or waits for space. Set them up under **Settings > Notifications**, with a test
  button.
- RSS filters choose which new feed items are downloaded.
- A speed schedule: a limit for all transfers together during chosen hours and days.
- Automatic backups of the database, daily and on by default. The last 7 are kept, and
  backups made by hand are never deleted.
- Torrents can use a VPN interface or a SOCKS5 proxy. They do not go around it when it
  is missing.
- A storage limit for each user. Downloads above it wait until there is room.

### Changed

- The Docker image knows all time zones. Set yours with `TZ` in `cpp/.env`.

## 2.2.0

### Added

- Downloads pause before the disk is full and continue by themselves when there is
  space again. The limit is 5 GB; change it under **Settings > Server > Keep free on
  the disk**, or turn it off with 0. Seeding goes on.
- Repeated wrong passwords must wait: 5 seconds after the fifth, then twice as long
  each time, up to 5 minutes.

### Fixed

- The system check writes a test file instead of looking at the permissions, so it
  notices folders and shares that only others may write to. It also reports a
  download folder with less free space than the limit.
- The transfer list shows the right status after a live update, not a number.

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
