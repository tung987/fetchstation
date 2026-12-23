#!/bin/bash
# Builds FetchStation and starts it with Docker Compose, or updates a running one.
#
#   cpp/scripts/deploy.sh [--refresh]
#
#   --refresh   also get the latest Ubuntu packages for the image, such as security
#               fixes for ffmpeg; takes longer and needs the internet
#
# Settings, as environment variables:
#   VCPKG_ROOT     vcpkg folder; needed for the first build only
#   JOBS           files compiled at the same time (default 3; each needs much memory)
#   FS_HTTPS_PORT  port of the web interface (default 8443)
#   FS_PORT        port that leads there from plain HTTP (default 8080)
#   FS_SHARE_SKIP_OLD=1  switch to a download share although older downloads are
#                  still in the Docker volume, where the server no longer sees them
#
# These and the settings for keeping downloads on a network share or another drive
# can also be written to cpp/.env; see cpp/.env.example.
#
# Users, settings and downloads are in Docker volumes and stay as they are. The
# database is backed up before an update, and the previous version is started
# again if the new one does not work.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

fail() { echo "Deployment failed: $*" >&2; exit 1; }

build_options=()
[ $# -le 1 ] || fail "too many options; see --help"
case "${1:-}" in
    "") ;;
    --refresh) build_options=(--pull --no-cache) ;;
    -h|--help) sed -n '2,/^set /{/^#/s/^# \{0,1\}//p}' "scripts/$(basename "${BASH_SOURCE[0]}")"; exit ;;
    *) fail "unknown option $1; see --help" ;;
esac

for tool in cmake ninja docker curl; do
    command -v "$tool" > /dev/null || fail "$tool is not installed"
done
docker compose version > /dev/null 2>&1 || fail "the Docker Compose plugin is not installed"
docker info > /dev/null 2>&1 || fail "Docker is not running, or you may not use it"

docker compose config -q || fail "the Docker Compose settings are not valid; check cpp/.env"

# Downloads on a network share or another drive (docker-compose.share.yml)
share_volume=
if docker compose config --volumes | grep -x fetchstation_share > /dev/null; then
    share_volume=$(docker compose config | sed -n 's/^name: //p')_fetchstation_share
    setting() { docker compose config --environment | sed -n "s/^$1=//p"; }
    wanted="$(setting FS_SHARE_TYPE)|$(setting FS_SHARE)|$(setting FS_SHARE_OPTIONS)"
    # Docker keeps the settings a volume was made with, so new ones would be ignored.
    if current=$(docker volume inspect -f '{{.Options.type}}|{{.Options.device}}|{{.Options.o}}' "$share_volume" 2> /dev/null) \
        && [ "$current" != "$wanted" ]; then
        fail "the share settings in cpp/.env have changed. Remove the old connection, then run this again.
The files on the share are not deleted:
  (cd '$PWD' && docker compose rm -sf fetchstation && docker volume rm $share_volume)"
    fi
fi

# An earlier build knows where vcpkg is.
if [ -z "${VCPKG_ROOT:-}" ] && [ -f build/release/CMakeCache.txt ]; then
    VCPKG_ROOT=$(sed -n 's|^CMAKE_TOOLCHAIN_FILE:[A-Z]*=\(.*\)/scripts/buildsystems/vcpkg.cmake$|\1|p' build/release/CMakeCache.txt)
fi
export VCPKG_ROOT="${VCPKG_ROOT:-}"
[ -f "$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" ] || fail "set VCPKG_ROOT to your vcpkg folder"

echo "== Building the server"
cmake --preset release
cmake --build --preset release --parallel "${JOBS:-3}"

echo "== Building the image"
old_container=$(docker compose ps -aq fetchstation)
old_image=
[ -z "$old_container" ] || old_image=$(docker inspect -f '{{.Image}}' "$old_container")
docker compose build "${build_options[@]}"

# Checked before the running server is touched: returning to the previous version
# would need the share as well.
if [ -n "$share_volume" ]; then
    echo "== Checking the download share"
    docker compose run --rm --no-deps -T fetchstation sh -c \
        'cd /var/lib/fetchstation/downloads && f=$(mktemp .write-test.XXXXXX) && rm "$f" && df -h .' < /dev/null \
        || fail "the download share cannot be mounted or written to by user 999, so nothing was changed; check cpp/.env"

    # Earlier downloads in the data volume are hidden behind the share.
    data_volume=
    [ -z "$old_container" ] || data_volume=$(docker inspect -f \
        '{{range .Mounts}}{{if eq .Destination "/var/lib/fetchstation"}}{{.Name}}{{end}}{{end}}' "$old_container")
    if [ -z "${FS_SHARE_SKIP_OLD:-}" ] && [ -n "$data_volume" ] && ! docker inspect -f '{{range .Mounts}}{{println .Destination}}{{end}}' "$old_container" \
            | grep -x /var/lib/fetchstation/downloads > /dev/null \
        && [ -n "$(docker compose run --rm --no-deps -T -v "$data_volume:/old:ro" fetchstation \
            ls -A /old/downloads < /dev/null)" ]; then
        fail "there are downloads in the Docker volume that the share would hide. Nothing was changed.
Copy them to the share, then run this again with FS_SHARE_SKIP_OLD=1:
  (cd '$PWD' && docker compose stop fetchstation && docker compose run --rm --no-deps -v $data_volume:/old:ro fetchstation cp -rn /old/downloads/. /var/lib/fetchstation/downloads/)"
    fi
fi

echo "== Backing up the database"
docker compose run --rm --no-deps -T fetchstation \
    fetchstation --config=/etc/fetchstation/config.toml --backup < /dev/null | grep -v '^FetchStation$\|^Config:' \
    || fail "no backup was made, so nothing was changed"

echo "== Starting the container"
if ! docker compose up -d --wait --wait-timeout 120; then
    docker compose logs --tail 30 >&2 || true
    [ -n "$old_image" ] || fail "the server did not start; see the messages above"
    echo "== Returning to the previous version" >&2
    docker tag "$old_image" "$(docker compose config --images | head -n 1)"
    docker compose up -d --wait --wait-timeout 120 || fail "the previous version did not start either; see docker compose logs"
    fail "the new version did not start (see the messages above); the previous one is running again"
fi

echo "== Checking"
http=$(docker compose port fetchstation 8080)
https=$(docker compose port fetchstation 8443)
address=https://localhost:${https##*:}
if ! curl -fsk --max-time 10 -o /dev/null "$address/health"; then
    address=http://localhost:${http##*:}
    curl -fs --max-time 10 -o /dev/null "$address/health" || fail "the server runs but does not answer at $address"
    echo "HTTPS is off or not reachable"
fi

# The image of the previous version, unless something else uses it
if [ -n "$old_image" ] && [ "$(docker image inspect -f '{{len .RepoTags}}' "$old_image" 2> /dev/null)" = 0 ]; then
    docker image rm "$old_image" > /dev/null 2>&1 || true
fi

echo "== FetchStation is running at $address"
container=$(docker compose ps -q fetchstation)
if [ "$container" != "$old_container" ]; then
    docker logs "$container" 2> /dev/null | grep '^Password needed:' || true
fi
case "$address" in https:*) echo "The browser warns at the first visit if the server uses its own certificate." ;; esac
