# UI specification

How the web interface is built. To change a page, see
[Editing the web pages](installation.md#editing-the-web-pages).

## Principles

1. **Everything has a control.** Each action has a button or form, not only an API.
2. **Server-rendered pages with plain JavaScript.** No framework and no build step.
3. **HTML stays out of C++.** Controllers supply values; templates hold the markup.
4. **Live where it matters.** Transfers update through WebSocket, or Server-Sent
   Events if that fails.
5. **Usable on a phone.** No page scrolls sideways at 390 px.
6. **Plain words.** Pages say what an action does, ask before deleting, and show
   the server's reason when something fails.

## Pages

| Page | Address | Template | Notes |
|---|---|---|---|
| Login | `/login` | `login.html` | |
| First password | `/first-password` | `first_password.html` | The only page for the initial account until it has a new password |
| Transfers | `/` | `dashboard.html` | Add by link or file, live table, bulk actions, paging |
| Transfer detail | `/transfers/{id}` | `transfer_detail.html` | Status, progress and actions at the top, as in the list; tabs Overview, Files (with checksums), Peers (torrents), Settings and Log. The address can name one, such as `#files` |
| Files | `/dir` | `files.html` | Folders first; sort, filter, file actions; player for video (window) and music (bar) |
| File tools | `/tools/*` | `file_tool.html`, `nfo.html` | Move, rename, extract, NFO |
| RSS | `/rss` | `rss.html` | Items of all feeds, newest first; one feed with `#feed-{id}` |
| Search | `/search` | `search.html` | |
| Make torrent | `/maketorrent` | `make_torrent.html` | |
| History | `/history` | `history.html` | The latest 100 finished transfers; filter by result |
| Messages | `/messages` | `messages.html`, `message.html` | |
| Activity | `/activity` | `activity.html` | |
| Statistics | `/stats` | `stats.html` | 30 days, this year, or all years |
| Profile | `/profile` | `profile.html` | |
| Administration | `/admin` | `admin.html` | One section at a time, such as `#backups` |
| Settings | `/admin/settings` | `settings.html` | One section at a time |
| Monitor | `/admin/monitor` | `monitor.html` | |

`layout.html` is the navigation bar and footer around the pages. The pages under
`/prototype/` are old drafts.

## Files

- `cpp/web/templates/`: one file per page, with styles and scripts that only that
  page needs. `file_icons.html` holds the file icons for Files, History and RSS.
- `cpp/web/static/css/style.css`: everything shared.
- `cpp/web/static/img/`: the logo, a sheepdog whose white blaze is a download arrow. `icon.svg` is
  a simpler drawing for the browser tab, `icon.png` one for the home screen of phones.
- `cpp/web/static/js/sse-client.js`: live updates, transfer actions, the detail
  tabs, and helpers such as `showToast`, `formatBytes` and `getCsrfToken`.

## Styles

`style.css` has three parts:

1. **Palette:** raw color scales in `:root`.
2. **Base:** layout and components, inside `@layer tf-base`.
3. **Themes:** colors only, outside the layer, so they win without `!important`.

### Semantic tokens

Themes speak in semantic tokens, not raw hex. Consumers (base primitives and
page markup alike) reference only these:

| Group | Tokens |
|---|---|
| Surfaces | `--tf-bg-canvas`, `--tf-bg-surface`, `--tf-bg-raised`, `--tf-bg-hover`, `--tf-bg-inset` |
| Text | `--tf-text`, `--tf-text-secondary`, `--tf-text-muted`, `--tf-text-inverse` |
| Borders | `--tf-border`, `--tf-border-strong`, `--tf-border-focus` |
| Accent | `--tf-accent`, `--tf-accent-hover`, `--tf-accent-soft`, `--tf-accent-ink`, `--tf-accent-ring` |
| Status roles | `--tf-{success,warning,danger,info}` solid + `-hover`, plus `-soft`/`-ink` pairs for badges and toasts |
| Geometry | `--tf-radius-*`, `--tf-space-*`, `--tf-control-compact` (32px), `--tf-control-small` (28px), `--tf-control` (44px) |
| Effects | `--tf-shadow-sm/md/lg`, `--tf-overlay`, `--tf-progress-track` |

### Theme catalog

| Theme | Body class | Behavior |
|---|---|---|
| Paper (light) | `body.theme-light` | Warm neutral light surfaces, blue accent at 600 level |
| Graphite (dark) | `body.theme-dark` | Deep neutral dark surfaces, accent lifted to 400 level for contrast |
| Auto | `body.theme-auto` | `color-scheme: light dark`; resolves via `prefers-color-scheme` |

The active theme is chosen by the client: `tf-theme` in localStorage applies
before first paint, then `GET /api/profile/display` persists the choice to the
server per user. Valid values: `light`, `dark`, `auto`.

### Control sizing policy

Compact controls (toolbars, table actions, popup items) target **32px**
(`.btn`); small actions (table row chips) target **28px** (`.btn-sm`);
standalone primary actions (login submit, page-level buttons) target **44px**
(`.btn--lg` / `.login-button`). Sizes do not change with pointer type. Every
control keeps a visible `:focus-visible` indicator, and
`prefers-reduced-motion` disables all animation.

### Shared components

| Class | Use |
|---|---|
| `.page-header`, `.page-subtitle` | Title of a page, with its main controls |
| `.btn`, `.btn-primary`, `.btn-danger-outline`, `.btn-sm` | Buttons |
| `.card`, `.empty-state` | Boxes, and the text for an empty one |
| `.list-card`, `.list-table`, `.item-name`, `.item-buttons` | Lists of files, history and feed items |
| `.list-filter`, `.segmented` | Filter box, and a choice between a few views |
| `.settings-layout`, `.settings-nav`, `.settings-panel`, `.setting-row`, `.switch` | Settings and Administration |
| `.status-badge`, `.badge` | State of a transfer; other short labels |
| `.toast` | Messages that go away; use `showToast(text, type)` |

### Status Colors

Badges and toasts use the role's `-soft` background with `-ink` text; each
theme maps the roles onto its ramp:

| Status | Role | Badge Class |
|---|---|---|
| Running | success (green) | `.status-running` |
| Paused | warning (amber) | `.status-paused` |
| Queued | neutral (gray) | `.status-queued` |
| Completed | info (blue) | `.status-completed` |
| Failed | danger (red) | `.status-failed` |
