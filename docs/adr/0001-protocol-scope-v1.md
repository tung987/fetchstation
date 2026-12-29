# Protocol scope for v1

FetchStation's rewrite supports more protocols than the legacy PHP app ever did (native eD2k/Kad, YouTube, SFTP/SCP) and each native implementation carries a different cost and maintenance profile. We weighed shipping them all at once, cutting to legacy-parity, and a staged release; the decision fixes v1 as: **BitTorrent (libtorrent) + HTTP/HTTPS/FTP/FTPS/SFTP/SCP (libcurl) + YouTube (pure C++ extraction) + eD2k/Kad (vendored latest aMule master, GPL, sequenced last) + watch directories**, with **Usenet** and **RSS auto-download deferred to v1.x**.

## Considered Options

- **Legacy parity only** (BT via libtorrent + wget-family fetcher): cheapest, but abandons the stated goals (native aMule, YouTube, modern server).
- **Everything in v1** (all five protocols + Usenet + RSS): the maintenance treadmill of a hand-rolled YouTube extractor and the surgery to embed aMule would delay every release with no working intermediate.
- **Staged (chosen)**: v1 = BT + fetchers + YouTube + eD2k (sequenced last); Usenet and RSS as v1.x milestones.

## Consequences

- YouTube extraction is pure C++ — curl requests, no yt-dlp, no full JS engine. The one concession: a **micro JS evaluator** runs only the ~20-line nsig/signature functions from the player; all extraction logic stays C++. We own the maintenance treadmill of tracking YouTube player changes.
- eD2k/Kad reuses **latest aMule master, vendored into our tree and tracked upstream**; the project accepts **GPL**. Self-hosted deployment makes this costless.
- Product shape is fixed alongside scope: **self-hosted, multi-account, single admin**; v1 replaces **core flows only** (search engines, VLC, nfo, archive extraction, make-torrent, RSS deferred).

## Later changes

- eD2k became a small native client instead of a vendored aMule. Since 2.4.0 it searches Kad and can share files.
- Usenet was added in 2.4.0, with the programs `par2` and `unar` for repair and unpacking.
- RSS auto-download, torrent search, archive extraction and torrent creation are included after all.
