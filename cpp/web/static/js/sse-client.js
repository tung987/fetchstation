// FetchStation SSE Client and page actions
async function loadDisplayPreferences() {
    try {
        const response = await fetch('/api/profile/display');
        if (!response.ok) return;
        const config = await response.json();
        const theme = ['light', 'dark', 'auto'].includes(config.theme) ? config.theme : 'dark';
        // A locally selected theme takes priority during this browser session.
        // Do not overwrite it with an older server preference on page load.
        const localTheme = localStorage.getItem('tf-theme');
        if (!FS_THEMES.includes(localTheme)) applyTheme(theme);
        const table = document.getElementById('dashboard-transfers');
        const hidden = new Set(config.hidden_columns || []);
        document.querySelectorAll('.transfer-list-controls [data-column], #dashboard-transfers [data-column]')
            .forEach(part => { part.hidden = hidden.has(part.dataset.column); });
        if (table) transferPager.start(table, config);
        document.querySelectorAll('[data-timestamp]').forEach(element => {
            const date = new Date(element.dataset.timestamp);
            if (Number.isNaN(date.getTime())) return;
            if (config.date_format === 'iso') element.textContent = date.toISOString();
            else if (config.date_format === 'absolute') element.textContent = date.toLocaleString();
            else element.textContent = formatAgo((Date.now() - date.getTime()) / 60000);
            element.title = date.toLocaleString();
        });
    } catch (error) { console.warn('Display preferences unavailable', error); }
}
document.addEventListener('DOMContentLoaded', loadDisplayPreferences);

// The footer of the transfer list: what is shown, page numbers and page size.
const transferPager = {
    sizes: [10, 25, 50, 100],
    size: 25,
    page: 0,
    config: null,

    start(table, config) {
        this.config = config;
        this.table = table;
        if (this.sizes.includes(config.rows_per_page)) this.size = config.rows_per_page;
        this.footer = document.createElement('div');
        this.footer.className = 'pager';
        this.summary = document.createElement('span');
        this.summary.className = 'pager-summary';
        this.summary.setAttribute('role', 'status');
        this.pages = document.createElement('nav');
        this.pages.className = 'pager-pages';
        this.pages.setAttribute('aria-label', 'Transfer pages');
        this.sizeLabel = document.createElement('label');
        this.sizeLabel.className = 'pager-size';
        const select = document.createElement('select');
        for (const size of this.sizes) select.add(new Option(size, size, false, size === this.size));
        select.addEventListener('change', () => this.resize(Number(select.value)));
        this.sizeLabel.append('Rows per page', select);
        this.footer.append(this.summary, this.pages, this.sizeLabel);
        table.parentElement.after(this.footer);
        this.render();
    },

    // Shows the current page of the rows that no filter has taken out.
    render() {
        if (!this.table) return;
        const all = Array.from(this.table.tBodies[0].rows);
        const rows = all.filter(row => !('filtered' in row.dataset));
        const last = Math.max(0, Math.ceil(rows.length / this.size) - 1);
        this.page = Math.min(this.page, last);
        const first = this.page * this.size;
        const visible = new Set(rows.slice(first, first + this.size));
        all.forEach(row => { row.hidden = !visible.has(row); });
        this.footer.hidden = !all.length;
        this.summary.textContent = rows.length
            ? `Showing ${first + 1}–${first + visible.size} of ${rows.length}` : 'Nothing to show with this filter';
        this.sizeLabel.hidden = rows.length <= this.sizes[0];
        this.pages.hidden = last === 0;
        const near = [0, this.page - 1, this.page, this.page + 1, last].filter(page => page >= 0 && page <= last);
        const items = [this.button('‹', 'Previous page', this.page - 1, this.page === 0)];
        let before = -1;
        for (const page of [...new Set(near)]) {
            if (page > before + 1) {
                const gap = document.createElement('span');
                gap.className = 'pager-gap';
                gap.textContent = '…';
                items.push(gap);
            }
            const item = this.button(page + 1, `Page ${page + 1}`, page, false);
            if (page === this.page) { item.classList.add('active'); item.setAttribute('aria-current', 'page'); }
            items.push(item);
            before = page;
        }
        items.push(this.button('›', 'Next page', this.page + 1, this.page === last));
        this.pages.replaceChildren(...items);
        updateBulkBar();
    },

    button(text, title, page, disabled) {
        const button = document.createElement('button');
        button.type = 'button';
        button.className = 'pager-button';
        button.textContent = text;
        button.setAttribute('aria-label', title);
        button.disabled = disabled;
        button.addEventListener('click', () => {
            this.page = page;
            this.render();
            // The buttons were replaced: keep the keyboard where it was
            const same = this.pages.querySelector(`[aria-label="${title}"]`);
            (same?.disabled ? this.pages.querySelector('.active') : same)?.focus();
        });
        return button;
    },

    resize(size) {
        this.page = Math.floor(this.page * this.size / size);
        this.size = size;
        this.render();
        this.config.rows_per_page = size;
        fetch('/api/profile/display', {
            method: 'PUT', headers: {'Content-Type': 'application/json', 'X-FS-CSRF': getCsrfToken()},
            body: JSON.stringify(this.config)
        }).then(response => { if (!response.ok) throw new Error(`HTTP ${response.status}`); })
          .catch(error => console.warn('Page size was not saved', error));
    }
};

// Theme toggle: cycles light -> dark -> auto
const FS_THEMES = ['light', 'dark', 'auto'];
const FS_THEME_ICONS = { light: '🌙', dark: '☀️', auto: '🌓' };
const FS_THEME_TITLES = {
    light: 'Theme: light (click for dark)',
    dark: 'Theme: dark (click for auto)',
    auto: 'Theme: auto (click for light)'
};
function currentTheme() {
    for (const name of FS_THEMES) if (document.body.classList.contains('theme-' + name)) return name;
    return 'dark';
}
function applyTheme(name) {
    document.body.classList.remove('theme-dark', 'theme-light', 'theme-auto');
    document.body.classList.add('theme-' + name);
    localStorage.setItem('tf-theme', name);
}
function initThemeToggle() {
    const btn = document.getElementById('toggle-theme');
    if (!btn) return;
    const updateIcon = () => {
        const name = currentTheme();
        btn.textContent = FS_THEME_ICONS[name];
        btn.title = FS_THEME_TITLES[name];
        btn.setAttribute('aria-label', FS_THEME_TITLES[name]);
    };
    updateIcon();
    btn.addEventListener('click', async () => {
        const next = FS_THEMES[(FS_THEMES.indexOf(currentTheme()) + 1) % FS_THEMES.length];
        applyTheme(next);
        updateIcon();
        // Persist to server
        try {
            const settings = await (await fetch('/api/profile/display')).json();
            settings.theme = next;
            if (!settings.hidden_columns) settings.hidden_columns = [];
            await fetch('/api/profile/display', {
                method: 'PUT',
                headers: {'Content-Type': 'application/json', 'X-FS-CSRF': document.querySelector('meta[name="csrf-token"]')?.content || ''},
                body: JSON.stringify(settings)
            });
        } catch(e) { console.warn('Theme persist failed', e); }
    });
}
document.addEventListener('DOMContentLoaded', initThemeToggle);

// Apply saved theme immediately (before loadDisplayPreferences)
(function() {
    const saved = localStorage.getItem('tf-theme');
    if (saved && FS_THEMES.includes(saved)) document.body.classList.add('theme-' + saved);
    else document.body.classList.add('theme-dark');
})();

class TransferEventStream {
    constructor(endpointUrl = '/api/events') {
        this.endpoint = endpointUrl;
        this.eventSource = null;
        this.socket = null;
        this.subscribers = [];
        this.reconnectAttempts = 0;
        this.reconnectTimer = null;
        this.stopped = false;
    }

    notify(event) {
        const dot = document.querySelector('.sse-dot');
        if (dot) dot.title = 'Last event ' + new Date().toLocaleTimeString();
        this.subscribers.forEach(callback => callback(event));
    }

    connect() {
        if (this.stopped) return;
        if (this.socket) {
            const previous = this.socket;
            this.socket = null;
            previous.close();
        }
        const protocol = location.protocol === 'https:' ? 'wss:' : 'ws:';
        const wsPath = document.querySelector('meta[name="tf-ws-path"]')?.content || '/ws';
        const socket = new WebSocket(`${protocol}//${location.host}${wsPath}`);
        this.socket = socket;
        let opened = false;
        socket.onopen = () => {
            opened = true;
            if (this.eventSource) {
                this.eventSource.close();
                this.eventSource = null;
            }
            this.reconnectAttempts = 0;
            const dot = document.querySelector('.sse-dot');
            if (dot) { dot.className = 'sse-dot connected'; dot.title = 'Connected since ' + new Date().toLocaleTimeString(); }
        };
        socket.onmessage = message => {
            try {
                const data = JSON.parse(message.data);
                switch (data.type) {
                    case 'transfer_event':
                        this.notify(data.event);
                        break;
                    case 'stats_snapshot':
                    case 'monitor_stats':
                    case 'new_message':
                    case 'subscribed':
                        document.dispatchEvent(new CustomEvent('fetchstation:' + data.type, {detail: data}));
                        break;
                }
            } catch (error) {
                console.error('Invalid WebSocket event:', error);
            }
        };
        socket.onerror = () => {
            if (!opened) this.startFallback();
        };
        socket.onclose = () => {
            if (this.socket !== socket || this.stopped) return;
            if (!opened) this.startFallback();
            const dot = document.querySelector('.sse-dot');
            if (dot) { dot.className = 'sse-dot reconnecting'; dot.title = 'Reconnecting since ' + new Date().toLocaleTimeString(); }
            const delay = Math.min(1000 * 2 ** this.reconnectAttempts, 30000);
            this.reconnectAttempts++;
            clearTimeout(this.reconnectTimer);
            this.reconnectTimer = setTimeout(() => this.connect(), delay);
        };
    }

    startFallback() {
        if (this.stopped || this.eventSource) return;
        const source = new EventSource(this.endpoint);
        this.eventSource = source;
        source.onopen = () => {
            const dot = document.querySelector('.sse-dot');
            if (dot) { dot.className = 'sse-dot connected'; dot.title = 'SSE connected since ' + new Date().toLocaleTimeString(); }
        };
        source.addEventListener('transfer', event => {
            try { this.notify(JSON.parse(event.data)); }
            catch (error) { console.error('Invalid SSE event:', error); }
        });
        source.onerror = () => {
            source.close();
            if (this.eventSource === source) this.eventSource = null;
            const dot = document.querySelector('.sse-dot');
            if (dot) { dot.className = 'sse-dot disconnected'; dot.title = 'Disconnected'; }
        };
    }

    send(action) {
        if (this.socket && this.socket.readyState === WebSocket.OPEN)
            this.socket.send(JSON.stringify(action));
    }

    subscribe(callback) {
        this.subscribers.push(callback);
    }

    disconnectSource() {
        if (this.socket) {
            const socket = this.socket;
            this.socket = null;
            socket.close();
        }
        if (this.eventSource) {
            this.eventSource.close();
            this.eventSource = null;
        }
    }

    disconnect() {
        this.stopped = true;
        clearTimeout(this.reconnectTimer);
        this.disconnectSource();
    }
}

function getCsrfToken() {
    const meta = document.querySelector('meta[name="csrf-token"]');
    if (meta && meta.content) return meta.content;

    for (const cookie of document.cookie.split(';')) {
        const separator = cookie.indexOf('=');
        if (separator < 0) continue;
        const name = cookie.slice(0, separator).trim();
        const value = cookie.slice(separator + 1);
        if (name === 'csrf_token' || name === 'tf_csrf') {
            return decodeURIComponent(value);
        }
        if (name === 'fs_session' && value) {
            return 'csrf:' + value.slice(0, 16).split('').reverse().join('');
        }
    }
    return '';
}

const ACTION_DONE = { pause: 'Paused', resume: 'Started', cancel: 'Cancelled', 'force-stop': 'Stopped', dequeue: 'Taken out of the queue',
    restart: 'Started again', wipe: 'Started again from nothing' };
async function transferControl(transferId, action) {
    const button = document.activeElement?.matches('.transfer-actions .btn') ? document.activeElement : null;
    if (button?.classList.contains('is-loading')) return;
    button?.classList.add('is-loading');
    if (button) button.disabled = true;
    try {
        const response = await fetch(
            `/api/transfers/${encodeURIComponent(transferId)}/${encodeURIComponent(action)}`,
            { method: 'POST', headers: { 'X-FS-CSRF': getCsrfToken() } }
        );
        if (!response.ok) throw new Error(`HTTP ${response.status}`);
        const result = await response.json();
        if (result.status) updateTransferRow(transferId, result.status);
        showToast(ACTION_DONE[action] || 'Done', 'success');
        if (['restart', 'wipe'].includes(action) && document.getElementById('transfer-detail'))
            location.reload();
    } catch (error) {
        console.error(`Transfer ${action} failed:`, error);
        showToast(`That did not work: ${error.message}`, 'error');
    } finally {
        button?.classList.remove('is-loading');
        if (button) button.disabled = false;
    }
}

async function stopAllSeeding() {
    const ids = Array.from(document.querySelectorAll('#dashboard-transfers .transfer-row[data-status="seeding"]'), row => row.dataset.transferId);
    if (!ids.length || !confirm(`Stop seeding ${ids.length === 1 ? 'this torrent' : `all ${ids.length} torrents`}? The files stay.`)) return;
    await changeTransfers(ids, () => '/cancel');
}

async function stopSeeding(transferId) {
    try {
        const response = await fetch(`/api/transfers/${encodeURIComponent(transferId)}/cancel`,
            { method: 'POST', headers: { 'X-FS-CSRF': getCsrfToken() } });
        if (!response.ok) throw new Error(`HTTP ${response.status}`);
        showToast('Seeding stopped. The files stay, and the transfer is in the history.', 'success');
        setTimeout(() => window.location.reload(), 1000);
    } catch (error) {
        showToast(`Could not stop seeding: ${error.message}`, 'error');
    }
}

// The status in an event is a number and can be from just before the change.
const STATUS_AFTER_EVENT = {
    Created: 'queued', Queued: 'queued', Started: 'running', Resumed: 'running',
    Paused: 'paused', Completed: 'completed', Failed: 'failed'
};

const actionIcon = path => `<svg class="action-icon" viewBox="0 0 20 20" aria-hidden="true">${path}</svg>`;
const ACTION_ICONS = {
    pause: actionIcon('<path d="M7 4v12M13 4v12" stroke-width="3"/>'),
    play: actionIcon('<path d="M6 3.5v13l10.5-6.5z" fill="currentColor"/>'),
    folder: actionIcon('<path d="M2.5 15.5v-11h5l2 2.5h8v8.5z"/>'),
    more: actionIcon('<path d="M4 10h.01M10 10h.01M16 10h.01" stroke-width="3"/>'),
    info: actionIcon('<circle cx="10" cy="10" r="7.5"/><path d="M10 9.2v4.3M10 6.4v.1"/>'),
    stop: actionIcon('<rect x="4.5" y="4.5" width="11" height="11" rx="1.5"/>'),
    again: actionIcon('<path d="M16 10a6 6 0 1 1-1.8-4.3M16 3v3.5h-3.5"/>'),
    save: actionIcon('<path d="M10 3v9.5M6 9l4 4 4-4M4 16.5h12"/>'),
    trash: actionIcon('<path d="M3.5 5.5h13M8 5.5v-2h4v2M5.2 5.5l.8 11h8l.8-11M8.4 8.8v4.6M11.6 8.8v4.6"/>')
};

// What can be done with a transfer: the first is its button, the others are in the menu.
function transferActions(row) {
    const id = row.dataset.transferId;
    const control = (label, icon, action) => ({ label, icon, run: () => transferControl(id, action) });
    const folder = { label: 'Open folder', icon: 'folder', href: row.dataset.folder || '/dir' };
    const cancel = control('Cancel', 'stop', 'cancel');
    const own = {
        running: [control('Pause', 'pause', 'pause'), cancel, control('Force stop', 'stop', 'force-stop')],
        paused: [control('Resume', 'play', 'resume'), cancel],
        queued: [control('Start', 'play', 'resume'), control('Take out of the queue', 'stop', 'dequeue')],
        seeding: [folder, { label: 'Stop seeding', icon: 'stop', run: () => stopSeeding(id) }],
        completed: [folder, control('Restart', 'again', 'restart'), control('Wipe and retry', 'again', 'wipe')],
        failed: [control('Restart', 'again', 'restart'), control('Wipe and retry', 'again', 'wipe')]
    }[row.dataset.status] || [control('Restart', 'again', 'restart')];
    const [main, ...others] = own;
    if (!row.matches('.detail-head')) others.unshift({ label: 'Details', icon: 'info', href: `/transfers/${encodeURIComponent(id)}` });
    if (row.dataset.metadata) others.push({ label: 'Download .torrent file', icon: 'save', href: row.dataset.metadata });
    return { main, others: [...others,
        { label: 'Delete…', icon: 'trash', danger: true, run: () => deleteTransfer(id) }] };
}

function closeTransferMenus(except) {
    document.querySelectorAll('.action-menu:not([hidden])').forEach(menu => {
        if (menu === except) return;
        menu.hidden = true;
        menu.previousElementSibling.setAttribute('aria-expanded', 'false');
    });
}

function renderTransferActions(row) {
    const cell = row.querySelector('.transfer-actions');
    if (!cell) return;
    const hadFocus = cell.contains(document.activeElement);
    const { main, others } = transferActions(row);
    const build = (action, style) => {
        const item = document.createElement(action.href ? 'a' : 'button');
        if (action.href) item.href = action.href;
        else {
            item.type = 'button';
            item.addEventListener('click', () => {
                if (item.closest('.action-menu')) { cell.querySelector('.more-button').focus(); closeTransferMenus(); }
                action.run();
            });
        }
        item.className = style;
        item.innerHTML = ACTION_ICONS[action.icon];
        const label = document.createElement('span');
        label.textContent = action.label;
        item.append(label);
        return item;
    };
    const more = document.createElement('button');
    more.type = 'button';
    more.className = 'btn more-button';
    more.innerHTML = ACTION_ICONS.more;
    more.title = 'More';
    more.setAttribute('aria-label', `More actions for ${row.querySelector('.transfer-name').textContent.trim()}`);
    more.setAttribute('aria-expanded', 'false');
    const menu = document.createElement('div');
    menu.className = 'action-menu';
    menu.hidden = true;
    menu.append(...others.map(action => build(action, action.danger ? 'menu-item menu-danger' : 'menu-item')));
    more.addEventListener('click', () => {
        closeTransferMenus(menu);
        menu.hidden = !menu.hidden;
        more.setAttribute('aria-expanded', String(!menu.hidden));
        if (menu.hidden) return;
        // Upwards where there is no room below
        menu.classList.remove('opens-up');
        const box = menu.getBoundingClientRect();
        menu.classList.toggle('opens-up', box.bottom > window.innerHeight && more.getBoundingClientRect().top > box.height);
    });
    cell.replaceChildren(build(main, 'btn main-action'), more, menu);
    if (hadFocus) cell.querySelector('.main-action').focus();
}

document.addEventListener('click', event => { if (!event.target.closest('.transfer-actions')) closeTransferMenus(); });
document.addEventListener('keydown', event => {
    if (event.key !== 'Escape') return;
    const open = document.querySelector('.action-menu:not([hidden])');
    if (!open) return;
    closeTransferMenus();
    open.previousElementSibling.focus();
});

function formatAgo(minutes) {
    if (minutes < 1) return 'just now';
    const [count, unit] = minutes < 60 ? [minutes, 'minute'] : minutes < 1440 ? [minutes / 60, 'hour'] : [minutes / 1440, 'day'];
    return `${Math.floor(count)} ${unit}${Math.floor(count) === 1 ? '' : 's'} ago`;
}

function formatTimeLeft(seconds) {
    const minutes = Math.ceil(seconds / 60), hours = Math.floor(minutes / 60), days = Math.floor(hours / 24);
    if (minutes <= 1) return 'Under 1 min';
    if (!hours) return `${minutes} min`;
    if (!days) return `${hours} h ${minutes % 60} min`;
    return days > 30 ? 'Over 30 days' : `${days} d ${hours % 24} h`;
}

// The answer a row starts with, and a few words that explain it.
function leadText(status, stats) {
    const percent = `${(Math.max(0, Math.min(1, Number(stats?.progress || 0))) * 100).toFixed(1)}%`;
    if (status === 'paused') return ['Paused', `${percent} done`];
    if (status === 'seeding') return ['Ready', 'still seeding'];
    if (status === 'completed') return ['Ready', 'finished'];
    if (status === 'queued') {
        const slots = Number(document.getElementById('dashboard-transfers')?.dataset.slots);
        return ['Queued', slots ? `starts when another ends, ${slots} at once` : ''];
    }
    if (status !== 'running') return [status.charAt(0).toUpperCase() + status.slice(1), ''];
    if (!stats || stats.state === '') return ['Starting', ''];
    if (stats.state === 'checking files') return ['Checking', 'the files on disk'];
    if (['fetching metadata', 'fetching torrent file'].includes(stats.state)) return ['Starting', 'getting the file list'];
    if (Number(stats.progress) >= 1) return ['Finishing', ''];
    if (Number(stats.eta_seconds) > 0) return [formatTimeLeft(Number(stats.eta_seconds)), 'left'];
    return Number(stats.download_rate) > 0 ? ['Running', 'time left unknown'] : whyNothingComes(stats);
}

function whyNothingComes(stats) {
    // What the other engines are busy with
    const work = { unpacking: 'Unpacking', repairing: 'Repairing', checking: 'Checking', 'finding streams': 'Starting',
        'joining audio and video': 'Finishing' }[stats.state];
    if (work) return [work, { Starting: 'finding the video', Finishing: 'joining audio and video' }[work] || 'the files'];
    if (stats.state === 'waiting in queue') return ['Waiting', 'in the queue of another user'];
    if (stats.state === 'looking for sources') return ['Waiting', 'nobody found who has it yet'];
    if (stats.num_seeds == null || stats.state !== 'downloading' || stats.kind !== 'Torrent') return ['Waiting', 'no data coming in'];
    if (!Number(stats.num_peers)) return ['Waiting', 'nobody found who has it yet'];
    return ['Waiting', Number(stats.num_seeds) ? 'connected, but nobody is sending' : 'nobody connected has all of it'];
}

const transferStats = new Map();
function renderTransferLead(row) {
    const lead = row.querySelector('.lead');
    if (!lead) return;
    const stats = transferStats.get(row.dataset.transferId);
    const [text, note] = leadText(row.dataset.status, stats && { ...stats, kind: transferKind(row) });
    lead.textContent = text;
    row.querySelector('.lead-note').textContent = note;
}

function updateTransferTotals() {
    if (!document.getElementById('total-down')) return;
    let down = 0, up = 0;
    document.querySelectorAll('#dashboard-transfers .transfer-row').forEach(row => {
        const stats = transferStats.get(row.dataset.transferId);
        if (!stats || !['running', 'seeding'].includes(row.dataset.status)) return;
        if (row.dataset.status === 'running') down += Number(stats.download_rate) || 0;
        up += Number(stats.upload_rate) || 0;
    });
    document.getElementById('total-down').textContent = formatSpeed(down);
    document.getElementById('total-up').textContent = formatSpeed(up);
}

// In the list, or at the top of the page of one transfer
function transferRow(id) {
    return Array.from(document.querySelectorAll('.transfer-row')).find(row => row.dataset.transferId === String(id));
}

const transferKind = row => row.dataset.kind ?? row.querySelector('.meta-cell span')?.textContent;
// Engines count seeds as peers too.
const otherPeers = stats => Math.max(0, (Number(stats.num_peers) || 0) - (Number(stats.num_seeds) || 0));

function updateTransferRow(transferId, newStatus) {
    const row = transferRow(transferId);
    if (!row || !newStatus) return;

    const status = String(newStatus).toLowerCase();
    const changed = row.dataset.status !== status;
    row.dataset.status = status;
    const badge = row.querySelector('.status-badge');
    if (badge) {
        badge.textContent = status.charAt(0).toUpperCase() + status.slice(1);
        badge.className = `visually-hidden status-badge status-${status}`;
        if (!row.matches('.detail-head')) showWaitReason(transferId, badge, status);
    }
    if (!['running', 'seeding'].includes(status)) row.querySelector('.speed-cell')?.replaceChildren();
    // The last numbers are from just before the end, and no newer ones come.
    const last = transferStats.get(String(transferId));
    if (changed && status === 'completed' && last) updateDashboardStats(transferId, { ...last, state: 'completed' });
    renderTransferLead(row);
    if (changed) renderTransferActions(row);  // Else a menu that is open would close
    if (changed && row.matches('.detail-head')) detailStatusChanged();
    // The end is told before the start of seeding
    if (changed && status === 'completed' && transferKind(row) === 'Torrent') setTimeout(() => refreshDashboardStats(transferId), 1500);
    updateStatsBar();
    applyTransferFilter();
    updateTransferTotals();
}

// A transfer that waits for disk space says so below its status.
async function showWaitReason(transferId, badge, status) {
    const cell = badge.parentElement;
    cell.querySelector('.wait-reason')?.remove();
    if (status !== 'paused') return;
    try {
        const response = await fetch(`/api/transfers/${encodeURIComponent(transferId)}`);
        if (!response.ok) return;
        const transfer = await response.json();
        const isPaused = badge.textContent.trim().toLowerCase() === 'paused';
        if (!transfer.error_message || !isPaused || cell.querySelector('.wait-reason')) return;
        const reason = document.createElement('small');
        reason.className = 'wait-reason';
        reason.textContent = transfer.error_message;
        cell.append(reason);
    } catch (error) { console.warn('Reason unavailable', error); }
}

function updateStatsBar() {
    const bar = document.querySelector('.stats-bar');
    if (!bar) return;
    const rows = Array.from(document.querySelectorAll('#dashboard-transfers .transfer-row'), row => row.dataset.status);
    const count = status => rows.filter(value => value === status).length;
    const counts = { all: rows.length, running: count('running'), queued: count('queued'), paused: count('paused'),
        seeding: count('seeding'), completed: count('completed') + count('seeding'), failed: count('failed') };
    for (const value of bar.querySelectorAll('[data-stat]'))
        value.textContent = counts[value.dataset.stat] + Number(value.dataset.notListed || 0);
    for (const status of ['queued', 'paused'])
        bar.querySelector(`[data-filter="${status}"]`).hidden = !counts[status] && transferFilter() !== status;
    document.getElementById('stop-all-seeding').hidden = !counts.seeding;
}

async function loadTransferProfiles() {
    const select = document.getElementById('add-profile');
    if (!select) return;
    try {
        const response = await fetch('/api/profiles');
        if (!response.ok) return;
        const profiles = await response.json();
        for (const profile of profiles) select.add(new Option(profile.name, profile.id));
        select.hidden = profiles.length === 0;
        select.addEventListener('change', () => {
            const chosen = profiles.find(profile => profile.id === select.value);
            if (chosen?.destination) document.getElementById('add-destination').value = chosen.destination;
        });
    } catch (error) { console.warn('Transfer profiles unavailable', error); }
}
document.addEventListener('DOMContentLoaded', loadTransferProfiles);

// One source per line. Links that were pasted onto the same line are separated too;
// other spaces stay, as names in eD2k links and paths can contain them.
function splitSources(text) {
    const sources = text.split(/[\r\n]+|\s+(?=(?:magnet:\?|ed2k:\/\/|https?:\/\/|ftps?:\/\/|sftp:\/\/|scp:\/\/))/i)
        .map(source => source.trim()).filter(Boolean);
    return [...new Set(sources)];
}

function updateSourceBox() {
    const box = document.querySelector('#add-source');
    const button = document.querySelector('#add-button');
    if (!box) return;
    box.rows = Math.min(8, box.value.split('\n').length);
    const count = splitSources(box.value).length;
    if (button) button.textContent = count > 1 ? `Add ${count} Transfers` : 'Add Transfer';
}

// What happened to several links or files. Known torrents are no error.
function showAddedToast(added, known, failed) {
    const parts = [];
    if (added || !(known || failed)) parts.push(`${added} added`);
    if (known) parts.push(`${known} already there`);
    if (failed) parts.push(`${failed} failed`);
    showToast(parts.join(', '), failed ? 'error' : added ? 'success' : 'info');
}

async function addTransfer() {
    const box = document.querySelector('#add-source');
    const button = document.querySelector('#add-button');
    const destination = document.querySelector('#add-destination')?.value.trim() || '';
    const profile = document.querySelector('#add-profile')?.value || '';
    const sources = splitSources(box?.value || '');
    if (!sources.length) {
        showToast('Enter a transfer source.', 'error');
        return;
    }
    if (button?.disabled) return;
    if (button) button.disabled = true;

    const failed = [], known = [];
    for (const source of sources) {
        try {
            const response = await fetch('/api/transfers', {
                method: 'POST',
                headers: {
                    'Content-Type': 'application/json',
                    'X-FS-CSRF': getCsrfToken()
                },
                body: JSON.stringify({ source, destination, profile_id: profile })
            });
            if (!response.ok) {
                const failure = await response.json().catch(() => ({}));
                if (failure.duplicate) { known.push({ source, message: failure.error }); continue; }
                throw new Error(failure.error || `HTTP ${response.status}`);
            }
        } catch (error) {
            failed.push({ source, message: error.message });
        }
    }

    const added = sources.length - failed.length - known.length;
    const message = [...known, ...failed].map(item => `${item.source.slice(0, 60)}: ${item.message}`).join(' | ');
    if (sources.length > 1) showAddedToast(added, known.length, failed.length);
    else if (added) showToast('Transfer added successfully.', 'success');
    else if (known.length) showToast(`This torrent is ${known[0].message}.`, 'info');
    else showToast(`Failed to add transfer: ${failed[0].message}`, 'error');
    if (added) {
        sessionStorage.removeItem(filterKey);  // So that the new ones show
        // What failed stays in the box, so it can be corrected.
        if (message) sessionStorage.setItem('tf-add-results', JSON.stringify({
            sources: failed.map(item => item.source).join('\n'), message }));
        setTimeout(() => window.location.reload(), 1000);
    } else {
        if (button) button.disabled = false;
        const result = document.querySelector('#upload-filename');
        if (result && sources.length > 1) result.textContent = message;
        if (known.length) {
            box.value = failed.map(item => item.source).join('\n');
            updateSourceBox();
        }
    }
}

let uploading = false;
async function uploadTorrent(dropped) {
    const fileInput = document.querySelector('#torrent-file-input');
    const resultSpan = document.querySelector('#upload-filename');
    const files = Array.from(dropped || fileInput?.files || []);
    if (!files.length) return;
    if (uploading) { showToast('Wait until the other files are added.', 'info'); return; }
    uploading = true;

    const destination = document.querySelector('#add-destination')?.value.trim() || '';
    const profile = document.querySelector('#add-profile')?.value || '';
    const results = [];
    let succeeded = 0, known = 0;
    for (const file of files) {
        if (dropped && !/\.(torrent|nzb)$/i.test(file.name)) {
            results.push(`${file.name}: not a .torrent or .nzb file`);
            if (resultSpan) resultSpan.textContent = results.join(' | ');
            continue;
        }
        const formData = new FormData();
        formData.append('torrent_file', file);
        formData.append('destination', destination);
        if (profile) formData.append('profile_id', profile);
        results.push(`${file.name}: uploading...`);
        if (resultSpan) resultSpan.textContent = results.join(' | ');
        try {
            const response = await fetch('/api/transfers/upload', {
                method: 'POST',
                headers: { 'X-FS-CSRF': getCsrfToken() },
                body: formData
            });
            if (!response.ok) {
                const error = await response.json().catch(() => ({}));
                if (error.duplicate) known++;
                throw new Error(error.error || `HTTP ${response.status}`);
            }
            succeeded++;
            results[results.length - 1] = `${file.name}: added`;
        } catch (error) {
            results[results.length - 1] = `${file.name}: ${error.message}`;
        }
        if (resultSpan) resultSpan.textContent = results.join(' | ');
    }
    showAddedToast(succeeded, known, files.length - succeeded - known);
    fileInput.value = '';
    if (!succeeded) { uploading = false; return; }
    sessionStorage.removeItem(filterKey);
    // The list only shows new transfers after a reload. What went wrong stays readable.
    if (succeeded < files.length) sessionStorage.setItem('tf-add-results', JSON.stringify({ sources: '', message: results.join(' | ') }));
    setTimeout(() => window.location.reload(), 1000);
}

document.addEventListener('DOMContentLoaded', () => {
    const box = document.querySelector('#add-source');
    if (!box) return;
    const saved = sessionStorage.getItem('tf-add-results');
    if (saved) {
        sessionStorage.removeItem('tf-add-results');
        try {
            const results = JSON.parse(saved);
            box.value = results.sources;
            document.querySelector('#upload-filename').textContent = results.message;
        } catch (error) { console.warn('Earlier results are unreadable', error); }
    }
    box.addEventListener('input', updateSourceBox);
    box.addEventListener('keydown', event => {
        if (event.key === 'Enter' && (event.ctrlKey || event.metaKey)) { event.preventDefault(); addTransfer(); }
    });
    updateSourceBox();
});

// Files and links can be dropped anywhere on the page. Files are added at once, links go into the box.
document.addEventListener('DOMContentLoaded', () => {
    const overlay = document.getElementById('drop-overlay'), box = document.getElementById('add-source');
    if (!overlay || !box) return;
    let own = false;  // A row or link of this page is being dragged
    let leaving = null;
    const wanted = event => {
        const has = type => event.dataTransfer?.types.includes(type);
        if (own || document.querySelector('dialog[open]')) return false;
        return has('Files') || ((has('text/uri-list') || has('text/plain')) && !event.target.closest?.('input'));
    };
    const hide = () => { clearTimeout(leaving); overlay.hidden = true; };
    document.addEventListener('dragstart', event => { own = !event.defaultPrevented; });
    document.addEventListener('dragend', () => { own = false; });
    document.addEventListener('dragover', event => {
        if (!wanted(event)) return;
        event.preventDefault();
        event.dataTransfer.dropEffect = 'copy';
        overlay.hidden = false;
        // This event repeats while something is over the page, so its end means that it left
        clearTimeout(leaving);
        leaving = setTimeout(hide, 500);
    });
    document.addEventListener('drop', event => {
        if (!wanted(event)) { own = false; return; }
        event.preventDefault();
        hide();
        if (event.dataTransfer.files.length) { uploadTorrent(event.dataTransfer.files); return; }
        const links = (event.dataTransfer.getData('text/uri-list') || event.dataTransfer.getData('text/plain'))
            .split(/\r?\n/).filter(line => line.trim() && !line.startsWith('#')).join('\n');
        if (!links) return;
        box.value = [box.value.trimEnd(), links].filter(Boolean).join('\n');
        updateSourceBox();
        box.focus();
    });
});

function showToast(message, type = 'info') {
    const kind = ['success', 'error', 'info', 'warning'].includes(type) ? type : 'info';
    let stack = document.getElementById('toast-stack');
    if (!stack) {
        stack = document.createElement('div');
        stack.id = 'toast-stack';
        stack.className = 'toast-stack';
        stack.setAttribute('aria-live', 'polite');
        document.body.append(stack);
    }
    const toast = document.createElement('div');
    toast.className = `toast toast-${kind}`;
    toast.setAttribute('role', kind === 'error' ? 'alert' : 'status');
    toast.textContent = message;
    const dismiss = () => {
        if (toast.classList.contains('dismissing')) return;
        clearTimeout(timer);
        toast.classList.add('dismissing');
        setTimeout(() => toast.remove(), 200);
    };
    toast.addEventListener('click', dismiss);
    stack.append(toast);
    const timer = setTimeout(dismiss, 4000);
}

async function logout() {
    try {
        const response = await fetch('/api/auth/logout', {
            method: 'POST',
            headers: { 'X-FS-CSRF': getCsrfToken() }
        });
        if (!response.ok) throw new Error(`HTTP ${response.status}`);
        window.location.assign('/login');
    } catch (error) {
        console.error('Logout failed:', error);
    }
}

function formatBytes(bytes) {
    if (bytes == null || !Number.isFinite(Number(bytes)) || Number(bytes) < 0) return 'Unknown';
    let value = Number(bytes), unit = 0;
    const units = ['B', 'KB', 'MB', 'GB', 'TB'];
    while (value >= 1024 && unit < units.length - 1) { value /= 1024; unit++; }
    return `${value.toFixed(unit ? 1 : 0)} ${units[unit]}`;
}
function formatSpeed(bytesPerSec) { return `${formatBytes(bytesPerSec)}/s`; }
// --- The page of one transfer ------------------------------------------------
let detailRefreshTimer = null;
const detailPage = () => document.getElementById('transfer-detail');
const detailRoute = part => `/api/transfers/${encodeURIComponent(detailPage().dataset.transferId)}${part ? '/' + part : ''}`;
const detailHead = () => document.querySelector('.detail-head');
const showsTab = name => document.getElementById(name)?.classList.contains('active');
// Addresses from before 2.15.0
const OLD_TABS = { details: 'overview', stats: 'overview', charts: 'overview', control: 'overview',
    hosts: 'peers', scrape: 'peers', checksums: 'files' };

async function detailRequest(part, options) {
    const response = await fetch(detailRoute(part), options);
    const result = await response.json().catch(() => ({}));
    if (!response.ok) throw new Error(result.error || `HTTP ${response.status}`);
    return result;
}

function switchTab(tabName) {
    const root = detailPage();
    tabName = OLD_TABS[tabName] || tabName;
    if (!root || !root.querySelector(`.tab-link[data-tab="${tabName}"]`)) return;
    root.querySelectorAll('.tab-link').forEach(link => {
        const active = link.dataset.tab === tabName;
        link.classList.toggle('active', active);
        if (active) link.setAttribute('aria-current', 'true');
        else link.removeAttribute('aria-current');
    });
    root.querySelectorAll('.tab-section').forEach(section => section.classList.toggle('active', section.id === tabName));
    clearInterval(detailRefreshTimer);
    detailRefreshTimer = null;
    // What changes by itself while it is shown
    if (['files', 'peers'].includes(tabName)) detailRefreshTimer = setInterval(() => {
        if (!document.hidden && ['running', 'seeding'].includes(detailHead().dataset.status)) loadTabData(tabName);
    }, 5000);
    if (tabName === 'overview') drawTrends();
    else loadTabData(tabName);
}

async function loadTabData(tabName) {
    try {
        if (tabName === 'files') {
            updateFilesPanel((await detailRequest('files')).files || []);
            loadChecksums();
        }
        if (tabName === 'peers') {
            const [peers, scrape] = await Promise.all([detailRequest('hosts'), detailRequest('scrape')]);
            updatePeersPanel(peers, scrape);
            drawTrends();
        }
        if (tabName === 'log') updateLogPanel((await detailRequest('log')).lines || []);
        if (tabName === 'settings') showSettings(await detailRequest('settings'));
    } catch (error) {
        const place = { files: 'file-list', peers: 'peer-list', log: 'log' }[tabName];
        if (place) document.getElementById(place).replaceChildren(emptyNote(`Could not load this: ${error.message}`));
        else showToast(`Could not load the settings: ${error.message}`, 'error');
    }
}
const emptyNote = (...content) => makeElement('p', { className: 'detail-empty' }, ...content);

// The status changed while the page is open.
async function detailStatusChanged() {
    const problem = document.getElementById('detail-problem');
    if (!problem) return;
    try {
        const transfer = await detailRequest('');
        problem.querySelector('span').textContent = transfer.error_message || '';
        problem.hidden = !transfer.error_message;
    } catch (error) { console.warn('Reason unavailable', error); }
    for (const name of ['files', 'peers', 'log']) if (showsTab(name)) loadTabData(name);
}

// --- Speed and peers over time
const trendSamples = [];
function addTrendSample(stats) {
    const time = Date.now() / 1000, last = trendSamples.at(-1);
    if (last?.live && time - last.timestamp < 2) return;
    trendSamples.push({ timestamp: time, live: true, download_rate: Number(stats.download_rate) || 0,
        upload_rate: Number(stats.upload_rate) || 0, seeds: Number(stats.num_seeds) || 0, peers: otherPeers(stats) });
    if (trendSamples.length > 5000) trendSamples.splice(0, 1000);
    drawTrends();
}

function drawTrends() {
    if (!detailPage()) return;
    const torrent = detailPage().dataset.torrent !== undefined;
    if (showsTab('overview')) drawTrend(document.getElementById('speed-trend'), 'Speed',
        [['download_rate', torrent ? 'Download' : 'Speed', 'down'], ...(torrent ? [['upload_rate', 'Upload', 'up']] : [])], formatSpeed, 1024);
    if (showsTab('peers')) drawTrend(document.getElementById('peer-trend'), 'Connections',
        [['seeds', 'Seeds', 'down'], ['peers', 'Peers', 'up']], String, 1);
}

function trendStep(max, unitSize) {
    const unit = unitSize === 1 ? 10 ** Math.max(0, Math.floor(Math.log10(max)))
        : unitSize ** Math.max(0, Math.floor(Math.log(max) / Math.log(unitSize)));
    for (const step of [0.1, 0.2, 0.5, 1, 2, 5, 10, 20, 50, 100, 200, 500])
        if (step * unit * 4 >= max) return Math.max(1, step * unit);
    return unit * unitSize;
}

function drawTrend(holder, title, series, format, unitSize) {
    if (!holder || holder.matches(':hover, :focus-within') && holder.querySelector('.trend-tip:not([hidden])')) return;
    // Several values for one pixel would only be noise.
    const every = Math.ceil(trendSamples.length / 300);
    const samples = trendSamples.filter((_, index) => (trendSamples.length - 1 - index) % every === 0);
    const make = makeElement, header = make('header', {}, make('h2', { textContent: title }));
    if (series.length > 1) header.append(make('ul', {}, ...series.map(([, name, color]) =>
        make('li', {}, make('i', { className: color }), name))));
    if (samples.length < 2) {
        const live = ['running', 'seeding'].includes(detailHead().dataset.status);
        holder.replaceChildren(header, emptyNote(live ? 'The chart starts in a few seconds.' : 'Nothing was recorded for this transfer yet.'));
        return;
    }
    const width = 600, height = 100;
    const start = samples[0].timestamp, span = Math.max(1, samples.at(-1).timestamp - start);
    const max = Math.max(unitSize, ...samples.flatMap(sample => series.map(([field]) => Number(sample[field]) || 0)));
    const step = trendStep(max, unitSize), top = Math.ceil(max / step) * step;
    const x = sample => (sample.timestamp - start) / span, y = value => 1 - (Number(value) || 0) / top;

    const plot = make('div', { className: 'trend-plot', tabIndex: 0 });
    plot.setAttribute('role', 'group');
    plot.setAttribute('aria-label', `${title} over time. Use the left and right arrow keys to read the values.`);
    for (let value = 0; value <= top; value += step) {
        const line = make('div', { className: 'trend-line' }, make('span', { textContent: value ? format(value).replace('.0 ', ' ') : '0' }));
        line.style.bottom = `${100 * value / top}%`;
        plot.append(line);
    }
    const drawing = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
    drawing.setAttribute('viewBox', `0 0 ${width} ${height}`);
    drawing.setAttribute('preserveAspectRatio', 'none');
    drawing.setAttribute('aria-hidden', 'true');
    for (const [field, , color] of series) {
        const path = document.createElementNS('http://www.w3.org/2000/svg', 'polyline');
        path.setAttribute('class', color);
        path.setAttribute('points', samples.map(sample => `${(x(sample) * width).toFixed(1)},${(y(sample[field]) * height).toFixed(1)}`).join(' '));
        drawing.append(path);
    }
    const when = (sample, seconds) => new Date(sample.timestamp * 1000).toLocaleString([], span > 86400
        ? { month: 'short', day: 'numeric', hour: '2-digit', minute: '2-digit' }
        : { hour: '2-digit', minute: '2-digit', ...(seconds || span < 600 ? { second: '2-digit' } : {}) });
    const marker = make('div', { className: 'trend-marker', hidden: true }), tip = make('div', { className: 'trend-tip', hidden: true });
    tip.setAttribute('role', 'status');
    plot.append(drawing, marker, tip);
    let shown = -1;
    const show = index => {
        shown = index;
        marker.hidden = tip.hidden = index < 0;
        if (index < 0) return;
        const sample = samples[index], left = x(sample) * plot.clientWidth;
        marker.style.left = `${left}px`;
        marker.replaceChildren(...series.map(([field, , color]) => {
            const dot = make('i', { className: color });
            dot.style.top = `${100 * y(sample[field])}%`;
            return dot;
        }));
        tip.replaceChildren(make('p', { textContent: when(sample, true) }), ...series.map(([field, name, color]) =>
            make('div', {}, make('i', { className: color }), make('strong', { textContent: format(Number(sample[field]) || 0) }), name)));
        tip.style.left = `${left + 12 + tip.offsetWidth <= plot.clientWidth ? left + 12 : Math.max(0, left - tip.offsetWidth - 12)}px`;
    };
    const nearest = event => {
        const box = plot.getBoundingClientRect(), at = (event.clientX - box.left) / box.width;
        return samples.reduce((best, sample, index) => Math.abs(x(sample) - at) < Math.abs(x(samples[best]) - at) ? index : best, 0);
    };
    for (const type of ['pointermove', 'pointerdown']) plot.addEventListener(type, event => show(nearest(event)));
    plot.addEventListener('pointerleave', () => show(-1));
    plot.addEventListener('blur', () => show(-1));
    plot.addEventListener('keydown', event => {
        const last = samples.length - 1;
        const target = { ArrowLeft: shown < 0 ? last : shown - 1, ArrowRight: shown < 0 ? last : shown + 1, Home: 0, End: last }[event.key];
        if (event.key === 'Escape') show(-1);
        if (target === undefined) return;
        event.preventDefault();
        show(Math.max(0, Math.min(last, target)));
    });
    const focused = holder.contains(document.activeElement);
    holder.replaceChildren(header, plot, make('p', { className: 'trend-times' },
        make('span', { textContent: when(samples[0]) }), make('span', { textContent: when(samples.at(-1)) })));
    if (focused) plot.focus({ preventScroll: true });
}

function updatePeersPanel(peers, scrape) {
    peers = peers.filter(peer => peer.client || Number(peer.progress) > 0);  // The others have not answered yet
    const make = makeElement, tracker = document.getElementById('tracker'), list = document.getElementById('peer-list');
    const complete = Number(scrape.complete) || 0, incomplete = Number(scrape.incomplete) || 0;
    let host = '';  // Not the whole address, which can hold a personal key
    try { host = new URL(scrape.tracker_url).hostname; } catch (_) { /* Torrents need none */ }
    tracker.hidden = !host && !complete && !incomplete;
    tracker.textContent = `${complete} ${complete === 1 ? 'seed' : 'seeds'} and ${incomplete} ${incomplete === 1 ? 'peer' : 'peers'} known`
        + (host ? `, tracker ${host}` : '');
    if (!peers.length) {
        const live = ['running', 'seeding'].includes(detailHead().dataset.status);
        list.replaceChildren(emptyNote(live ? 'Not connected to anybody at the moment.' : 'Connections show here while the torrent is running or seeding.'));
        return;
    }
    const table = make('table', { className: 'list-table' });
    table.createTHead().insertRow().append(make('th', { textContent: 'Address' }), make('th', { className: 'number', textContent: 'Has' }),
        make('th', { className: 'number', textContent: 'Download' }), make('th', { className: 'number', textContent: 'Upload' }));
    const body = table.createTBody();
    const rate = value => Number(value) > 0 ? formatSpeed(value) : '–';
    peers.sort((a, b) => (b.download_rate + b.upload_rate) - (a.download_rate + a.upload_rate));
    for (const peer of peers) {
        const has = `${(Number(peer.progress || 0) * 100).toFixed(0)}%`;
        body.insertRow().append(
            make('td', {}, make('div', { className: 'item-name' }, make('span', {}, peer.ip,
                make('small', { textContent: peer.client }),
                make('small', { className: 'narrow', textContent: `Has ${has}, ↓ ${rate(peer.download_rate)}, ↑ ${rate(peer.upload_rate)}` })))),
            ...[has, rate(peer.download_rate), rate(peer.upload_rate)].map(textContent => make('td', { className: 'number', textContent })));
    }
    list.replaceChildren(make('div', { className: 'file-panel' }, table));
}

// The "more actions" menu of a file opens under its button, or above it where
// there is no room.
document.addEventListener('click', event => {
    const button = event.target.closest('.item-buttons [data-menu]');
    if (!button) return;
    const menu = button.nextElementSibling, box = button.getBoundingClientRect();
    menu.showPopover();
    menu.style.left = Math.max(8, box.right - menu.offsetWidth) + 'px';
    menu.style.top = (box.bottom + menu.offsetHeight + 8 < innerHeight ? box.bottom + 4 : Math.max(8, box.top - menu.offsetHeight - 4)) + 'px';
    menu.querySelector('a, button').focus({ focusVisible: event.detail === 0 });
});
const closeFileMenu = () => document.querySelector('.file-menu:popover-open')?.hidePopover();
addEventListener('scroll', closeFileMenu, { passive: true });
addEventListener('resize', closeFileMenu);

// As kind_of() in directory_browser_controller.hpp
const FILE_KINDS = {
    video: /\.(mp4|mkv|avi|mov|wmv|webm)$/i, audio: /\.(mp3|flac|aac|ogg|wav|m4a)$/i,
    image: /\.(jpe?g|png|gif|webp|svg)$/i, archive: /\.(zip|tgz|gz|rar|7z|xz|iso)$/i, text: /\.(txt|nfo|sfv|srt|md|pdf)$/i
};
const fileKind = name => Object.keys(FILE_KINDS).find(kind => FILE_KINDS[kind].test(name)) || 'file';

function makeElement(tag, props = {}, ...children) {
    const element = Object.assign(document.createElement(tag), props);
    element.append(...children);
    return element;
}
function fileIcon(name) {  // From file_icons.html
    const holder = document.createElement('template');
    holder.innerHTML = `<svg class="icon icon-${name}" aria-hidden="true"><use href="#icon-${name}"/></svg>`;
    return holder.content;
}

// Names without the folder that all files of a transfer are in
function shortNames(files) {
    const folder = String(files[0]?.name || '').split('/')[0] + '/';
    return files.every(file => String(file.name).startsWith(folder)) ? file => file.name.slice(folder.length) : file => file.name;
}

function updateFilesPanel(files) {
    const make = makeElement, icon = fileIcon;
    const panel = document.getElementById('file-list');
    const { transferId, torrent } = detailPage().dataset;
    if (!files.length) {
        const { status, folder } = detailHead().dataset;
        const open = make('a', { href: folder, textContent: 'Open the folder' });
        panel.replaceChildren(['completed', 'seeding'].includes(status) ? emptyNote('The files are on the Files page. ', open)
            : emptyNote(torrent !== undefined && status !== 'failed' ? 'The file list shows as soon as another peer has sent it.' : 'There is no list of files for this download.'));
        return;
    }
    const shown = shortNames(files), percentOf = file => `${(Number(file.progress || 0) * 100).toFixed(1)}%`;
    // Only the numbers change while it runs, and a menu or a choice may be open.
    const known = panel.querySelectorAll('tbody tr');
    if (known.length && known.length === files.length && files.every((file, index) => known[index].dataset.name === file.name)) {
        files.forEach((file, index) => {
            known[index].querySelector('.file-progress').textContent = percentOf(file);
            known[index].querySelector('.narrow').textContent = `${formatBytes(file.size)}, ${percentOf(file)}`;
        });
        return;
    }
    const withPriority = torrent !== undefined;  // Other downloads have no choice of files
    async function post(route, payload) {
        const response = await fetch(route, {
            method: 'POST',
            headers: { 'Content-Type': 'application/json', 'X-FS-CSRF': getCsrfToken() },
            body: JSON.stringify(payload)
        });
        const result = await response.json().catch(() => ({}));
        if (!response.ok) throw new Error(result.error || 'the server refused');
        return result;
    }

    const table = make('table', { className: 'list-table' });
    const head = table.createTHead().insertRow();
    head.append(make('th', { textContent: 'Name' }), make('th', { className: 'number', textContent: 'Size' }),
        make('th', { className: 'number', textContent: 'Progress' }));
    if (withPriority) head.append(make('th', { className: 'priority', textContent: 'Priority' }));
    head.append(make('th', {}, make('span', { className: 'visually-hidden', textContent: 'Actions' })));
    const body = table.createTBody();

    files.forEach((file, index) => {
        const name = String(file.name || ''), row = body.insertRow();
        const size = formatBytes(file.size), progress = percentOf(file);
        row.dataset.name = name;
        row.append(
            make('td', {}, make('div', { className: 'item-name' }, icon(fileKind(name)),
                make('span', { title: name }, shown(file), make('small', { className: 'narrow', textContent: `${size}, ${progress}` })))),
            make('td', { className: 'number', textContent: size }), make('td', { className: 'number file-progress', textContent: progress }));

        if (withPriority) {
            const select = make('select');
            select.setAttribute('aria-label', `Priority for ${name}`);
            const choices = [[0, 'Skip'], [4, 'Normal'], [7, 'High']];
            for (const [value, label] of choices) select.add(new Option(label, value));
            select.value = String(file.priority);
            select.addEventListener('change', async () => {
                select.disabled = true;
                try {
                    await post(`/api/transfers/${encodeURIComponent(transferId)}/files/priority`,
                        { file_index: Number(file.file_index ?? index), priority: Number(select.value) });
                    file.priority = Number(select.value);
                } catch (error) {
                    select.value = String(file.priority);
                    showToast(`Could not change the priority: ${error.message}`, 'error');
                } finally { select.disabled = false; }
            });
            row.append(make('td', { className: 'priority' }, select));
        }

        const url = action => `/api/files/${action}?transfer=${encodeURIComponent(transferId)}&path=${encodeURIComponent(name)}`;
        const tool = action => `/tools/${action}?transfer=${encodeURIComponent(transferId)}&file=${encodeURIComponent(name)}`;
        const menu = make('div', { className: 'file-menu', popover: 'auto' });
        const link = (textContent, href, title = '') => menu.append(make('a', { textContent, href, title }));
        const action = (textContent, work, danger = '') => {
            const button = make('button', { type: 'button', className: 'menu-item' + danger, textContent });
            button.addEventListener('click', () => { closeFileMenu(); work(); });
            menu.append(button);
        };
        if (/\.(mp4|mkv|avi|mov|wmv|mp3|flac|aac)$/i.test(name)) link('Open in VLC', url('stream'), 'Copy this link into VLC, Open Network Stream');
        if (/\.nfo$/i.test(name)) link('View NFO', tool('nfo'));
        if (name.endsWith('.sfv')) action('Check files', async () => {
            try {
                const results = await post('/api/files/sfv-check', { sfv_path: name, transfer: transferId });
                const bad = results.filter(item => item.status !== 'ok');
                if (!results.length) showToast('The list names no files.', 'info');
                else if (!bad.length) showToast('All files are complete and correct.', 'success');
                else showToast(`${bad.length} of ${results.length} files have a problem: ${bad.slice(0, 5).map(item => item.file).join(', ')}`, 'error');
            } catch (error) { showToast(`The check did not work: ${error.message}`, 'error'); }
        });
        if (/\.(zip|tar\.gz|tgz)$/i.test(name)) link('Extract…', tool('uncomp'));
        link('Rename…', tool('rename'));
        link('Move…', tool('move'));
        action('Delete…', async () => {
            if (!confirm(`Delete “${name}”? This cannot be undone.`)) return;
            try {
                await post('/api/files/delete', { path: name, transfer: transferId });
                row.remove();
                loadChecksums();
                showToast(`Deleted “${name}”`, 'success');
            } catch (error) { showToast(`Could not delete it: ${error.message}`, 'error'); }
        }, ' danger');

        const download = make('a', { className: 'icon-button', href: url('download'), title: 'Download' }, icon('download'));
        download.setAttribute('aria-label', `Download ${name}`);
        const more = make('button', { type: 'button', className: 'icon-button', title: 'More actions' }, icon('more'));
        more.dataset.menu = '';
        more.setAttribute('aria-label', `More actions for ${name}`);
        more.setAttribute('aria-haspopup', 'true');
        row.append(make('td', { className: 'item-buttons' }, download, more, menu));
    });
    panel.replaceChildren(make('div', { className: 'file-panel' }, table));
}
// --- Checksums: large files take minutes, so the server works in the background
let checksumTimer = null;
function checksumsPossible() { return ['completed', 'seeding'].includes(detailHead().dataset.status); }
async function loadChecksums(start = false) {
    const section = document.getElementById('checksums');
    section.hidden = !checksumsPossible();
    if (section.hidden) return;
    clearTimeout(checksumTimer);
    try {
        const { files } = await detailRequest('checksums', start ? { method: 'POST', headers: { 'X-FS-CSRF': getCsrfToken() } } : undefined);
        updateChecksumsPanel(files);
        if (files.some(file => ['waiting', 'working'].includes(file.state)))
            checksumTimer = setTimeout(() => { if (showsTab('files')) loadChecksums(); }, 1500);
    } catch (error) {
        document.getElementById('checksum-list').replaceChildren(emptyNote(`Could not load the checksums: ${error.message}`));
    }
}

function updateChecksumsPanel(files) {
    const make = makeElement, list = document.getElementById('checksum-list'), start = document.getElementById('start-checksums');
    const busy = files.some(file => ['waiting', 'working'].includes(file.state));
    const open = files.filter(file => ['none', 'failed'].includes(file.state));
    start.hidden = !busy && !open.length;
    start.disabled = busy;
    start.textContent = busy ? 'Calculating…' : open.some(file => file.state === 'failed') ? 'Try again' : 'Calculate checksums';
    if (!files.length) { list.replaceChildren(emptyNote('The files of this transfer are not there any more.')); return; }
    if (files.every(file => file.state === 'none')) { list.replaceChildren(); return; }
    const note = file => ({
        none: 'Not calculated yet', waiting: 'Waiting for its turn', missing: 'Not on the server: skipped, moved or deleted',
        failed: 'Could not be read', working: `Reading the file, ${file.size ? Math.floor(100 * file.read / file.size) : 0}%`
    }[file.state]);
    const table = make('table', { className: 'list-table' }), body = table.createTBody(), shown = shortNames(files);
    for (const file of files) {
        const sums = make('dl', { className: 'checksum' });
        for (const [key, label] of file.state === 'done' ? [['md5', 'MD5'], ['sha1', 'SHA1'], ['sha256', 'SHA256']] : []) {
            const copy = make('button', { type: 'button', className: 'icon-button', title: 'Copy' }, fileIcon('copy'));
            copy.setAttribute('aria-label', `Copy ${label} of ${file.name}`);
            copy.dataset.copy = file[key];
            sums.append(make('dt', { textContent: label }), make('dd', {}, make('code', { textContent: file[key] })), copy);
        }
        body.insertRow().append(make('td', {}, make('div', { className: 'item-name' }, fileIcon(fileKind(file.name)),
            make('span', { title: file.name }, shown(file), make('small', { textContent: note(file) || formatBytes(file.size) }))), sums));
    }
    list.replaceChildren(make('div', { className: 'file-panel' }, table));
}

document.addEventListener('click', async event => {
    const button = event.target.closest('[data-copy]');
    if (!button) return;
    try { await navigator.clipboard.writeText(button.dataset.copy); showToast('Copied', 'success'); }
    catch (_) { showToast('Could not copy it. Select the text instead.', 'error'); }
});

const LOG_WORDS = { 'transfer.started': 'Started', 'transfer.completed': 'Download complete' };
function updateLogPanel(lines) {
    const make = makeElement, panel = document.getElementById('log');
    if (!lines.length) { panel.replaceChildren(emptyNote('Nothing has happened yet.')); return; }
    const list = make('ol', { className: 'detail-log' });
    for (const line of lines.toReversed()) {  // The newest first
        const [, time, text] = /^(\S+Z) (.*)$/.exec(line) || [null, '', line];
        const date = new Date(time);
        list.append(make('li', {}, make('time', { dateTime: time, textContent: Number.isNaN(date.getTime()) ? '' : date.toLocaleString() }),
            make('span', { textContent: LOG_WORDS[text] || text })));
    }
    panel.replaceChildren(list);
}

// Settings that this kind of transfer does not have keep their values.
let savedSettings = null;
const SETTING_FIELDS = ['max_download_rate', 'max_upload_rate', 'max_connections', 'seed_ratio_limit', 'completion_activity'];
const settingInput = name => document.getElementById(name.replaceAll('_', '-'));
function showSettings(settings) {
    savedSettings = settings;
    for (const name of SETTING_FIELDS) {
        const input = settingInput(name);
        if (input) input.value = name.endsWith('_rate') ? +(settings[name] / 1024).toFixed(3) : settings[name];
    }
    document.querySelector('#transfer-settings [type=submit]').disabled = false;
}
async function saveSettings() {
    const settings = { ...savedSettings }, button = document.querySelector('#transfer-settings [type=submit]');
    for (const name of SETTING_FIELDS) {
        const input = settingInput(name);
        if (input) settings[name] = name === 'completion_activity' ? input.value
            : name.endsWith('_rate') ? Math.round(Number(input.value) * 1024) : Number(input.value);
    }
    button.disabled = true;
    try {
        savedSettings = await detailRequest('settings', {
            method: 'POST', headers: { 'Content-Type': 'application/json', 'X-FS-CSRF': getCsrfToken() }, body: JSON.stringify(settings)
        });
        showToast('Settings saved', 'success');
    } catch (error) { showToast(`Could not save the settings: ${error.message}`, 'error'); }
    finally { button.disabled = false; }
}

document.addEventListener('DOMContentLoaded', () => {
    const root = detailPage();
    if (!root) return;
    const head = detailHead(), stats = JSON.parse(document.getElementById('initial-detail-stats').textContent);
    if (stats.state) updateDashboardStats(root.dataset.transferId, stats);
    renderTransferLead(head);
    renderTransferActions(head);
    root.querySelectorAll('.tab-link').forEach(link => link.addEventListener('click', event => {
        event.preventDefault();
        history.replaceState(null, '', '#' + link.dataset.tab);
        switchTab(link.dataset.tab);
    }));
    addEventListener('hashchange', () => switchTab(location.hash.slice(1)));
    document.getElementById('transfer-settings').addEventListener('submit', event => { event.preventDefault(); saveSettings(); });
    document.getElementById('start-checksums').addEventListener('click', () => loadChecksums(true));
    detailRequest('timeline').then(samples => { trendSamples.unshift(...samples.map(sample => ({ ...sample, peers: Math.max(0, sample.peers - sample.seeds) }))); drawTrends(); })
        .catch(error => console.warn('Earlier speeds unavailable', error));
    switchTab(location.hash.slice(1) || 'overview');
    setInterval(() => {
        if (!document.hidden && ['running', 'seeding'].includes(head.dataset.status)) refreshDashboardStats(root.dataset.transferId);
    }, 5000);
});

// Which transfers are shown, until the browser tab is closed.
const filterKey = 'tf-transfer-filter';
const autoRefreshKey = 'tf-auto-refresh';

function transferFilter() { return sessionStorage.getItem(filterKey) || 'all'; }

function applyTransferFilter() {
    const wanted = transferFilter();
    document.querySelectorAll('[data-filter]').forEach(button =>
        button.setAttribute('aria-pressed', String(button.dataset.filter === wanted)));
    document.querySelectorAll('#dashboard-transfers .transfer-row').forEach(row => {
        const filtered = wanted !== 'all' && row.dataset.status !== wanted;
        row.toggleAttribute('data-filtered', filtered);
        // Nothing is done to transfers that are not in view
        if (filtered) row.querySelector('.transfer-check').checked = false;
    });
    transferPager.render();
}

let dashboardRefreshTimer = null;
function configureDashboardRefresh() {
    const enabled = localStorage.getItem(autoRefreshKey) !== 'false';
    const button = document.getElementById('toggle-auto-refresh');
    if (button) {
        button.textContent = enabled ? 'Auto-refresh: On' : 'Auto-refresh: Off';
        button.setAttribute('aria-pressed', String(enabled));
        button.setAttribute('role', 'switch');
        button.setAttribute('aria-checked', String(enabled));
        button.title = 'Auto-refresh. Last refresh: ' + (window.lastDashboardRefresh || 'not yet');
    }
    clearInterval(dashboardRefreshTimer);
    dashboardRefreshTimer = null;
    if (enabled && document.getElementById('dashboard-transfers')) {
        dashboardRefreshTimer = setInterval(() => {
            // The others have no statistics, or none that change
            document.querySelectorAll('#dashboard-transfers :is([data-status=running], [data-status=seeding])')
                .forEach(row => refreshDashboardStats(row.dataset.transferId));
        }, 10000);
    }
}

document.addEventListener('DOMContentLoaded', () => {
    const transferBody = document.querySelector('#dashboard-transfers tbody');
    if (transferBody) {
        let draggedId = null;
        transferBody.addEventListener('dragstart', event => {
            const handle = event.target.closest('.drag-handle');
            if (!handle) { event.preventDefault(); return; }
            draggedId = handle.closest('tr').dataset.transferId;
            handle.closest('tr').classList.add('dragging');
            event.dataTransfer.setData('data-transfer-id', draggedId);
            event.dataTransfer.effectAllowed = 'move';
        });
        transferBody.addEventListener('dragover', event => {
            if (draggedId && event.target.closest('tr[data-transfer-id]'))
                event.preventDefault();
        });
        transferBody.addEventListener('drop', async event => {
            event.preventDefault();
            const target = event.target.closest('tr[data-transfer-id]');
            const id = event.dataTransfer.getData('data-transfer-id') || draggedId;
            if (!target || !id || id === target.dataset.transferId) return;
            const row = Array.from(transferBody.rows).find(r => r.dataset.transferId === id);
            if (!row) return;
            const afterId = target.dataset.transferId;
            try {
                const response = await fetch(`/api/transfers/${encodeURIComponent(id)}/reorder`, {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json', 'X-FS-CSRF': getCsrfToken() },
                    body: JSON.stringify({ after_id: afterId })
                });
                if (!response.ok) throw new Error(`HTTP ${response.status}`);
                const orderedIds = await response.json();
                for (const transferId of orderedIds) {
                    const orderedRow = Array.from(transferBody.rows)
                        .find(r => r.dataset.transferId === transferId);
                    if (orderedRow) transferBody.appendChild(orderedRow);
                }
                rememberTransferOrder();
                transferPager.render();
            } catch (error) {
                console.error('Transfer reorder failed:', error);
            } finally {
                draggedId = null;
                transferBody.querySelectorAll('.dragging').forEach(row => row.classList.remove('dragging'));
            }
        });
        transferBody.addEventListener('dragend', () => {
            draggedId = null;
            transferBody.querySelectorAll('.dragging').forEach(row => row.classList.remove('dragging'));
        });
    }
    const buttons = Array.from(document.querySelectorAll('[data-filter]'));
    buttons.forEach(button => button.addEventListener('click', () => {
        sessionStorage.setItem(filterKey, button.dataset.filter);
        transferPager.page = 0;
        updateStatsBar();
        applyTransferFilter();
    }));
    const rows = Array.from(document.querySelectorAll('#dashboard-transfers .transfer-row'));
    if (!rows.some(row => row.dataset.status === transferFilter())) sessionStorage.removeItem(filterKey);
    rows.forEach(row => { renderTransferLead(row); renderTransferActions(row); });
    rememberTransferOrder();
    updateStatsBar();
    document.getElementById('toggle-auto-refresh')?.addEventListener('click', () => {
        localStorage.setItem(autoRefreshKey, String(localStorage.getItem(autoRefreshKey) === 'false'));
        configureDashboardRefresh();
    });
    applyTransferFilter();
    configureDashboardRefresh();
});

function updateDashboardStats(transferId, stats) {
    const row = transferRow(transferId);
    if (!row || !stats) return;
    if (row.dataset.status === 'completed' && stats.state !== 'seeding')
        stats = { ...stats, progress: 1, downloaded_bytes: stats.total_bytes, download_rate: 0, upload_rate: 0 };
    transferStats.set(String(transferId), stats);
    if (stats.state === 'seeding' && row.dataset.status === 'completed') updateTransferRow(transferId, 'seeding');
    const status = row.dataset.status;
    const progress = Math.max(0, Math.min(100, Number(stats.progress || 0) * 100));
    row.querySelector('.progress-bar-fill').style.width = `${progress}%`;
    row.querySelector('.progress-text').textContent = `${progress.toFixed(1)}%`;
    const total = Number(stats.total_bytes) || 0, checking = stats.state === 'checking files';
    row.querySelector('.size-cell').textContent = total <= 0 ? 'Size unknown'
        : progress >= 100 || checking ? formatBytes(total)
        : `${formatBytes(stats.downloaded_bytes ?? total * progress / 100)} of ${formatBytes(total)}`;
    const up = `↑ ${formatSpeed(stats.upload_rate || 0)}`;
    row.querySelector('.speed-cell').textContent = checking ? '' : status === 'seeding' ? up
        : status === 'running' ? `↓ ${formatSpeed(stats.download_rate)}${Number(stats.upload_rate) > 0 ? `  ${up}` : ''}` : '';
    const uploaded = Number(stats.uploaded_bytes) || 0;
    row.querySelector('.shared-text').textContent = !uploaded ? ''
        : `Uploaded ${formatBytes(uploaded)}${total > 0 ? ` (ratio ${(uploaded / total).toFixed(2)})` : ''}`;
    const seeds = Number(stats.num_seeds) || 0, peers = transferKind(row) === 'Torrent' ? otherPeers(stats) : Number(stats.num_peers) || 0;
    row.querySelector('.peer-cell').textContent = status !== 'completed' && (seeds || peers)
        ? `${seeds} ${seeds === 1 ? 'seed' : 'seeds'}, ${peers} ${peers === 1 ? 'peer' : 'peers'}` : '';
    renderTransferLead(row);
    updateTransferTotals();
    if (row.matches('.detail-head') && ['running', 'seeding'].includes(row.dataset.status)) addTrendSample(stats);
}

async function refreshDashboardStats(transferId) {
    if (!transferRow(transferId)) return;
    try {
        const response = await fetch(`/api/transfers/${encodeURIComponent(transferId)}/stats`);
        // Seeding ended by itself, such as at its ratio
        if (response.status === 404 && transferRow(transferId)?.dataset.status === 'seeding') updateTransferRow(transferId, 'completed');
        if (!response.ok) return;
        updateDashboardStats(transferId, await response.json());
        window.lastDashboardRefresh = new Date().toLocaleTimeString();
        const toggle = document.getElementById('toggle-auto-refresh');
        if (toggle) toggle.title = 'Auto-refresh. Last refresh: ' + window.lastDashboardRefresh;
    } catch (error) { console.error('Stats refresh failed:', error); }
}

const dashboardStatusOrder = ['running', 'queued', 'paused', 'seeding', 'completed', 'failed'];
function rememberTransferOrder() {
    document.querySelectorAll('#dashboard-transfers .transfer-row').forEach((row, index) => { row.dataset.order = index; });
    const sort = document.getElementById('sort-transfers');
    if (sort) sort.value = '';
}
function sortDashboard(column) {
    const body = document.getElementById('dashboard-transfers')?.tBodies[0];
    if (!body) return;
    const name = row => row.querySelector('.transfer-name').textContent.trim();
    const place = row => dashboardStatusOrder.indexOf(row.dataset.status);
    const rows = Array.from(body.rows).sort((a, b) =>
        (column === 'name' ? name(a).localeCompare(name(b), undefined, { numeric: true })
            : column === 'status' ? place(a) - place(b) : 0) || a.dataset.order - b.dataset.order);
    body.append(...rows);
    transferPager.render();
}

function selectedTransferIds() {
    return Array.from(document.querySelectorAll('#dashboard-transfers .transfer-check:checked'), input => input.value);
}
function updateBulkBar() {
    const selected = selectedTransferIds().length;
    const bar = document.getElementById('bulk-bar');
    if (!bar) return;
    bar.classList.toggle('visible', selected > 0);
    document.getElementById('bulk-count').textContent = `${selected} selected`;
    // The box in the header stands for the rows on screen
    const checks = Array.from(document.querySelectorAll('#dashboard-transfers tbody tr:not([hidden]) .transfer-check'));
    const checked = checks.filter(input => input.checked).length;
    const all = document.getElementById('select-all');
    if (!all) return;
    all.checked = checks.length > 0 && checked === checks.length;
    all.indeterminate = checked > 0 && checked < checks.length;
}
async function bulkTransferAction(action) {
    const seeding = id => document.querySelector(`#dashboard-transfers tr[data-transfer-id="${CSS.escape(id)}"]`)?.dataset.status === 'seeding';
    // A torrent that is seeding has nothing left to start
    const ids = selectedTransferIds().filter(id => action !== 'resume' || !seeding(id));
    if (!ids.length) return;
    let path = '/' + action;
    if (action === 'delete') {
        const choice = await askDelete(ids.length === 1 ? 'Delete this transfer?' : `Delete ${ids.length} transfers?`);
        if (!choice) return;
        path = `/delete?keep_data=${choice === 'keep'}`;
    }
    // Seeding cannot be paused, only ended
    await changeTransfers(ids, id => action === 'pause' && seeding(id) ? '/cancel' : path);
}

async function changeTransfers(ids, path) {
    const results = await Promise.allSettled(ids.map(async id => {
        const response = await fetch(`/api/transfers/${encodeURIComponent(id)}${path(id)}`,
            { method: 'POST', headers: { 'X-FS-CSRF': getCsrfToken() } });
        if (!response.ok) throw new Error(`${id}: HTTP ${response.status}`);
    }));
    const failed = results.filter(result => result.status === 'rejected');
    if (failed.length) { alert(`${failed.length} transfers could not be updated.`); console.error(failed); }
    location.reload();
}

// Asks what to do with the files. Answers 'keep', 'files', or null to change nothing.
function askDelete(title, name = '') {
    const dialog = document.createElement('dialog');
    dialog.className = 'delete-dialog';
    dialog.setAttribute('aria-labelledby', 'ask-delete-title');
    dialog.innerHTML = `<h2 id="ask-delete-title"></h2><p class="delete-name"></p>
        <p class="delete-note">Keep what was downloaded, or delete those files as well?</p>
        <div class="delete-buttons">
          <button type="button" class="btn" value="">Cancel</button>
          <button type="button" class="btn btn-danger-outline" value="files">Delete files too</button>
          <button type="button" class="btn btn-primary" value="keep">Keep files</button>
        </div>`;
    dialog.querySelector('h2').textContent = title;
    dialog.querySelector('.delete-name').textContent = name;
    dialog.querySelector('.delete-name').hidden = !name;
    document.body.append(dialog);
    return new Promise(resolve => {
        dialog.addEventListener('click', event => {
            const button = event.target.closest('button');
            if (button) dialog.close(button.value);
        });
        dialog.addEventListener('close', () => { dialog.remove(); resolve(dialog.returnValue || null); });
        dialog.showModal();
    });
}

async function deleteTransfer(id) {
    const row = transferRow(id);
    const choice = await askDelete('Delete this transfer?', (row?.querySelector('.transfer-name a') || row?.querySelector('.transfer-name'))?.title);
    if (!choice) return;
    try {
        const response = await fetch(`/api/transfers/${encodeURIComponent(id)}/delete?keep_data=${choice === 'keep'}`,
            { method: 'POST', headers: { 'X-FS-CSRF': getCsrfToken() } });
        if (!response.ok) throw new Error((await response.json().catch(() => ({}))).error || `HTTP ${response.status}`);
        if (document.getElementById('dashboard-transfers')) location.reload();
        else location.href = '/';
    } catch (error) { showToast(`Could not delete it: ${error.message}`, 'error'); }
}

document.addEventListener('DOMContentLoaded', () => {
    const table = document.getElementById('dashboard-transfers');
    if (!table) return;
    const initial = document.getElementById('initial-transfer-stats');
    if (initial) {
        try {
            const stats = JSON.parse(initial.textContent);
            Object.entries(stats).forEach(([id, data]) => updateDashboardStats(id, data));
        } catch (error) { console.error('Invalid initial stats:', error); }
    }
    document.getElementById('sort-transfers')?.addEventListener('change', event => sortDashboard(event.target.value));
    table.addEventListener('change', event => {
        if (event.target.matches('.transfer-check')) updateBulkBar();
    });
    document.getElementById('select-all')?.addEventListener('change', event => {
        table.querySelectorAll('tbody tr:not([hidden]) .transfer-check').forEach(input => { input.checked = event.target.checked; });
        updateBulkBar();
    });
});

document.addEventListener('DOMContentLoaded', () => {
    const stream = new TransferEventStream('/api/events');
    stream.subscribe(event => {
        if (event.transfer_id != null) {
            if (event.type === 'ProgressUpdated') refreshDashboardStats(event.transfer_id);
            else updateTransferRow(event.transfer_id, STATUS_AFTER_EVENT[event.type] || event.type);
        }
    });
    stream.connect();
});

// Subtle progress indicator while navigating between application pages.
document.addEventListener('DOMContentLoaded', () => {
    document.addEventListener('click', event => {
        const anchor = event.target.closest('a[href]');
        if (!anchor || event.defaultPrevented || event.button !== 0 ||
            event.metaKey || event.ctrlKey || event.shiftKey || event.altKey ||
            anchor.target === '_blank' || anchor.hasAttribute('download')) return;
        const destination = new URL(anchor.href, location.href);
        if (destination.origin !== location.origin ||
            (destination.pathname === location.pathname &&
             destination.search === location.search)) return;
        if (document.querySelector('.navigation-progress')) return;
        const indicator = document.createElement('div');
        indicator.className = 'navigation-progress';
        indicator.setAttribute('aria-hidden', 'true');
        document.body.append(indicator);
        setTimeout(() => indicator.remove(), 3000);
    });
});

// Show skeleton placeholders only until the dashboard's initial data is ready.
document.addEventListener('DOMContentLoaded', () => {
    const table = document.getElementById('dashboard-transfers');
    const body = table?.tBodies[0];
    if (!body || body.querySelector('tr[data-transfer-id]')) return;
    const initial = document.getElementById('initial-transfer-stats');
    if (!initial || initial.textContent.trim() === '{}') return;
    const placeholders = [];
    const columns = table.tHead?.rows[0]?.cells.length || 9;
    for (let i = 0; i < 3; i++) {
        const row = document.createElement('tr');
        row.className = 'skeleton-row';
        row.setAttribute('aria-hidden', 'true');
        for (let c = 0; c < columns; c++) {
            const cell = row.insertCell();
            const shimmer = document.createElement('span');
            shimmer.className = 'skeleton-cell';
            cell.append(shimmer);
        }
        body.append(row);
        placeholders.push(row);
    }
    requestAnimationFrame(() => {
        requestAnimationFrame(() => placeholders.forEach(row => row.remove()));
    });
});
