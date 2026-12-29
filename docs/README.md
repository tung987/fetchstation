# FetchStation

## Documentation guides

| Document | Description |
|---|---|
| [Project README](../README.md) | Project summary, features, quick start, and architecture |
| [Installation](installation.md) | Docker, source builds, configuration, first run, proxy, and TLS |
| [Changelog](../CHANGELOG.md) | What is new in each version |
| [Contributing](../CONTRIBUTING.md) | Bug reports, development setup, and pull requests |
| [Security](../SECURITY.md) | Reporting problems, and running the server safely |
| [Third-party software](../THIRD_PARTY.md) | Original authors, libraries, and licences |
| [API reference](api-reference.md) | HTTP routes grouped by controller and feature |
| [Status](status.md) | What works, known limits, tests, and code layout |
| [UI specification](ui-specification.md) | Pages, templates, shared styles, and themes |
| [Architecture decisions](adr/) | Architecture decision records |

## Overview

FetchStation is a native C++ web-based transfer control server, rewritten from the PHP application TorrentFlux-NG. It allows you to manage BitTorrent, HTTP/HTTPS/FTP/SFTP/SCP, YouTube, eD2k and Usenet transfers from anywhere using a modern web interface built on Drogon.

## Architecture

The project follows a layered architecture (ADR-0003):

- **Domain** — framework-independent models: User, Transfer, TransferEvent
- **Application** — service contracts: TransferManager, QueueManager, EventBus, repositories
- **Infrastructure** — concrete implementations: SQLite persistence, Drogon web host, event bus

## Protocol Scope (v1)

Per ADR-0001:

- BitTorrent via libtorrent (in-process)
- HTTP/HTTPS/FTP/FTPS/SFTP/SCP via libcurl + libssh2
- YouTube via native C++ extractor (InnerTube API) and ffmpeg
- eD2k via a small native C++ client with Kad and optional sharing. ADR-0001 planned a vendored aMule instead
- Watch directories

RSS auto-download is available and off by default. Usenet (NZB) was added in 2.4.0.

## Requirements

- Linux
- A C++20 compiler; built and tested with GCC 11.4
- CMake 3.28+ with Ninja
- vcpkg for the dependencies: Drogon, SQLite3, libtorrent, curl, Argon2, GoogleTest

See [Installation](installation.md) for the build steps.

## Project Structure

```
fetchstation/
├── docs/               # Guides, status, ADRs
│   ├── README.md       # This file
│   ├── status.md       # Current implementation status
│   └── adr/            # Architecture decision records
└── cpp/                # C++ implementation
    ├── CMakeLists.txt
    ├── CMakePresets.json
    ├── vcpkg.json
    ├── src/
    │   ├── domain/     # Domain models
    │   ├── application/ # Application services
    │   └── infrastructure/ # Concrete implementations
    ├── web/            # HTML templates, CSS and JavaScript
    ├── scripts/        # deploy.sh: build and start with Docker
    └── tests/          # GoogleTest and browser tests
```

## Support

See [Status](status.md) for what works, and [Contributing](../CONTRIBUTING.md) for how to report a bug.
