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
        if (!table) return;
        const names = ['reorder','indicator','select','name','size','progress','speed','peers','status','actions'];
        const hidden = new Set(config.hidden_columns || []);
        for (const row of table.rows)
            Array.from(row.cells).forEach((cell, index) => cell.hidden = hidden.has(names[index]));
        transferPager.start(table, config);
        document.querySelectorAll('[data-timestamp]').forEach(element => {
            const date = new Date(element.dataset.timestamp);
            if (Number.isNaN(date.getTime())) return;
            if (config.date_format === 'iso') element.textContent = date.toISOString();
            else if (config.date_format === 'absolute') element.textContent = date.toLocaleString();
            else {
                const delta = Math.round((Date.now() - date.getTime()) / 60000);
                element.textContent = delta < 60 ? `${delta} minutes ago` : `${Math.round(delta / 60)} hours ago`;
            }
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

async function transferControl(transferId, action) {
    const button = document.activeElement?.matches('.transfer-actions .btn, .control-actions .btn') ? document.activeElement : null;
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
        showToast('Transfer ' + action + ' completed.', 'success');
        if (['restart', 'wipe'].includes(action) && document.getElementById('transfer-detail'))
            location.reload();
    } catch (error) {
        console.error(`Transfer ${action} failed:`, error);
        showToast(`Transfer ${action} failed: ${error.message}`, 'error');
    } finally {
        button?.classList.remove('is-loading');
        if (button) button.disabled = false;
    }
}

// The status in an event is a number and can be from just before the change.
const STATUS_AFTER_EVENT = {
    Created: 'queued', Queued: 'queued', Started: 'running', Resumed: 'running',
    Paused: 'paused', Completed: 'completed', Failed: 'failed'
};

function updateTransferRow(transferId, newStatus) {
    const row = Array.from(document.querySelectorAll('tr[data-transfer-id]'))
        .find(element => element.dataset.transferId === String(transferId));
    if (!row || !newStatus) return;

    const status = String(newStatus).toLowerCase();
    const badge = row.querySelector('.status-badge');
    if (badge) {
        badge.textContent = status.charAt(0).toUpperCase() + status.slice(1);
        badge.className = `status-badge status-${status}`;
        updateStatusLight(row, row.dataset.numSeeds ?? 0);
        applySeedingVisibility();
        showWaitReason(transferId, badge, status);
    }

    const actions = row.querySelector('.transfer-actions');
    if (!actions) return;
    actions.replaceChildren();

    const addButton = (label, action, style) => {
        const button = document.createElement('button');
        button.type = 'button';
        button.className = `btn btn-sm ${style}`;
        button.textContent = label;
        button.addEventListener('click', () => transferControl(transferId, action));
        actions.appendChild(button);
    };

    if (status === 'running') {
        addButton('Pause', 'pause', 'btn-warning');
        addButton('Cancel', 'cancel', 'btn-danger');
        addButton('Force Stop', 'force-stop', 'btn-danger');
    }
    if (status === 'paused') {
        addButton('Resume', 'resume', 'btn-success');
        addButton('Cancel', 'cancel', 'btn-danger');
    }
    if (status === 'queued') {
        addButton('Start', 'resume', 'btn-success');
        addButton('DeQueue', 'dequeue', 'btn-warning');
    }
    if (['completed', 'failed'].includes(status)) {
        addButton('Restart', 'restart', 'btn-success');
        addButton('Wipe & Retry', 'wipe', 'btn-warning');
    }

    if (row.querySelector('.transfer-check')) {
        const deleteButton = document.createElement('button');
        deleteButton.type = 'button';
        deleteButton.className = 'btn btn-danger btn-sm';
        deleteButton.textContent = 'Delete';
        deleteButton.addEventListener('click', () => deleteTransfer(transferId));
        actions.appendChild(deleteButton);
    }
    updateStatsBar();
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
    const statsBar = document.querySelector('.stats-bar');
    if (!statsBar) return;

    const rows = document.querySelectorAll('tr[data-transfer-id]');
    let active = 0, queued = 0, paused = 0, completed = 0, failed = 0;

    rows.forEach(row => {
        const badge = row.querySelector('.status-badge');
        if (!badge) return;
        const status = badge.textContent.trim().toLowerCase();
        if (status === 'running') active++;
        else if (status === 'queued') queued++;
        else if (status === 'paused') paused++;
        else if (status === 'completed') completed++;
        else if (status === 'failed') failed++;
    });

    const counts = { active, queued, paused, completed, failed };
    for (const value of statsBar.querySelectorAll('[data-stat]'))
        value.textContent = counts[value.dataset.stat] + Number(value.dataset.notListed || 0);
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

async function addTransfer() {
    const source = document.querySelector('#add-source')?.value.trim() || '';
    const destination = document.querySelector('#add-destination')?.value.trim() || '';
    if (!source) {
        showToast('Enter a transfer source.', 'error');
        return;
    }

    try {
        const response = await fetch('/api/transfers', {
            method: 'POST',
            headers: {
                'Content-Type': 'application/json',
                'X-FS-CSRF': getCsrfToken()
            },
            body: JSON.stringify({ source, destination, profile_id: document.querySelector('#add-profile')?.value || '' })
        });
        if (!response.ok) {
            const failure = await response.json().catch(() => ({}));
            throw new Error(failure.error || `HTTP ${response.status}`);
        }
        showToast('Transfer added successfully.', 'success');
        setTimeout(() => window.location.reload(), 1000);
    } catch (error) {
        showToast(`Failed to add transfer: ${error.message}`, 'error');
    }
}

async function uploadTorrent() {
    const fileInput = document.querySelector('#torrent-file-input');
    const resultSpan = document.querySelector('#upload-filename');
    if (!fileInput || !fileInput.files.length) return;

    const files = Array.from(fileInput.files);
    const destination = document.querySelector('#add-destination')?.value.trim() || '';
    const profile = document.querySelector('#add-profile')?.value || '';
    const results = [];
    let succeeded = 0;
    for (const file of files) {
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
                throw new Error(error.error || `HTTP ${response.status}`);
            }
            succeeded++;
            results[results.length - 1] = `${file.name}: uploaded`;
        } catch (error) {
            results[results.length - 1] = `${file.name}: ${error.message}`;
        }
        if (resultSpan) resultSpan.textContent = results.join(' | ');
    }
    showToast(`${succeeded}/${files.length} torrents uploaded`, succeeded === files.length ? 'success' : 'error');
    fileInput.value = '';
}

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

const loadedTransferTabs = new Set();
function formatBytes(bytes) {
    if (bytes == null || !Number.isFinite(Number(bytes)) || Number(bytes) < 0) return 'Unknown';
    let value = Number(bytes), unit = 0;
    const units = ['B', 'KB', 'MB', 'GB', 'TB'];
    while (value >= 1024 && unit < units.length - 1) { value /= 1024; unit++; }
    return `${value.toFixed(unit ? 1 : 0)} ${units[unit]}`;
}
function formatSpeed(bytesPerSec) { return `${formatBytes(bytesPerSec)}/s`; }
function formatETA(seconds) {
    if (seconds == null || seconds < 0 || !Number.isFinite(Number(seconds))) return 'Unknown';
    const total = Math.floor(seconds), hours = Math.floor(total / 3600), minutes = Math.floor((total % 3600) / 60);
    return hours ? `${hours}h ${minutes}m` : `${minutes}m ${total % 60}s`;
}
let hostsRefreshTimer = null;
function switchTab(tabName) {
    const root = document.querySelector('#transfer-detail');
    if (!root || !root.querySelector(`.tab-link[data-tab="${tabName}"]`)) return;
    root.querySelectorAll('.tab-link').forEach(link => link.classList.toggle('active', link.dataset.tab === tabName));
    root.querySelectorAll('.tab-section').forEach(section => section.classList.toggle('active', section.id === tabName));
    if (hostsRefreshTimer) { clearInterval(hostsRefreshTimer); hostsRefreshTimer = null; }
if (tabName === 'hosts') {
    hostsRefreshTimer = setInterval(() => {
        if (!document.getElementById('hosts')?.classList.contains('active')) return;
        loadedTransferTabs.delete(`${root.dataset.transferId}:hosts`);
        loadTabData('hosts', root.dataset.transferId);
    }, 5000);
}
if (!['details', 'control'].includes(tabName)) loadTabData(tabName, root.dataset.transferId);
}
async function loadTabData(tabName, transferId) {
    const key = `${transferId}:${tabName}`;
    if (loadedTransferTabs.has(key)) return;
    const panel = document.getElementById(tabName);
    if (!panel) return;
    loadedTransferTabs.add(key);
    try {
        const response = await fetch(`/api/transfers/${encodeURIComponent(transferId)}/${tabName}`);
        if (!response.ok) throw new Error(`HTTP ${response.status}`);
        const data = await response.json();
        if (tabName === 'stats') updateStatsPanel(data);
if (tabName === 'hosts') {
    panel.replaceChildren();
    const table = document.createElement('table');
    table.className = 'transfer-table';
    const header = table.createTHead().insertRow();
    ['IP', 'Client', 'Down Speed', 'Up Speed', 'Progress %', 'Flags'].forEach(name => {
        const th = document.createElement('th'); th.textContent = name; header.append(th);
    });
    const body = table.createTBody();
    for (const peer of data) {
        const row = body.insertRow();
        [peer.ip, peer.client, formatSpeed(peer.download_rate),
         formatSpeed(peer.upload_rate), `${(Number(peer.progress || 0) * 100).toFixed(1)}%`,
         peer.flags].forEach(value => { const cell = row.insertCell(); cell.textContent = value ?? ''; });
    }
    if (!data.length) {
        const row = body.insertRow(); const cell = row.insertCell();
        cell.colSpan = 6; cell.textContent = 'No connected peers.';
    }
    panel.append(table);
}
if (tabName === 'scrape') {
    panel.replaceChildren();
    const grid = document.createElement('div'); grid.className = 'stats-grid';
    for (const [label, value] of Object.entries({
        Complete: data.complete, Downloaded: data.downloaded,
        Incomplete: data.incomplete, Tracker: data.tracker_url || 'Unavailable'
    })) {
        const card = document.createElement('div'); card.className = 'stat-card';
        const title = document.createElement('div'); title.className = 'stat-label';
        title.textContent = label;
        const display = document.createElement('div'); display.className = 'stat-value';
        display.textContent = value ?? 0; card.append(title, display); grid.append(card);
    }
    panel.append(grid);
}
if (tabName === 'charts') {
    const samples = Array.isArray(data) ? data : [];
    const drawSeries = (id, fields, colors) => {
        const canvas = document.getElementById(id), ctx = canvas?.getContext('2d');
        if (!ctx) return;
        const {width, height} = canvas;
        ctx.clearRect(0, 0, width, height);
        const max = Math.max(1, ...samples.flatMap(s => fields.map(f => Number(s[f]) || 0)));
        fields.forEach((field, index) => {
            ctx.beginPath(); ctx.strokeStyle = colors[index]; ctx.lineWidth = 2;
            samples.forEach((sample, i) => {
                const x = samples.length < 2 ? 0 : i * width / (samples.length - 1);
                const y = height - (Number(sample[field]) || 0) * height / max;
                if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
            });
            ctx.stroke();
        });
    };
    drawSeries('speed-history-chart', ['download_rate', 'upload_rate'], ['#397bcc', '#3a9c78']);
    drawSeries('peer-history-chart', ['seeds', 'peers'], ['#397bcc', '#3a9c78']);
    const canvas = document.getElementById('ratio-chart');
    const ctx = canvas?.getContext('2d');
    if (ctx) {
        const latest = samples.at(-1) || {};
        const down = Math.max(0, Number(latest.downloaded_bytes) || 0);
        const up = Math.max(0, Number(latest.uploaded_bytes) || 0);
        const total = down + up;
        ctx.clearRect(0, 0, canvas.width, canvas.height);
        let start = -Math.PI / 2;
        for (const [amount, color] of [[down, '#397bcc'], [up, '#3a9c78']]) {
            const end = start + (total ? amount / total : 0.5) * Math.PI * 2;
            ctx.beginPath(); ctx.moveTo(100, 90); ctx.arc(100, 90, 75, start, end);
            ctx.closePath(); ctx.fillStyle = color; ctx.fill(); start = end;
        }
    }
}
        if (tabName === 'checksums') updateChecksumsPanel(data.files || []);
        if (tabName === 'files') updateFilesPanel(data.files || []);
        if (tabName === 'log') updateLogPanel(data.lines || []);
        if (tabName === 'settings') {
            for (const name of ['max_download_rate', 'max_upload_rate', 'max_connections', 'seed_ratio_limit', 'completion_activity']) {
                const input = document.getElementById(name.replaceAll('_', '-'));
                if (input && data[name] !== undefined) input.value = data[name];
            }
        }
    } catch (error) {
        loadedTransferTabs.delete(key);
        if (tabName !== 'settings') panel.textContent = `Unable to load ${tabName}: ${error.message}`;
        else document.getElementById('settings-message').textContent = `Unable to load settings: ${error.message}`;
    }
}
function updateStatsPanel(stats) {
    const panel = document.getElementById('stats'); panel.replaceChildren();
    const percent = Math.max(0, Math.min(100, Number(stats.progress || 0) * 100));
    const progress = document.createElement('div'); progress.className = 'progress-bar-container';
    const fill = document.createElement('div'); fill.className = 'progress-bar-fill'; fill.style.width = `${percent}%`;
    progress.append(fill); panel.append(progress);
    const grid = document.createElement('div'); grid.className = 'stats-grid';
    const values = { Progress: `${percent.toFixed(1)}%`, Download: formatSpeed(stats.download_rate),
        Upload: formatSpeed(stats.upload_rate), Seeds: stats.num_seeds, Peers: stats.num_peers,
        Downloaded: formatBytes(stats.downloaded_bytes), Uploaded: formatBytes(stats.uploaded_bytes),
        Total: formatBytes(stats.total_bytes), ETA: formatETA(stats.eta_seconds) };
    for (const [label, value] of Object.entries(values)) {
        const card = document.createElement('div'); card.className = 'stat-card';
        const title = document.createElement('div'); title.className = 'stat-label'; title.textContent = label;
        const display = document.createElement('div'); display.className = 'stat-value'; display.textContent = value;
        card.append(title, display); grid.append(card);
    }
    panel.append(grid);
}
function updateFilesPanel(files) {
    const panel = document.getElementById('files'); panel.replaceChildren();
    if (!files.length) { panel.textContent = 'No file details available.'; return; }
    const table = document.createElement('table'); table.className = 'transfer-table';
    const row = table.createTHead().insertRow();
    ['Name', 'Size', 'Progress', 'Priority', 'Tools'].forEach(text => { const th = document.createElement('th'); th.textContent = text; row.append(th); });
    const body = table.createTBody();
    files.forEach((file, index) => {
        const tr = body.insertRow();
        [file.name, formatBytes(file.size), `${(Number(file.progress || 0) * 100).toFixed(1)}%`].forEach(value => {
            const td = tr.insertCell(); td.textContent = String(value);
        });
        const cell = tr.insertCell();
        const select = document.createElement('select');
        select.setAttribute('aria-label', `Priority for ${file.name}`);
        for (const [value, label] of [[0, 'Skip'], [4, 'Normal'], [7, 'High']]) {
            const option = document.createElement('option');
            option.value = String(value);
            option.textContent = label;
            option.selected = Number(file.priority) === value;
            select.append(option);
        }
        select.addEventListener('change', async () => {
            const transferId = document.getElementById('transfer-detail')?.dataset.transferId;
            const previous = file.priority;
            select.disabled = true;
            try {
                const response = await fetch(`/api/transfers/${encodeURIComponent(transferId)}/files/priority`, {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json', 'X-FS-CSRF': getCsrfToken() },
                    body: JSON.stringify({ file_index: Number(file.file_index ?? index), priority: Number(select.value) })
                });
                if (!response.ok) throw new Error(`HTTP ${response.status}`);
                file.priority = Number(select.value);
            } catch (error) {
                select.value = String(previous);
                console.error('Could not update torrent file priority:', error);
            } finally {
                select.disabled = false;
            }
        });
        cell.append(select);
        const tools = tr.insertCell();
        const transferId = document.getElementById('transfer-detail')?.dataset.transferId;
        const name = String(file.name || '');
        const lower = name.toLowerCase();
        const archive = /\.(zip|tar\.gz|tgz)$/.test(lower);
        const nfo = lower.endsWith('.nfo');
        for (const [action, label] of [['move', 'Move'], ['rename', 'Rename'],
                                      ...(archive ? [['uncomp', 'Extract']] : []),
                                      ...(nfo ? [['nfo', 'View NFO']] : [])]) {
            const link = document.createElement('a');
            link.href = `/tools/${action}?transfer=${encodeURIComponent(transferId)}&file=${encodeURIComponent(name)}`;
            link.textContent = label;
            link.className = 'btn btn-sm';
            tools.append(link, document.createTextNode(' '));
        }
        const path = name;
        const url = action => `/api/files/${action}?transfer=${encodeURIComponent(transferId)}&path=${encodeURIComponent(path)}`;
        const download = document.createElement('a');
        download.href = url('download');
        download.textContent = 'Download';
        tools.append(download, document.createTextNode(' '));
        if (/\.(mp4|mkv|avi|mov|wmv|mp3|flac|aac)$/i.test(name)) {
            const stream = document.createElement('a');
            stream.href = url('stream');
            stream.textContent = 'Open in VLC';
            stream.title = 'Copy this URL into VLC Open Network Stream';
            tools.append(stream, document.createTextNode(' '));
        }
        async function operation(route, payload) {
            const response = await fetch(route, {
                method: 'POST',
                headers: {'Content-Type': 'application/json', 'X-FS-CSRF': getCsrfToken()},
                body: JSON.stringify({...payload, transfer: transferId})
            });
            const result = await response.json();
            if (!response.ok) throw new Error(result.error || 'Operation failed');
            return result;
        }
        const remove = document.createElement('button');
        remove.type = 'button';
        remove.textContent = 'Delete';
        remove.addEventListener('click', async () => {
            if (!confirm(`Delete ${name}?`)) return;
            try {
                await operation('/api/files/delete', {path});
                tr.remove();
            } catch (error) { alert(error.message); }
        });
        tools.append(remove);
        if (name.toLowerCase().endsWith('.sfv')) {
            const check = document.createElement('button');
            check.type = 'button';
            check.textContent = 'SFV Check';
            check.addEventListener('click', async () => {
                try {
                    alert(JSON.stringify(
                        await operation('/api/files/sfv-check', {sfv_path: path}), null, 2));
                } catch (error) { alert(error.message); }
            });
            tools.append(check);
        }
    }); panel.append(table);
}
function updateChecksumsPanel(files) {
    const panel = document.getElementById('checksums');
    panel.replaceChildren();
    if (!files.length) { panel.textContent = 'No completed output files available.'; return; }
    const table = document.createElement('table');
    table.className = 'transfer-table';
    const header = table.createTHead().insertRow();
    ['Name', 'Size', 'MD5', 'SHA1', 'SHA256'].forEach(name => {
        const th = document.createElement('th'); th.textContent = name; header.append(th);
    });
    const body = table.createTBody();
    files.forEach(file => {
        const row = body.insertRow();
        [file.name, formatBytes(file.size)].forEach(value => {
            row.insertCell().textContent = value;
        });
        ['md5', 'sha1', 'sha256'].forEach(key => {
            const cell = row.insertCell();
            const code = document.createElement('code');
            code.textContent = file[key];
            const copy = document.createElement('button');
            copy.type = 'button'; copy.className = 'btn btn-sm';
            copy.textContent = 'Copy';
            copy.setAttribute('aria-label', `Copy ${key} for ${file.name}`);
            copy.addEventListener('click', async () => {
                try { await navigator.clipboard.writeText(file[key]); copy.textContent = 'Copied'; }
                catch (_) { copy.textContent = 'Copy failed'; }
            });
            cell.append(code, ' ', copy);
        });
    });
    panel.append(table);
}
function updateLogPanel(lines) {
    const panel = document.getElementById('log'); panel.replaceChildren();
    const pre = document.createElement('pre');
    pre.textContent = lines.length ? lines.join('\n') : 'No log entries recorded.';
    panel.append(pre);
}
async function saveSettings(transferId) {
    const payload = {};
    for (const name of ['max_download_rate', 'max_upload_rate', 'max_connections', 'seed_ratio_limit'])
        payload[name] = Number(document.getElementById(name.replaceAll('_', '-')).value);
    payload.completion_activity = document.getElementById('completion-activity').value;
    const message = document.getElementById('settings-message');
    try {
        const response = await fetch(`/api/transfers/${encodeURIComponent(transferId)}/settings`, {
            method: 'POST', headers: { 'Content-Type': 'application/json', 'X-FS-CSRF': getCsrfToken() },
            body: JSON.stringify(payload)
        });
        if (!response.ok) throw new Error(`HTTP ${response.status}`);
        message.textContent = 'Settings saved.';
    } catch (error) { message.textContent = `Unable to save settings: ${error.message}`; }
}
document.addEventListener('DOMContentLoaded', () => {
    const root = document.getElementById('transfer-detail');
    if (!root) return;
    root.querySelectorAll('.tab-link').forEach(link => link.addEventListener('click', event => {
        event.preventDefault(); switchTab(link.dataset.tab);
    }));
    document.getElementById('transfer-settings')?.addEventListener('submit', event => {
        event.preventDefault(); saveSettings(root.dataset.transferId);
    });
    if (location.hash) switchTab(location.hash.slice(1));
});


// Keep filtering and lights in sync with initial stats, events and AJAX polling.
const showSeedingKey = 'tf-show-seeding';
const autoRefreshKey = 'tf-auto-refresh';

function applySeedingVisibility() {
    const show = localStorage.getItem(showSeedingKey) !== 'false';
    const button = document.getElementById('toggle-seeding');
    if (button) {
        button.textContent = show ? 'Hide seeding' : 'Show seeding';
        button.setAttribute('aria-pressed', String(show));
    }
    document.querySelectorAll('#dashboard-transfers tbody tr').forEach(row => {
        const status = row.querySelector('.status-badge')?.textContent.trim().toLowerCase();
        const filtered = !show && ['finished', 'seeding'].includes(status);
        row.toggleAttribute('data-filtered', filtered);
        row.hidden = filtered;
    });
    transferPager.render();
}

function updateStatusLight(row, seeds) {
    const light = row.querySelector('.status-light');
    if (!light) return;
    const status = row.querySelector('.status-badge')?.textContent.trim().toLowerCase();
    // Row-state dots represent transfer status, not independent seed availability.
    const normalized = ['running','seeding','paused','queued','completed','failed'].includes(status) ? status : 'queued';
    const description = 'Transfer status: ' + normalized;
    light.className = 'status-light status-light--' + normalized;
    light.title = description;
    light.setAttribute('aria-label', description);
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
        button.title = 'Last refresh: ' + (window.lastDashboardRefresh || 'not yet');
    }
    clearInterval(dashboardRefreshTimer);
    dashboardRefreshTimer = null;
    if (enabled && document.getElementById('dashboard-transfers')) {
        dashboardRefreshTimer = setInterval(() => {
            document.querySelectorAll('#dashboard-transfers tbody tr[data-transfer-id]')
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
    document.getElementById('toggle-seeding')?.addEventListener('click', () => {
        localStorage.setItem(showSeedingKey, String(localStorage.getItem(showSeedingKey) === 'false'));
        applySeedingVisibility();
    });
    document.getElementById('toggle-auto-refresh')?.addEventListener('click', () => {
        localStorage.setItem(autoRefreshKey, String(localStorage.getItem(autoRefreshKey) === 'false'));
        configureDashboardRefresh();
    });
    document.querySelectorAll('#dashboard-transfers tbody tr').forEach(row => updateStatusLight(row, 0));
    applySeedingVisibility();
    configureDashboardRefresh();
});

function updateDashboardStats(transferId, stats) {
    const row = Array.from(document.querySelectorAll('#dashboard-transfers tbody tr'))
        .find(row => row.dataset.transferId === String(transferId));
    if (!row || !stats) return;
    const progress = Math.max(0, Math.min(100, Number(stats.progress || 0) * 100));
    row.querySelector('.progress-bar-fill').style.width = `${progress}%`;
    row.querySelector('.progress-text').textContent = `${progress.toFixed(1)}%`;
    row.querySelector('.size-cell').textContent = formatBytes(stats.total_bytes);
    row.querySelector('.speed-cell').textContent = formatSpeed(stats.download_rate);
    row.querySelector('.peer-cell').textContent = `${stats.num_seeds ?? 0} / ${stats.num_peers ?? 0}`;
    row.dataset.numSeeds = String(stats.num_seeds ?? 0);
    updateStatusLight(row, row.dataset.numSeeds);
}

async function refreshDashboardStats(transferId) {
    if (!document.getElementById('dashboard-transfers')) return;
    try {
        const response = await fetch(`/api/transfers/${encodeURIComponent(transferId)}/stats`);
        if (!response.ok) return;
        updateDashboardStats(transferId, await response.json());
        window.lastDashboardRefresh = new Date().toLocaleTimeString();
        const toggle = document.getElementById('toggle-auto-refresh');
        if (toggle) toggle.title = 'Last refresh: ' + window.lastDashboardRefresh;
    } catch (error) { console.error('Stats refresh failed:', error); }
}

const dashboardStatusOrder = ['queued', 'running', 'paused', 'completed', 'failed'];
let dashboardSort = { column: '', ascending: true };
function sortDashboard(column) {
    const table = document.getElementById('dashboard-transfers');
    if (!table) return;
    dashboardSort.ascending = dashboardSort.column === column ? !dashboardSort.ascending : true;
    dashboardSort.column = column;
    const rows = Array.from(table.tBodies[0].rows);
    rows.sort((a, b) => {
        const value = row => column === 'name'
            ? row.querySelector('.transfer-name').textContent.trim().toLowerCase()
            : row.querySelector('.status-badge').textContent.trim().toLowerCase();
        const left = value(a), right = value(b);
        const result = column === 'status'
            ? dashboardStatusOrder.indexOf(left) - dashboardStatusOrder.indexOf(right)
            : left.localeCompare(right);
        return dashboardSort.ascending ? result : -result;
    });
    table.tBodies[0].append(...rows);
    transferPager.render();
    table.querySelectorAll('.sortable').forEach(header => {
        header.querySelector('.sort-indicator').textContent = header.dataset.sort === column
            ? (dashboardSort.ascending ? '▲' : '▼') : '';
        header.setAttribute('aria-sort', header.dataset.sort === column
            ? (dashboardSort.ascending ? 'ascending' : 'descending') : 'none');
    });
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
    all.checked = checks.length > 0 && checked === checks.length;
    all.indeterminate = checked > 0 && checked < checks.length;
}
async function bulkTransferAction(action) {
    const ids = selectedTransferIds();
    if (!ids.length) return;
    if (action === 'delete' && !confirm(`Delete ${ids.length} selected transfers?`)) return;
    try {
        const results = await Promise.allSettled(ids.map(async id => {
            const response = await fetch(`/api/transfers/${encodeURIComponent(id)}${action === 'delete' ? '' : '/' + action}`,
                { method: action === 'delete' ? 'DELETE' : 'POST', headers: { 'X-FS-CSRF': getCsrfToken() } });
            if (!response.ok) throw new Error(`${id}: HTTP ${response.status}`);
        }));
        const failed = results.filter(result => result.status === 'rejected');
        if (failed.length) { alert(`${failed.length} transfers could not be updated.`); console.error(failed); }
        location.reload();
    } catch (error) { console.error('Bulk operation failed:', error); }
}
async function deleteTransfer(id) {
    const choice = prompt('Delete transfer data? Enter KEEP to retain downloaded files or REMOVE to delete them.', 'KEEP');
    if (choice === null) return;
    const selection = choice.trim().toUpperCase();
    if (selection !== 'KEEP' && selection !== 'REMOVE') {
        alert('Enter KEEP or REMOVE. No changes were made.');
        return;
    }
    if (selection === 'REMOVE' && !confirm('Permanently remove downloaded data for this transfer?')) return;
    try {
        const response = await fetch(`/api/transfers/${encodeURIComponent(id)}/delete?keep_data=${selection === 'KEEP'}`,
            { method: 'POST', headers: { 'X-FS-CSRF': getCsrfToken() } });
        if (!response.ok) throw new Error(`HTTP ${response.status}`);
        location.reload();
    } catch (error) { alert(`Delete failed: ${error.message}`); }
}


// Advertise columns hidden beyond either horizontal scroll boundary.
document.addEventListener('DOMContentLoaded', () => {
    const scroller = document.querySelector('.transfer-table-scroll');
    if (!scroller) return;
    const updateScrollCue = () => {
        const limit = Math.max(0, scroller.scrollWidth - scroller.clientWidth);
        scroller.classList.toggle('scroll-more-left', scroller.scrollLeft > 2);
        scroller.classList.toggle('scroll-more-right', scroller.scrollLeft < limit - 2);
    };
    scroller.addEventListener('scroll', updateScrollCue, { passive: true });
    if (typeof ResizeObserver !== 'undefined') {
        new ResizeObserver(updateScrollCue).observe(scroller);
    }
    window.addEventListener('resize', updateScrollCue);
    updateScrollCue();
});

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
    table.querySelectorAll('.sortable').forEach(header => {
        header.addEventListener('click', () => sortDashboard(header.dataset.sort));
        header.addEventListener('keydown', event => {
            if (event.key === 'Enter' || event.key === ' ') {
                event.preventDefault(); sortDashboard(header.dataset.sort);
            }
        });
    });
    table.addEventListener('change', event => {
        if (event.target.matches('.transfer-check')) updateBulkBar();
    });
    document.getElementById('select-all').addEventListener('change', event => {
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
            const detail = document.getElementById('transfer-detail');
            if (detail && detail.dataset.transferId === String(event.transfer_id) &&
                document.getElementById('hosts')?.classList.contains('active')) {
                loadedTransferTabs.delete(`${detail.dataset.transferId}:hosts`);
                loadTabData('hosts', detail.dataset.transferId);
            }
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
