# FetchStation runtime image, built from a locally compiled binary.
FROM ubuntu:22.04

LABEL org.opencontainers.image.title="FetchStation" \
      org.opencontainers.image.description="Web-based transfer control server" \
      org.opencontainers.image.licenses="GPL-3.0-or-later"

# Install runtime dependencies and create an unprivileged service account.
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    libstdc++6 \
    curl \
    ca-certificates \
    ffmpeg \
    par2 \
    python3 \
    tzdata \
    unar \
    && rm -rf /var/lib/apt/lists/* \
    && groupadd --system tfuser \
    && useradd --system --gid tfuser --home-dir /var/lib/fetchstation --shell /usr/sbin/nologin tfuser \
    && mkdir -p /etc/fetchstation \
        /var/lib/fetchstation/downloads \
        /var/lib/fetchstation/uploads \
        /var/lib/fetchstation/logs \
        /var/lib/fetchstation/backups \
    && chown -R tfuser:tfuser /var/lib/fetchstation \
    && chmod 0750 /var/lib/fetchstation \
        /var/lib/fetchstation/downloads \
        /var/lib/fetchstation/uploads \
        /var/lib/fetchstation/logs \
        /var/lib/fetchstation/backups

# Built with: cmake --preset release && cmake --build --preset release
# --chmod sets modes without storing the files in a second layer.
COPY --chown=root:root --chmod=0755 build/release/fetchstation /usr/local/bin/fetchstation
COPY --chown=root:root web /usr/local/share/fetchstation/web
COPY --chown=root:root --chmod=0644 config.toml /etc/fetchstation/config.toml

WORKDIR /var/lib/fetchstation
USER tfuser

# Web interface (HTTP and HTTPS), BitTorrent and eD2k.
EXPOSE 8080 8443 6881/tcp 6881/udp 4662

HEALTHCHECK --interval=30s --start-period=10s --timeout=5s --retries=3 \
    CMD curl -f http://localhost:8080/health || exit 1

CMD ["fetchstation", "--config=/etc/fetchstation/config.toml"]