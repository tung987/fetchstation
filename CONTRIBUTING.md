# Contributing

Bug reports, ideas and pull requests are welcome.

## Reporting a bug

Open an issue and use the bug report form. The version is shown under
**Administration > Settings > About** and at the bottom of each page. Remove
passwords, cookies and private links from logs and screenshots first.

Report security problems privately, as described in [SECURITY.md](SECURITY.md).

## Setting up

You need Linux, a C++20 compiler (tested with GCC 11), CMake 3.28+, Ninja, Git
and vcpkg. See [Installation](docs/installation.md#prerequisites) for the
commands. Then:

```bash
cd cpp
cmake --preset default
cmake --build --preset default --parallel 3
ctest --preset default
```

The first build also compiles the libraries, which can take an hour. Each
parallel job can need more than 1 GB of memory, so choose a lower number on a
small machine.

Some tests need `python3` with `paramiko`, and `ffmpeg`. The browser tests need
Playwright, see [Tests](docs/status.md#tests).

## Making a change

- **Keep the layers apart.** `domain` knows nothing of the web or the database,
  `application` defines what it needs, and `infrastructure` implements it. See
  [ADR-0003](docs/adr/0003-web-framework-architecture.md).
- **Keep HTML out of C++.** Pages are in `cpp/web/templates`, and controllers only
  supply their values. The
  [template syntax](docs/installation.md#editing-the-web-pages) is short.
- **Escape values.** Use `{{name}}`; `{{{name}}}` is only for HTML that is
  already safe.
- **Add a test** that fails without your change.
- **Update the docs** when behaviour, options or routes change, and add a line to
  [CHANGELOG.md](CHANGELOG.md).
- **Library versions** are pinned. Change them in a pull request of their own, see
  [Updating the libraries](docs/installation.md#updating-the-libraries).

Keep a pull request to one subject, and say what you changed, why, and how you
tested it. Please be polite and patient with each other.

## Licence

By contributing, you agree that your work is published under the project's
licence, the [GNU GPL, version 3 or later](LICENSE).
