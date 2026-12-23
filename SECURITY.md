# Security

## Reporting a problem

Please do not open a public issue. Choose **Report a vulnerability** on the
**Security** tab of this repository, and describe:

- the version, shown at the bottom of each page;
- what an attacker can do, and what access they need first;
- the steps to repeat it.

This is a spare-time project, so an answer can take some days. Fixes are made for
the latest version only.

Problems in the original PHP application, TorrentFlux-NG, are not fixed here.

## Running it safely

- **Choose the administrator's password at once.** A new server starts with
  **admin / admin**, and whoever signs in first chooses the new password.
- **Do not put it directly on the internet.** Sign-in attempts are not limited.
  Use a VPN, or a reverse proxy that limits them.
- **Use HTTPS**, with a trusted certificate if others use the server.
- **Trust your administrators.** They can read and change all files in the
  download folder, and see the transfers of everyone.
- **Protect the data folder and backups.** They hold password hashes, cookies
  saved for sites, and links with the passwords in them.
- **Update regularly.** `cpp/scripts/deploy.sh --refresh` also updates the system
  packages of the image.

[Installation](docs/installation.md) explains HTTPS, the reverse proxy and updates.
