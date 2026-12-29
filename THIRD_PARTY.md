# Third-party software

## Original project

FetchStation is a C++ rewrite of
[TorrentFlux-NG](https://github.com/epsylon3/torrentflux) by epsylon3 and deadeyes.
That was based on torrentflux-b4rt by b4rt, lordnor, msn_exploder, munk, warion and
danez, which in turn was based on TorrentFlux. They are published under the GNU
GPL, version 2 or later.

## Libraries in the server

vcpkg downloads and builds these libraries, and they become part of the program.
Each licence text is in
`cpp/build/default/vcpkg_installed/x64-linux/share/<library>/copyright` after a
build. **Anyone who distributes a built program or Docker image must include these
texts and offer the source code, as the GPL requires.**

| Library | Licence |
|---|---|
| Drogon, c-ares, brotli, plog, JsonCpp | MIT (JsonCpp: or public domain) |
| Trantor, libtorrent, libssh2, usrsctp, libuuid | BSD, 3 clauses |
| Boost | Boost Software License 1.0 |
| curl | curl licence |
| OpenSSL | Apache 2.0 |
| Argon2 | CC0 or Apache 2.0 |
| libdatachannel, libjuice | MPL 2.0 |
| zlib | zlib licence |
| SQLite | Public domain |

GoogleTest (BSD, 3 clauses) is only used by the tests.

## Programs in the Docker image

The image is based on Ubuntu and installs FFmpeg, Python, curl, par2 and unar from
its packages. Their licences are in `/usr/share/doc` in the image.
