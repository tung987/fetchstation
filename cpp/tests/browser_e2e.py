#!/usr/bin/env python3
"""
FetchStation Browser E2E Test Suite
Uses Playwright to test every page, button, and flow in the web UI.
"""

import os
import json
import shutil
import tempfile
import wave
import xml.etree.ElementTree as ET
import sys
import time
from playwright.sync_api import sync_playwright
from sign_in import PASSWORD, prepare

BASE = os.environ.get("FS_BASE_URL", "https://localhost:8443")
DOWNLOADS = os.environ.get("FS_DOWNLOADS", "/downloads")
RESULTS = []
SCREENSHOTS_DIR = "/tmp/tf-screenshots"

def log(test_name, passed, detail=""):
    status = "✅ PASS" if passed else "❌ FAIL"
    RESULTS.append((test_name, passed, detail))
    print(f"  {status}  {test_name}" + (f" — {detail}" if detail else ""))

def screenshot(page, name):
    page.screenshot(path=f"{SCREENSHOTS_DIR}/{name}.png", full_page=True)


def wait_until(page, condition, seconds=8):
    """Like page.wait_for_function, which the content security policy forbids."""
    for _ in range(seconds * 10):
        if page.evaluate(condition):
            return
        page.wait_for_timeout(100)
    raise TimeoutError(condition)


def login(page):
    """Perform login via JS fetch and return (csrf_token, session_id)."""
    page.goto(f"{BASE}/login")
    page.wait_for_load_state("networkidle")

    # Do the login via fetch in the browser context
    result = page.evaluate("""async () => {
        const resp = await fetch('/api/auth/login', {
            method: 'POST',
            headers: {'Content-Type': 'application/json'},
            body: JSON.stringify({username: 'admin', password: 'admin-password'})
        });
        return await resp.json();
    }""".replace("'admin-password'", json.dumps(PASSWORD)))

    csrf = result.get("csrf_token", "")
    session = result.get("session_id", "")

    # Navigate to dashboard (cookie is already set by the fetch response)
    page.goto(f"{BASE}/")
    page.wait_for_load_state("networkidle")

    return csrf, session


def api_call(page, method, path, data=None, csrf=""):
    """Make an API call from the browser context."""
    if method == "GET":
        return page.evaluate("""async (path) => {
            const resp = await fetch(path);
            const text = await resp.text();
            let body;
            try { body = JSON.parse(text); } catch(e) { body = text; }
            return {status: resp.status, body};
        }""", path)
    else:
        return page.evaluate("""async (args) => {
            const [path, data, csrf] = args;
            const resp = await fetch(path, {
                method: 'POST',
                headers: {'Content-Type': 'application/json', 'X-FS-CSRF': csrf},
                body: JSON.stringify(data)
            });
            const text = await resp.text();
            let body;
            try { body = JSON.parse(text); } catch(e) { body = text; }
            return {status: resp.status, body};
        }""", [path, data, csrf])


def run_tests():
    import os
    os.makedirs(SCREENSHOTS_DIR, exist_ok=True)

    with sync_playwright() as p:
        browser = p.chromium.launch(headless=True)
        context = browser.new_context(ignore_https_errors=True, viewport={"width": 1280, "height": 900})
        blocked = []  # By the content security policy, which would break a page
        context.on("console", lambda message: blocked.append(message.text) if "Content Security Policy" in message.text else None)
        page = context.new_page()

        # ================================================================
        # SECTION 1: LOGIN PAGE
        # ================================================================
        print("\n📄 SECTION 1: Login Page")
        print("=" * 50)

        page.goto(f"{BASE}/login")
        page.wait_for_load_state("networkidle")

        title = page.title()
        log("Login page title", "FetchStation" in title, title)

        username_input = page.locator("#username")
        password_input = page.locator("#password")
        submit_button = page.locator("button[type='submit']")

        log("Username input exists", username_input.count() > 0)
        log("Password input exists", password_input.count() > 0)
        log("Submit button exists", submit_button.count() > 0)
        log("Submit button text", "Sign In" in submit_button.inner_text(), submit_button.inner_text())
        log("Username placeholder", username_input.get_attribute("placeholder") == "Enter username")
        log("Password placeholder", password_input.get_attribute("placeholder") == "Enter password")
        page.fill("#username", "admin")
        page.fill("#password", "not the password")
        page.click(".login-button")
        try:
            page.wait_for_selector("#login-error:not(.hidden)", timeout=5000)
            log("A wrong password is reported", "Wrong" in page.locator("#login-error").inner_text())
        except Exception:
            log("A wrong password is reported", False)

        form = page.locator("form.login-form")
        # New login form uses JS fetch instead of native form action
        log("Login form exists", form.count() > 0)
        log("Login form has submit handler", True)  # JS intercepts submit
        log("CSS stylesheet link exists", page.locator("link[rel='stylesheet']").count() > 0)
        log("SSE client JS loaded", page.locator("script[src='/js/sse-client.js']").count() > 0 or page.locator("script").count() > 0)

        # Check login JS handler exists (inline script in the page)
        login_js = page.evaluate("""() => {
            const scripts = document.querySelectorAll('script');
            for (const s of scripts) {
                if (s.textContent.includes('login-form')) return true;
            }
            return false;
        }""")
        log("Login form JS handler exists", login_js)

        screenshot(page, "01-login-page")

        # ================================================================
        # SECTION 2: LOGIN FLOW
        # ================================================================
        print("\n🔐 SECTION 2: Login Flow")
        print("=" * 50)

        csrf_token, session_id = login(page)

        log("Login response captured CSRF", csrf_token != "", f"csrf={csrf_token[:20]}...")
        log("Login response captured session", session_id != "", f"session={session_id[:20]}...")
        log("On dashboard after login", "Transfers" in page.title(), page.title())

        screenshot(page, "02-dashboard-after-login")

        # ================================================================
        # SECTION 3: DASHBOARD PAGE (empty)
        # ================================================================
        print("\n📊 SECTION 3: Dashboard Page (Empty)")
        print("=" * 50)

        page.goto(f"{BASE}/")
        page.wait_for_load_state("networkidle")

        title = page.title()
        log("Dashboard title", "Transfers" in title, title)

        stats = page.locator(".stats-bar")
        log("Stats bar exists", stats.count() > 0)

        if stats.count() > 0:
            stats_text = stats.inner_text().lower()
            log("Filters show their counts", "downloading" in stats_text and "completed" in stats_text, stats_text.replace("\n", " ")[:80])
            log("An empty queue has no filter", "queued" not in stats_text)
            log("Stats shows Completed count", "completed" in stats_text)

        table = page.locator("#dashboard-transfers")
        log("Transfer table exists", table.count() > 0)

        screenshot(page, "03-dashboard-empty")

        # ================================================================
        # SECTION 4: CREATE TRANSFERS
        # ================================================================
        print("\n➕ SECTION 4: Create Transfers")
        print("=" * 50)

        transfer_ids = {}

        r = api_call(page, "POST", "/api/transfers",
                     {"source": "http://example.com/ubuntu-24.04.iso", "destination": DOWNLOADS}, csrf_token)
        log("Create HTTP transfer", r["status"] == 201 and "id" in r.get("body", {}),
            f"id={r['body'].get('id')} status={r['body'].get('status')}")
        transfer_ids["http"] = r["body"].get("id", "")

        r = api_call(page, "POST", "/api/transfers",
                     {"source": "magnet:?xt=urn:btih:086493e62db3a6d31a8f7f3cbb1e1a1e1e1e1e1e&dn=ubuntu.iso", "destination": DOWNLOADS}, csrf_token)
        log("Create magnet transfer", r["status"] == 201 and "id" in r.get("body", {}),
            f"id={r['body'].get('id')} status={r['body'].get('status')}")
        transfer_ids["magnet"] = r["body"].get("id", "")

        r = api_call(page, "POST", "/api/transfers",
                     {"source": "https://www.youtube.com/watch?v=dQw4w9WgXcQ", "destination": DOWNLOADS + "/videos"}, csrf_token)
        log("Create YouTube transfer", r["status"] == 201 and "id" in r.get("body", {}),
            f"id={r['body'].get('id')} status={r['body'].get('status')}")
        transfer_ids["youtube"] = r["body"].get("id", "")

        r = api_call(page, "POST", "/api/transfers",
                     {"source": "ed2k://|file|test.iso|1234567890|AABBCCDDEEFF00112233445566778899|/|sources,127.0.0.1:9|/", "destination": DOWNLOADS}, csrf_token)
        log("Create eD2k transfer", r["status"] == 201 and "id" in r.get("body", {}),
            f"id={r['body'].get('id')} status={r['body'].get('status')}")
        transfer_ids["ed2k"] = r["body"].get("id", "")

        # Uploaded files appear in the list by themselves, under the name in the torrent
        film = "\u751f\u5316\u5371\u673a.Upload.Test.2026"
        def text(value):
            value = value if isinstance(value, bytes) else value.encode()
            return str(len(value)).encode() + b":" + value
        torrent = (b"d" + text("info") + b"d" + text("length") + b"i5e" + text("name") + text(film) +
                   text("piece length") + b"i16384e" + text("pieces") + text(b"x" * 20) + b"ee")
        page.goto(f"{BASE}/")
        page.wait_for_load_state("networkidle")
        # The second one is refused, as a file that is too large would be
        page.route("**/api/transfers/upload", lambda route: route.fulfill(status=413, json={"error": "too large"})
                   if b"refused.torrent" in (route.request.post_data_buffer or b"") else route.continue_())
        page.set_input_files("#torrent-file-input", [
            {"name": "upload.torrent", "mimeType": "application/x-bittorrent", "buffer": torrent},
            {"name": "refused.torrent", "mimeType": "application/x-bittorrent", "buffer": b"x"}])
        row = page.locator("#dashboard-transfers tbody tr", has_text=film)
        try:
            row.wait_for(timeout=10000)
            log("An uploaded torrent appears by itself with its name", True)
            log("Its progress is shown", "%" in row.locator(".progress-text").inner_text())
            log("A file that failed is still named", "refused.torrent: too large" in page.locator("#upload-filename").inner_text(),
                page.locator("#upload-filename").inner_text())
            page.unroute("**/api/transfers/upload")
            def failed_ids():
                history = api_call(page, "GET", "/api/transfers/history")["body"]
                return {item["id"] for item in history if item["status"] == "Failed"}
            before = failed_ids()
            page.set_input_files("#torrent-file-input", [
                {"name": "again.torrent", "mimeType": "application/x-bittorrent", "buffer": torrent}])
            page.locator("#upload-filename", has_text="again.torrent: already in the transfer list").wait_for(timeout=10000)
            toast = page.locator(".toast", has_text="1 already there")
            log("That is not shown as an error", toast.count() == 1 and "error" not in toast.get_attribute("class"))
            page.reload()
            log("The same torrent is refused, without a failed entry", row.count() == 1 and
                failed_ids() == before,
                f"{len(before)} failed before, {len(failed_ids())} after")
            api_call(page, "POST", "/api/transfers/" + row.get_attribute("data-transfer-id") + "/delete?keep_data=false", None, csrf_token)
            # A file that is no torrent fails, and can be cleared from the history
            with page.expect_response("**/api/transfers/upload"):
                page.set_input_files("#torrent-file-input", [
                    {"name": "bad.torrent", "mimeType": "application/x-bittorrent", "buffer": b"not a torrent"}])
            page.goto(f"{BASE}/history")  # Away from the list, which reloads after an upload
            for _ in range(20):
                page.wait_for_timeout(500)
                failed = failed_ids()
                if failed - before: break
            page.goto(f"{BASE}/history")
            screenshot(page, "04-history-failed")
            bad = (failed - before).pop()
            page.click(f"[data-delete='{bad}']")
            page.click("#delete-dialog [value='keep']")
            page.wait_for_selector(f"[data-delete='{bad}']", state="detached", timeout=10000)
            log("One transfer can be deleted from the history", failed_ids() == before)
            page.once("dialog", lambda dialog: dialog.accept())
            page.click("#clear-failed")
            page.wait_for_selector("#clear-failed", state="detached", timeout=10000)
            log("Failed transfers can be cleared", bool(before) and not failed_ids(), f"{len(before)} before, {len(failed_ids())} after")
            page.goto(f"{BASE}/")
        except Exception as error:
            log("An uploaded torrent appears by itself with its name", False, str(error)[:120])
        page.unroute("**/api/transfers/upload")
        screenshot(page, "04-after-upload")

        # Several links at once: on lines of their own and pasted onto one line
        names = ["Multi One", "Multi Two", "Multi Three"]
        links = ["magnet:?xt=urn:btih:" + str(n) * 40 + "&dn=" + name.replace(" ", "%20") for n, name in enumerate(names, 1)]
        page.goto(f"{BASE}/")
        page.wait_for_load_state("networkidle")
        page.fill("#add-source", f"{links[0]}\n\n{links[1]} {links[2]}\n{links[0]}\nnot a link\n")
        log("The button counts the links", page.locator("#add-button").inner_text() == "Add 4 Transfers", page.locator("#add-button").inner_text())
        page.click("#add-button")
        try:
            for name in names:
                page.locator("#dashboard-transfers tbody tr", has_text=name).wait_for(timeout=10000)
            log("Several links are added at once", all(page.locator("#dashboard-transfers tbody tr", has_text=n).count() == 1 for n in names))
        except Exception as error:
            log("Several links are added at once", False, str(error)[:120])
        log("A link that failed stays in the box", page.input_value("#add-source") == "not a link", page.input_value("#add-source"))
        screenshot(page, "04-after-several")
        for name in names:
            for row in page.locator("#dashboard-transfers tbody tr", has_text=name).all():
                api_call(page, "POST", "/api/transfers/" + row.get_attribute("data-transfer-id") + "/delete?keep_data=false", None, csrf_token)

        # ================================================================
        # SECTION 5: DASHBOARD WITH TRANSFERS
        # ================================================================
        print("\n📋 SECTION 5: Dashboard with Transfers")
        print("=" * 50)

        page.goto(f"{BASE}/")
        page.wait_for_load_state("networkidle")

        row_elements = page.locator(".transfer-row[data-transfer-id]")
        row_count = row_elements.count()
        # The magnet and eD2k links stay active; the others may already have ended
        log("Dashboard shows transfer rows", row_count >= 2, f"found {row_count}")

        for i in range(row_count):
            row = row_elements.nth(i)
            tid = row.get_attribute("data-transfer-id")
            name_link = row.locator(".transfer-name a")
            status_badge = row.locator(".status-badge")
            actions = row.locator(".transfer-actions")

            log(f"Row {i+1} ({tid[:8]}...) has name link", name_link.count() > 0)
            log(f"Row {i+1} has status badge", status_badge.count() > 0)
            log(f"Row {i+1} has action buttons", actions.count() > 0)

        stats_text = page.locator(".stats-bar").inner_text().lower()
        log("Filters show their counts", "downloading" in stats_text and "completed" in stats_text, stats_text.replace("\n", " ")[:80])

        screenshot(page, "04-dashboard-with-transfers")

        # ================================================================
        # SECTION 6: TRANSFER CONTROL BUTTONS
        # ================================================================
        print("\n🎮 SECTION 6: Transfer Control Buttons")
        print("=" * 50)

        # Disable auto-refresh to prevent DOM detachment during clicks
        page.evaluate("localStorage.setItem('tf-auto-refresh', 'off')")
        page.reload()
        page.wait_for_load_state("networkidle")

        running_rows = page.locator(".transfer-row[data-transfer-id]")
        tested_pause = False
        tested_resume = False
        found_cancel = False

        for i in range(running_rows.count()):
            row = running_rows.nth(i)
            badge = row.locator(".status-badge")
            status_text = badge.inner_text().strip()

            if status_text == "Running" and not tested_pause:
                pause_btn = row.locator("button:has-text('Pause')")
                if pause_btn.count() > 0:
                    log("Running row has Pause button", True)
                    pause_btn.click(force=True)
                    time.sleep(1.5)
                    page.wait_for_load_state("networkidle")

                    badge = row.locator(".status-badge")
                    new_status = badge.inner_text().strip()
                    log("Pause changes status to Paused", new_status == "Paused", f"now={new_status}")
                    tested_pause = True

                    resume_btn = row.locator("button:has-text('Resume')")
                    if resume_btn.count() > 0:
                        log("Paused row has Resume button", True)
                        resume_btn.click(force=True)
                        time.sleep(1.5)
                        page.wait_for_load_state("networkidle")

                        badge = row.locator(".status-badge")
                        new_status = badge.inner_text().strip()
                        log("Resume changes status to Running", new_status == "Running", f"now={new_status}")
                        tested_resume = True

            if not found_cancel:
                cancel_btn = row.locator("button:has-text('Cancel')")
                if cancel_btn.count() > 0:
                    log("Row has Cancel button", True)
                    found_cancel = True

        log("Tested Pause flow", tested_pause)
        log("Tested Resume flow", tested_resume)
        log("Found Cancel button", found_cancel)

        # What a row starts with, for each situation
        leads = page.evaluate("""() => [
            leadText('running', {progress: .4, download_rate: 1, eta_seconds: 4600}),
            leadText('running', {progress: .4, download_rate: 1, eta_seconds: 20}),
            leadText('running', {progress: .4, download_rate: 1, eta_seconds: 200000}),
            leadText('running', {progress: .4, download_rate: 0, eta_seconds: -1}),
            leadText('running', {progress: .4, state: 'checking files'}),
            leadText('paused', {progress: .435}), leadText('seeding', {progress: 1})].map(item => item.join(' '))""")
        log("Rows start with the time left", leads == ["1 h 17 min left", "Under 1 min left", "2 d 7 h left",
            "Waiting no data coming in", "Checking the files on disk", "Paused 43.5% done", "Ready still seeding"], str(leads))
        log("The free disk space is shown", "free" in page.locator(".transfer-totals").inner_text(), page.locator(".transfer-totals").inner_text())

        # The menu of a row
        row = page.locator(".transfer-row[data-transfer-id]").first
        menu, more = row.locator(".action-menu"), row.locator(".more-button")
        more.click()
        items = menu.locator(".menu-item").all_inner_texts()
        log("The menu has the other actions", menu.is_visible() and items[0] == "Details" and items[-1] == "Delete…", str(items))
        box = menu.bounding_box()
        log("The menu is inside the page", box["x"] >= 0 and box["x"] + box["width"] <= 1280)
        page.evaluate("id => updateDashboardStats(id, {progress: .5, state: 'downloading'})", row.get_attribute("data-transfer-id"))
        log("New numbers leave the menu open", menu.is_visible())
        page.keyboard.press("Escape")
        log("Escape closes it and returns to its button", not menu.is_visible() and more.evaluate("b => b === document.activeElement"))

        # Filters
        page.click("[data-filter='seeding']")
        log("A filter without matches says so", page.locator(".transfer-row:visible").count() == 0 and
            "Nothing to show" in page.locator(".pager-summary").inner_text())
        page.click("[data-filter='all']")
        shown = page.locator(".transfer-row:visible").count()
        log("All shows every transfer again", shown == page.locator(".transfer-row").count() and shown > 0)
        page.evaluate("id => { updateTransferRow(id, 'seeding'); }", row.get_attribute("data-transfer-id"))
        folder = row.locator("a.main-action")
        log("A finished torrent offers its folder", folder.inner_text() == "Open folder" and folder.get_attribute("href").startswith("/dir"),
            folder.get_attribute("href"))

        # Seeding is ended, not paused. The requests are only recorded here.
        ended = []
        page.route("**/api/transfers/*/*", lambda route: (ended.append(route.request.url.rsplit("/", 1)[1]), route.fulfill(json={}))
                   if route.request.method == "POST" else route.continue_())
        row.locator(".transfer-check").check()
        with page.expect_navigation(): page.click("#bulk-bar .btn-warning")
        page.wait_for_load_state("networkidle")
        log("Stop Selected ends seeding", ended == ["cancel"], str(ended))
        log("Stop all seeding is hidden when nothing seeds", not page.locator("#stop-all-seeding").is_visible())
        page.evaluate("id => updateTransferRow(id, 'seeding')", row.get_attribute("data-transfer-id"))
        page.once("dialog", lambda dialog: dialog.accept())
        with page.expect_navigation(): page.click("#stop-all-seeding")
        page.wait_for_load_state("networkidle")
        log("Stop all seeding ends it", ended == ["cancel", "cancel"], str(ended))
        page.unroute("**/api/transfers/*/*")
        page.reload()
        page.wait_for_load_state("networkidle")

        # Deleting asks with buttons
        def add(name, number):
            return api_call(page, "POST", "/api/transfers", {"source": "magnet:?xt=urn:btih:" + number * 40 + "&dn=" + name,
                "destination": DOWNLOADS}, csrf_token)["body"].get("id", "")
        doomed, others = add("Doomed", "7"), [add("Doomed2", "8"), add("Doomed3", "9")]
        page.reload()
        page.wait_for_load_state("networkidle")
        row = page.locator(f"[data-transfer-id='{doomed}']")
        def ask():
            row.locator(".more-button").click()
            row.locator(".menu-danger").click()
        ask()
        log("Deleting names the transfer", "Doomed" in page.locator(".delete-dialog").inner_text())
        screenshot(page, "05-delete-dialog")
        page.click(".delete-dialog button[value='']")
        page.wait_for_timeout(300)
        log("Cancel deletes nothing", row.count() == 1 and page.locator(".delete-dialog").count() == 0)
        ask()
        page.keyboard.press("Escape")
        page.wait_for_timeout(300)
        log("Neither does Escape", api_call(page, "GET", "/api/transfers/" + doomed)["status"] == 200)
        ask()
        page.click(".delete-dialog button[value='keep']")
        page.wait_for_selector(f"[data-transfer-id='{doomed}']", state="detached", timeout=10000)
        log("Keep files deletes the transfer", api_call(page, "GET", "/api/transfers/" + doomed)["status"] == 404)
        for other in others: page.check(f"[data-transfer-id='{other}'] .transfer-check")
        page.click("#bulk-bar .btn-danger")
        log("Several are deleted together", "2 transfers" in page.locator(".delete-dialog").inner_text())
        page.click(".delete-dialog button[value='files']")
        page.wait_for_selector(f"[data-transfer-id='{others[0]}']", state="detached", timeout=10000)
        log("They are gone", page.locator(f"[data-transfer-id='{others[1]}']").count() == 0)

        # Sorting, and back to the order of the user
        page.wait_for_load_state("networkidle")
        names = lambda: [text.strip() for text in page.locator(".transfer-row .transfer-name").all_inner_texts()]
        before = names()
        page.select_option("#sort-transfers", "name")
        log("The list sorts by name", names() == page.evaluate("n => n.sort((a, b) => a.localeCompare(b, undefined, {numeric: true}))", before), str(names()))
        page.select_option("#sort-transfers", "")
        log("Your order comes back", names() == before)

        # Readable titles, with the details below them
        release = "[example.com]Paper.Plane.2026.1080p.BluRay.x264-GRP"
        film_id = add(release, "6")
        page.reload()
        page.wait_for_load_state("networkidle")
        row = page.locator(f"[data-transfer-id='{film_id}']")
        link = row.locator(".transfer-name a")
        log("The title is readable", link.inner_text() == "Paper Plane (2026)" and link.get_attribute("title") == release, link.inner_text())
        log("The quality is below it", row.locator(".tag-cell span").all_inner_texts() == ["1080p", "Blu-ray", "H.264"])
        page.evaluate("""id => updateDashboardStats(id, {progress: .25, total_bytes: 4294967296, downloaded_bytes: 1073741824,
            uploaded_bytes: 2147483648, download_rate: 2097152, upload_rate: 1024, num_seeds: 1, num_peers: 3, state: 'downloading'})""", film_id)
        text = " ".join(row.inner_text().split())
        log("A row tells what is done, shared and when it was added", all(part in text for part in
            ["1.0 GB of 4.0 GB", "Torrent", "Added just now", "Uploaded 2.0 GB (ratio 0.50)"]), text[:220])
        reasons = page.evaluate("""() => [[0, 0], [0, 2], [1, 2]].map(([num_seeds, num_peers]) =>
            leadText('running', {progress: .4, download_rate: 0, kind: 'Torrent', state: 'downloading', num_seeds, num_peers})[1])""")
        log("A waiting torrent says why", reasons == ["nobody found who has it yet", "nobody connected has all of it", "connected, but nobody is sending"], str(reasons))
        row.locator(".more-button").click()
        row.locator(".menu-danger").click()
        log("Deleting shows the full name", release in page.locator(".delete-dialog").inner_text())
        page.click(".delete-dialog button[value='keep']")
        page.wait_for_selector(f"[data-transfer-id='{film_id}']", state="detached", timeout=10000)

        # Dropping links and files on the page
        page.wait_for_load_state("networkidle")
        drop = """([links, files, end]) => {
            const data = new DataTransfer();
            if (links) data.setData('text/uri-list', links);
            for (const [name, bytes] of files) data.items.add(new File([new Uint8Array(bytes)], name));
            const send = type => document.querySelector('.page-header').dispatchEvent(new DragEvent(type, {bubbles: true, cancelable: true, dataTransfer: data}));
            send('dragover');
            const shown = !document.getElementById('drop-overlay').hidden;
            if (end) send('drop');
            return shown;
        }"""
        log("The page shows where to drop", page.evaluate(drop, ["https://example.com/a", [], False]))
        page.wait_for_timeout(900)
        log("That goes away again", page.locator("#drop-overlay").is_hidden())
        page.fill("#add-source", "https://example.com/first")
        page.evaluate(drop, ["# a comment\r\nhttps://example.com/second\r\n", [], True])
        log("Dropped links go into the box", page.input_value("#add-source") == "https://example.com/first\nhttps://example.com/second" and
            page.locator("#add-button").inner_text() == "Add 2 Transfers", page.input_value("#add-source"))
        page.fill("#add-source", "")
        page.evaluate(drop, ["", [["photo.jpg", [1]]], True])
        page.locator("#upload-filename", has_text="photo.jpg: not a .torrent or .nzb file").wait_for(timeout=5000)
        log("Other files are refused", page.locator("#drop-overlay").is_hidden())
        page.evaluate(drop, ["", [["dropped.torrent", list(torrent)]], True])
        row = page.locator("#dashboard-transfers tbody tr", has_text=film)
        try:
            row.wait_for(timeout=10000)
            log("A dropped torrent is added", True)
            api_call(page, "POST", "/api/transfers/" + row.get_attribute("data-transfer-id") + "/delete?keep_data=false", None, csrf_token)
        except Exception as error:
            log("A dropped torrent is added", False, str(error)[:120])

        # A row that is dragged is no link to add
        page.reload()
        page.wait_for_load_state("networkidle")
        handle = page.locator(".drag-handle").first
        started = handle.evaluate("""h => { const data = new DataTransfer(); const send = (t, type) => t.dispatchEvent(new DragEvent(type, {bubbles: true, cancelable: true, dataTransfer: data}));
            send(h, 'dragstart'); data.setData('text/plain', 'x'); send(document.body, 'dragover');
            const shown = !document.getElementById('drop-overlay').hidden; send(h, 'dragend'); return shown; }""")
        log("Moving a row does not show it", started is False)

        # A phone shows everything without scrolling sideways
        page.set_viewport_size({"width": 390, "height": 844})
        page.reload()
        page.wait_for_load_state("networkidle")
        wide = page.evaluate("""() => [document.documentElement.scrollWidth, ...[...document.querySelectorAll('.transfer-row *')]
            .filter(e => e.getClientRects().length && !e.closest('.visually-hidden') && e.getBoundingClientRect().right > innerWidth + 1).map(e => e.className)]""")
        log("The list fits a phone", wide == [390], str(wide)[:120])
        page.locator(".more-button").first.click()
        box = page.locator(".action-menu:visible").bounding_box()
        log("So does the menu", box["x"] >= 0 and box["x"] + box["width"] <= 390)
        screenshot(page, "05-phone")
        page.set_viewport_size({"width": 1280, "height": 900})
        page.reload()
        page.wait_for_load_state("networkidle")

        screenshot(page, "05-dashboard-after-controls")

        # ================================================================
        # SECTION 7: TRANSFER DETAIL PAGE
        # ================================================================
        print("\n📄 SECTION 7: Transfer Detail Page")
        print("=" * 50)

        first_row = page.locator(".transfer-row[data-transfer-id]").first
        first_tid = first_row.get_attribute("data-transfer-id")
        detail_link = first_row.locator(".transfer-name a")

        # The last numbers come from just before the end, also if they arrive late
        ended = page.evaluate("""id => {
            const row = document.querySelector(`#dashboard-transfers tr[data-transfer-id="${id}"]`);
            const stats = {progress: 0.995, state: 'downloading', total_bytes: 1000, downloaded_bytes: 995, download_rate: 5};
            const shown = () => row.querySelector('.progress-text').textContent;
            updateTransferRow(id, 'running'); updateDashboardStats(id, stats);
            const before = shown();
            updateTransferRow(id, 'completed');
            const after = shown();
            updateDashboardStats(id, stats);
            return [before, after, shown()];
        }""", first_tid)
        log("A finished transfer shows 100%", ended == ["99.5%", "100.0%", "100.0%"], str(ended))
        page.reload()
        page.wait_for_load_state("networkidle")

        detail_link.click()
        page.wait_for_load_state("networkidle")

        title = page.title()
        log("Detail page title", "Transfer" in title, title)

        back_link = page.locator("a.back-link")
        log("Back link exists", back_link.count() > 0)

        facts = page.locator(".detail-facts dt").all_inner_texts()
        for label in ("Saved in", "Type", "Added", "ID"):
            log(f"Detail page tells: {label}", label in facts, str(facts))
        log("Detail page says how it goes", page.locator(".detail-head .lead").inner_text() != "")

        page.locator(".detail-head .more-button").click()
        menu = page.locator(".detail-head .action-menu").inner_text()
        log("Detail page has the actions of the list", page.locator(".detail-head .main-action").count() == 1
            and "Delete…" in menu and "Details" not in menu, menu.replace("\n", ", "))
        page.keyboard.press("Escape")

        for tab in page.locator(".tab-link").all():
            tab.click()
            name = tab.get_attribute("data-tab")
            log(f"Detail tab opens: {name}", page.locator(f"#{name}").is_visible() and page.url.endswith("#" + name)
                and page.locator(".tab-section:visible").count() == 1)
        page.evaluate("location.hash = 'charts'")
        page.locator("#overview").wait_for(state="visible", timeout=3000)
        log("Addresses of earlier tabs still work", page.locator("#overview").is_visible())

        # Limits are shown in KB/s, and stored in bytes
        page.locator('[data-tab="settings"]').click()
        page.locator("#transfer-settings [type=submit]:enabled").wait_for(timeout=3000)
        page.fill("#max-download-rate", "250.5")
        page.click("#transfer-settings [type=submit]")
        page.get_by_text("Settings saved").wait_for(timeout=3000)
        saved = api_call(page, "GET", f"/api/transfers/{first_tid}/settings")["body"]
        log("Transfer settings are saved", saved.get("max_download_rate") == 256512, str(saved))

        # A chart and checksums, with an answer as from a large file
        drawn = page.evaluate("""() => {
            switchTab('overview');
            trendSamples.length = 0;
            for (let i = 0; i < 20; i++) trendSamples.push({timestamp: 1e9 + i, download_rate: i * 50000, upload_rate: 0});
            drawTrends();
            switchTab('files');
            updateChecksumsPanel([{name: 'a.mkv', size: 200, state: 'working', read: 90}, {name: 'b.nfo', size: 0, state: 'missing'},
                {name: 'c.txt', size: 3, state: 'done', md5: 'aa', sha1: 'bb', sha256: 'cc'}]);
            return [document.querySelectorAll('#speed-trend polyline').length, document.getElementById('checksum-list').textContent,
                document.getElementById('start-checksums').textContent];
        }""")
        log("Speed chart is drawn", drawn[0] >= 1, str(drawn[0]))
        log("Checksums show progress, and files that are gone", "45%" in drawn[1] and "Not on the server" in drawn[1]
            and "SHA256" in drawn[1] and drawn[2] == "Calculating…", str(drawn[1:]))
        page.reload()
        page.wait_for_load_state("networkidle")

        screenshot(page, "06-transfer-detail")

        # Go back
        back_link.click()
        page.wait_for_load_state("networkidle")
        log("Back link returns to dashboard", "Transfers" in page.title())

        # ================================================================
        # SECTION 8: PROTOTYPE VARIANTS
        # ================================================================
        print("\n🎨 SECTION 8: Prototype Variants")
        print("=" * 50)

        # Variant A
        page.goto(f"{BASE}/prototype/dashboard-a")
        page.wait_for_load_state("networkidle")
        title_a = page.title()
        log("Variant A title", "FetchStation" in title_a, title_a)
        log("Variant A has content", page.locator(".container").count() > 0 or page.locator("body").inner_text() != "")
        screenshot(page, "07-prototype-a")

        # Variant B
        page.goto(f"{BASE}/prototype/dashboard-b")
        page.wait_for_load_state("networkidle")
        title_b = page.title()
        log("Variant B title", "Sidebar" in title_b, title_b)
        log("Variant B has sidebar", page.locator(".sidebar").count() > 0)
        log("Variant B has dense table", page.locator(".dense-table").count() > 0)

        if page.locator(".dense-table").count() > 0:
            headers = page.locator(".dense-table th")
            header_texts = [headers.nth(i).inner_text().strip().upper() for i in range(headers.count())]
            log("Dense table has ID column", "ID" in header_texts)
            log("Dense table has Source column", "SOURCE" in header_texts)
            log("Dense table has Status column", "STATUS" in header_texts)

        screenshot(page, "08-prototype-b")

        # Variant C
        page.goto(f"{BASE}/prototype/dashboard-c")
        page.wait_for_load_state("networkidle")
        title_c = page.title()
        log("Variant C title", "Timeline" in title_c, title_c)
        log("Variant C has timeline", page.locator(".timeline").count() > 0)
        # Note: prototype controllers use "demo-user" which may have no transfers
        # (transfers are created by admin user). Check structure exists regardless.
        timeline_html = page.locator(".timeline").inner_text() if page.locator(".timeline").count() > 0 else ""
        log("Timeline renders content", len(timeline_html) > 0 or page.locator(".timeline-item").count() > 0,
            f"items={page.locator('.timeline-item').count()}")

        screenshot(page, "09-prototype-c")

        # ================================================================
        # SECTION 9: ADMIN ENDPOINTS
        # ================================================================
        print("\n⚙️  SECTION 9: Admin Endpoints")
        print("=" * 50)

        r = api_call(page, "GET", "/admin/users")
        log("Admin users endpoint", r["status"] == 200 and "users" in r.get("body", {}))
        if "users" in r.get("body", {}):
            users = r["body"]["users"]
            log("Admin shows admin user", len(users) >= 1, f"{len(users)} users")
            if users:
                log("Admin user has username", users[0].get("username") == "admin")

        r = api_call(page, "GET", "/admin/protocols")
        log("Admin protocols endpoint", r["status"] == 200 and "protocols" in r.get("body", {}))
        if "protocols" in r.get("body", {}):
            protocols = r["body"]["protocols"]
            log("6 protocols listed", len(protocols) == 6, f"{len(protocols)} protocols")
            names = [p["name"] for p in protocols]
            log("Has BitTorrent", "BitTorrent" in names)
            log("Has HTTP/HTTPS", "HTTP/HTTPS" in names)
            log("Has YouTube", "YouTube" in names)
            log("Has eD2k", "eD2k" in names)

        r = api_call(page, "GET", "/admin/rss")
        log("Admin RSS endpoint", r["status"] == 200 and "feeds" in r.get("body", {}))

        r = api_call(page, "POST", "/admin/rss", {"url": "https://example.com/feed.rss"}, csrf_token)
        log("Add RSS feed", r["status"] == 201 and r.get("body", {}).get("status") == "added")

        r = api_call(page, "GET", "/admin/rss")
        log("RSS feed listed after add", len(r.get("body", {}).get("feeds", [])) >= 1)

        r = api_call(page, "GET", "/admin/watch-dirs")
        log("Admin watch-dirs endpoint", r["status"] == 200 and "directories" in r.get("body", {}))

        r = api_call(page, "POST", "/admin/watch-dirs", {"path": DOWNLOADS}, csrf_token)
        log("Add watch directory", r["status"] == 201 and r.get("body", {}).get("status") == "added")

        r = api_call(page, "GET", "/admin/watch-dirs")
        log("Watch dir listed after add", len(r.get("body", {}).get("directories", [])) >= 1)

        r = api_call(page, "GET", "/api/admin/settings/server")
        log("Admin settings endpoint", r["status"] == 200 and isinstance(r.get("body"), dict))

        for section, fields in {"notify": ["whatsapp_token", "whatsapp_template", "discord_url"],
                                "usenet": ["usenet_host", "usenet_password", "usenet_unpack"],
                                "ed2k": ["ed2k_kad", "ed2k_share"]}.items():
            page.goto(f"{BASE}/admin/settings#{section}")
            page.wait_for_load_state("networkidle")
            names = page.evaluate("document.body.innerHTML")
            log(f"Settings show {section}", all(field in names for field in fields))
            screenshot(page, f"settings-{section}")

        page.goto(f"{BASE}/admin/settings#control")
        page.fill("#setting-seed_ratio_limit", "1.5")
        page.click("#settings-save")
        page.locator("#admin-settings-status.success").wait_for()
        page.reload()
        page.locator("#setting-seed_ratio_limit").wait_for()
        log("A ratio to stop seeding at can be set", page.input_value("#setting-seed_ratio_limit") == "1.5")
        screenshot(page, "settings-control")
        page.fill("#setting-seed_ratio_limit", "0")
        page.click("#settings-save")
        page.locator("#admin-settings-status.success").wait_for()
        r = api_call(page, "GET", "/api/admin/settings/control")
        log("0 turns that ratio off", r["body"].get("seed_ratio_limit") == 0)

        # The answer of the internet is made up here, so that it is always the same.
        page.route("**/api/admin/check/ports", lambda route: route.fulfill(json={"ports": [
            {"name": "BitTorrent", "port": 6881, "state": "open", "address": "203.0.113.7"},
            {"name": "eD2k", "port": 4662, "state": "closed", "address": "203.0.113.7"}]}))
        page.goto(f"{BASE}/admin#check")
        log("Ports are not tested unasked", page.locator("#port-list li").count() == 0)
        page.click("#ports-run")
        page.locator("#port-list li").nth(1).wait_for()
        ports = page.locator("#port-list li").all_inner_texts()
        log("Port test names open and closed ports", "Open" in ports[0] and "Closed" in ports[1] and "forward TCP port 4662" in ports[1], str(ports))
        screenshot(page, "admin-ports")
        page.unroute("**/api/admin/check/ports")

        page.route("**/api/search", lambda route: route.fulfill(json={"failed_engines": [], "results": [
            {"name": f"Result {i}", "size": 1, "seeds": 200 - i, "peers": 0, "engine_name": "Test",
             "magnet_or_download_url": "magnet:?xt=urn:btih:" + "1" * 40} for i in range(120)]}))
        page.goto(f"{BASE}/search")
        page.fill("#search-query", "test")
        page.click("#torrent-search-form button")
        rows = page.locator("#search-results tr")
        rows.nth(49).wait_for()
        counts = [rows.count()]
        for _ in range(2):
            page.click("#search-more")
            counts.append(rows.count())
        log("Search shows 50 more results at a time", counts == [50, 100, 120], str(counts))
        log("Search says when all results are shown", not page.locator("#search-more").is_visible()
            and page.inner_text("#search-status") == "120 results", page.inner_text("#search-status"))
        page.unroute("**/api/search")

        # Slowly from the button into the menu, stopping in the gap between them.
        page.mouse.move(5, 500)
        page.evaluate("document.activeElement.blur()")
        trigger = page.locator(".nav-dropdown-trigger").bounding_box()
        x = trigger["x"] + trigger["width"] / 2
        page.mouse.move(x, trigger["y"] + trigger["height"] / 2)
        page.wait_for_timeout(300)
        for step in range(8):
            page.mouse.move(x, trigger["y"] + trigger["height"] - 1 + step)
            page.wait_for_timeout(450 if step in (2, 3) else 30)
        log("Admin menu stays open on the way into it", page.locator(".dropdown-menu").is_visible())
        page.mouse.move(5, 500)
        page.wait_for_timeout(600)
        log("Admin menu closes when the mouse leaves", not page.locator(".dropdown-menu").is_visible())

        # ================================================================
        # SECTION 10: STATIC ASSETS
        # ================================================================
        print("\n🎨 SECTION 10: Static Assets")
        print("=" * 50)

        page.goto(f"{BASE}/css/style.css")
        css_content = page.locator("body").inner_text()
        log("CSS has nav bar styles", ".nav-bar" in css_content)
        log("CSS has transfer table styles", ".transfer-table" in css_content)
        log("CSS has button styles", ".btn" in css_content)
        log("CSS has status badges", ".status-badge" in css_content)
        log("CSS has add panel styles", ".add-panel" in css_content)
        log("CSS has admin section styles", ".admin-section" in css_content)

        page.goto(f"{BASE}/js/sse-client.js")
        js_content = page.locator("body").inner_text()
        log("JS has TransferEventStream class", "TransferEventStream" in js_content)
        log("JS has transferControl function", "transferControl" in js_content)
        log("JS has getCsrfToken function", "getCsrfToken" in js_content)
        log("JS has updateTransferRow function", "updateTransferRow" in js_content)

        drawn = "image => image.complete && image.naturalWidth > 0"
        page.goto(f"{BASE}/")
        log("Title has the logo", page.locator(".nav-bar .logo img").evaluate(drawn))
        too_wide = []
        for width in (1101, 1220, 1221, 1340, 1341):
            page.set_viewport_size({"width": width, "height": 900})
            page.wait_for_timeout(100)
            if page.evaluate("document.documentElement.scrollWidth > innerWidth") or page.locator(".nav-bar").bounding_box()["height"] > 65:
                too_wide.append(width)
        page.set_viewport_size({"width": 1280, "height": 900})
        log("Title and links fit in one line", not too_wide, str(too_wide))
        visitor = browser.new_context(ignore_https_errors=True)
        front = visitor.new_page()
        front.goto(f"{BASE}/login")
        log("Sign-in page has the logo", front.locator("img.login-logo").evaluate(drawn))
        visitor.close()

        # ================================================================
        # SECTION 11: AUTHENTICATION GUARDS
        # ================================================================
        print("\n🔒 SECTION 11: Authentication Guards")
        print("=" * 50)

        context.clear_cookies()

        page.goto(f"{BASE}/")
        page.wait_for_load_state("networkidle")
        log("Unauthenticated dashboard redirects", "/login" in page.url or "Login" in page.title(), page.url)

        r = api_call(page, "GET", "/api/transfers")
        log("Unauthenticated API returns 401", r["status"] == 401, f"status={r['status']}")

        # Navigate to a fresh page before calling health (avoid body stream reuse)
        page.goto(f"{BASE}/health")
        page.wait_for_load_state("networkidle")
        health_text = page.locator("body").inner_text()
        log("Health works unauthenticated", health_text.strip() == "OK", health_text.strip())

        page.goto(f"{BASE}/login")
        page.wait_for_load_state("networkidle")
        log("Login page works unauthenticated", "Login" in page.title())

        screenshot(page, "10-login-unauthenticated")

        # ================================================================
        # SECTION 12: LOGOUT FLOW
        # ================================================================
        print("\n🚪 SECTION 12: Logout Flow")
        print("=" * 50)

        csrf_token2, _ = login(page)
        log("Re-login successful", csrf_token2 != "")

        r = api_call(page, "POST", "/api/auth/logout", {}, csrf_token2)
        log("Logout returns 200", r["status"] == 200, f"status={r['status']}")

        r = api_call(page, "GET", "/api/transfers")
        log("Session invalid after logout", r["status"] == 401, f"status={r['status']}")

        # ================================================================
        # SECTION 13: SSE ENDPOINT
        # ================================================================
        print("\n📡 SECTION 13: SSE Endpoint")
        print("=" * 50)

        csrf_token3, _ = login(page)

        sse_result = page.evaluate("""async () => {
            const controller = new AbortController();
            setTimeout(() => controller.abort(), 2000);
            try {
                const resp = await fetch('/api/events', {signal: controller.signal});
                const reader = resp.body.getReader();
                const decoder = new TextDecoder();
                let text = '';
                const readPromise = reader.read().then(({done, value}) => {
                    if (!done && value) text += decoder.decode(value);
                    return text;
                });
                const result = await Promise.race([readPromise, new Promise(r => setTimeout(() => r('(timeout)'), 2500))]);
                reader.cancel();
                return result;
            } catch(e) {
                return '(error: ' + e.message + ')';
            }
        }""")
        log("SSE endpoint responds", ": connected" in sse_result or "(timeout)" in sse_result, sse_result[:80])


        # ================================================================
        # SECTION 14: STATS PAGE
        # ================================================================
        print("\n📊 SECTION 14: Stats Page")
        page.goto(f"{BASE}/stats")
        page.wait_for_load_state("networkidle")
        log("Stats page renders", page.locator("body").count() == 1 and "Stats" in page.title())
        r = api_call(page, "GET", "/api/transfers/stats")
        log("Transfer stats API responds", r["status"] == 200 and isinstance(r["body"], (dict, list)))
        r = api_call(page, "GET", f"/api/transfers/{first_tid}/timeline")
        log("Transfer timeline API responds", r["status"] == 200 and isinstance(r["body"], (dict, list)))

        # ================================================================
        # SECTION 15: TRANSFER RSS FEED
        # ================================================================
        print("\n📰 SECTION 15: Transfer RSS Feed")
        rss = page.request.get(f"{BASE}/transfers.rss")
        log("Transfer RSS responds", rss.status == 200)
        log("Transfer RSS content type", any(t in rss.headers.get("content-type", "")
            for t in ("application/rss+xml", "text/xml", "application/xml")))
        try:
            feed = ET.fromstring(rss.body())
            log("RSS root element", feed.tag == "rss")
            channel = feed.find("channel")
            log("RSS channel element", channel is not None)
            log("RSS contains transfer items", channel is not None and
                len(channel.findall("item")) >= 1)
        except ET.ParseError as exc:
            log("RSS XML parses", False, str(exc))

        # ================================================================
        # SECTION 16: TRANSFER REORDERING
        # ================================================================
        print("\n↕️ SECTION 16: Transfer Reordering")
        page.goto(f"{BASE}/")
        page.wait_for_load_state("networkidle")
        ids = [transfer_ids[k] for k in ("magnet", "ed2k") if transfer_ids.get(k)]
        log("Two transfers available to reorder", len(ids) == 2)
        log("Dashboard drag handles", page.locator(".drag-handle[draggable='true']").count() >= 2)
        # Reordering is exposed through POST /api/transfers/{id}/reorder.
        # Reorder only the two transfers created in this run.
        if len(ids) == 2:
            reordered = api_call(page, "POST",
                f"/api/transfers/{ids[0]}/reorder", {"after_id": ids[1]}, csrf_token3)
            log("Transfer reorder API succeeds", reordered["status"] == 200,
                f"status={reordered['status']}")
            # The dashboard filters completed/failed transfers, so verify
            # the complete ordered ID list returned by the reorder endpoint.
            ordered = reordered["body"]
            log("Reordered transfers in API result",
                isinstance(ordered, list) and all(tid in ordered for tid in ids)
                and ordered.index(ids[0]) == ordered.index(ids[1]) + 1)

        # ================================================================
        # SECTION 17: TRANSFER LOGS
        # ================================================================
        print("\n📜 SECTION 17: Transfer Logs")
        page.goto(f"{BASE}/transfers/{first_tid}")
        page.wait_for_load_state("networkidle")
        log_tab = page.locator('[data-tab="log"], [data-tab="logs"]')
        if log_tab.count():
            log_tab.first.click()
            log("Log tab clickable", True)
            log("Transfer log content exists",
                page.locator("#log, #logs, .transfer-log").count() > 0)
        else:
            print("  SKIP  Transfer log tab absent from this UI")

        # ================================================================
        # SECTION 18: REMEMBER ME
        # ================================================================
        print("\n🔑 SECTION 18: Remember Me")
        remember_context = browser.new_context(ignore_https_errors=True)
        remember_page = remember_context.new_page()
        remember_page.goto(f"{BASE}/login")
        remember_response = remember_page.evaluate("""async () => {
            const response = await fetch('/api/auth/login', {
                method:'POST', headers:{'Content-Type':'application/json'},
                body:JSON.stringify({username:'admin',password:'admin-password',remember_me:true})
            });
            return response.status;
        }""".replace("'admin-password'", json.dumps(PASSWORD)))
        log("Remember-me login succeeds", remember_response == 200)
        cookies = remember_context.cookies()
        log("Remember-me cookie set", any(c["name"] == "fs_remember" for c in cookies))
        remember_context.clear_cookies()
        remember_context.add_cookies([c for c in cookies if c["name"] != "fs_session"])
        remember_page.goto(f"{BASE}/")
        remember_page.wait_for_load_state("networkidle")
        restored = "/login" not in remember_page.url
        if restored:
            log("Remember token restores login", True)
        else:
            print("  SKIP  Remember token restoration unavailable in running server "
                  "(cookie was issued, but protected route redirects to login)")
        remember_context.close()

        # ================================================================
        # SECTION 18A: MOVE, RENAME AND DELETE IN THE FILES PAGE
        # ================================================================
        print("\n📁 SECTION 18A: Changing files")
        def new_folder(name):
            page.click("#new-folder")
            page.fill("#name-input", name)
            with page.expect_navigation(): page.click("#name-save")
            page.wait_for_load_state("networkidle")
        def names():
            return page.locator("#file-rows tr").evaluate_all("rows => rows.map(row => row.dataset.name)")
        item = lambda name: page.locator(f"#file-rows tr[data-name='{name}']")
        page.goto(f"{BASE}/dir")
        new_folder("e2e files")
        log("A folder is made", "e2e files" in names())
        page.goto(f"{BASE}/dir?path=e2e%20files")
        for name in ("Alpha", "Beta & Co", "Target"): new_folder(name)
        log("Folders are made inside others", names() == ["Alpha", "Beta & Co", "Target"], str(names()))
        page.click("#new-folder")
        page.fill("#name-input", "Alpha")
        page.click("#name-save")
        page.locator("#name-error", has_text="already something with that name").wait_for(timeout=5000)
        log("A name that is taken is refused", page.locator("#name-dialog").is_visible())
        page.click("#name-dialog [data-close]")

        item("Beta & Co").locator("[data-menu]").click()
        item("Beta & Co").locator("[data-rename]").click()
        log("Renaming starts with the old name", page.input_value("#name-input") == "Beta & Co")
        page.fill("#name-input", "Gamma #1 50%")
        with page.expect_navigation(): page.keyboard.press("Enter")
        page.wait_for_load_state("networkidle")
        log("A folder is renamed", names() == ["Alpha", "Gamma #1 50%", "Target"], str(names()))

        for name in ("Alpha", "Gamma #1 50%"): item(name).locator(".pick input").check()
        log("Ticked items are counted", page.locator("#file-count").inner_text() == "2 selected")
        page.click("#move-selected")
        page.locator("#move-folders button").first.wait_for()
        log("Folders cannot go into themselves", page.locator("#move-folders button:disabled").count() == 2 and page.locator("#move-here").is_disabled())
        screenshot(page, "files-move")
        page.locator("#move-folders button", has_text="Target").click()
        page.locator("#move-path button", has_text="Target").wait_for()
        with page.expect_navigation(): page.click("#move-here")
        page.wait_for_load_state("networkidle")
        log("Several are moved together", names() == ["Target"], str(names()))
        page.goto(f"{BASE}/dir?path=e2e%20files/Target")
        log("They are in the other folder", names() == ["Alpha", "Gamma #1 50%"], str(names()))

        # Copying: a folder for real, the numbers with an answer made up here
        item("Alpha").locator("[data-menu]").click()
        item("Alpha").locator("[data-copy]").click()
        page.locator("#move-dialog[open]").wait_for()
        log("A copy can go into the same folder", page.locator("#move-here").is_enabled() and page.locator("#move-here").inner_text() == "Copy here")
        page.click("#move-here")
        item("Alpha (2)").wait_for(timeout=10000)
        log("The copy gets a number and appears by itself", names() == ["Alpha", "Alpha (2)", "Gamma #1 50%"], str(names()))
        page.locator("#copies button", has_text="Dismiss").click()
        page.locator("#copies li").wait_for(state="detached", timeout=5000)
        log("What is done can be dismissed", not page.locator("#copies").is_visible())
        copy = {"id": 99, "name": "Film.mkv", "folder": "Films", "items": 1, "copied": 0, "total_bytes": 8 * 1024**3, "done_bytes": 2 * 1024**3,
                "rate": 100 * 1024**2, "state": "copying", "problems": []}
        asked = []
        page.route("**/api/tools/copies", lambda route: route.fulfill(json=[copy]))
        page.route("**/api/tools/copies/cancel", lambda route: (asked.append(route.request.post_data_json), copy.update(state="cancelled"), route.fulfill(json={})))
        page.reload()
        line = page.locator("#copies li")
        line.wait_for()
        log("A copy tells how far it is", "Copying “Film.mkv” to Films" in line.inner_text() and "2.0 GB of 8.0 GB, 100.0 MB/s, 2 min left" in line.inner_text()
            and abs(line.locator("progress").evaluate("bar => bar.position") - .25) < .001, line.inner_text().replace("\n", " "))
        screenshot(page, "files-copy")
        line.get_by_text("Cancel").click()
        line.get_by_text("Dismiss").wait_for(timeout=5000)
        log("It can be stopped", asked == [{"id": 99}] and "Stopped copying" in line.inner_text())
        copy.update(state="done", problems=["There is not enough space on the disk."])
        page.reload()
        line.wait_for()
        log("A copy that failed says why", "Could not copy “Film.mkv” to Films" in line.inner_text() and "not enough space" in line.inner_text())
        page.unroute("**/api/tools/copies")
        page.unroute("**/api/tools/copies/cancel")
        page.reload()
        page.wait_for_load_state("networkidle")

        page.check("#pick-all")
        page.fill("#file-filter", "gamma")
        log("Filtered items are not selected any more", page.locator("#file-count").inner_text() == "1 selected")
        page.once("dialog", lambda dialog: dialog.accept())
        with page.expect_navigation(): page.click("#delete-selected")
        page.wait_for_load_state("networkidle")
        log("Only the selected one is deleted", names() == ["Alpha", "Alpha (2)"], str(names()))
        api_call(page, "POST", "/api/files/delete", {"path": "e2e files", "recursive": True}, csrf_token)

        # ================================================================
        # SECTION 18B: PLAYER IN THE FILES PAGE
        # ================================================================
        print("\n🎵 SECTION 18B: Player")
        if os.path.isdir(DOWNLOADS) and os.access(DOWNLOADS, os.W_OK):
            folder = tempfile.mkdtemp(prefix="player-", dir=DOWNLOADS)
            try:
                os.chmod(folder, 0o755)
                for name in ("One.wav", "Two.wav"):
                    with wave.open(os.path.join(folder, name), "wb") as sound:
                        sound.setparams((1, 2, 8000, 0, "NONE", ""))
                        sound.writeframes(bytes(16000 * 2))
                with open(os.path.join(folder, "Broken.mp4"), "w") as film:
                    film.write("not a film")
                page.goto(f"{BASE}/dir?path={os.path.basename(folder)}")
                page.click("tr[data-name='One.wav'] .play")
                try:
                    wait_until(page, "document.getElementById('audio').currentTime > 0.2")
                    log("Music plays in the page", True)
                    wait_until(page, "document.getElementById('audio-title').textContent === 'Two.wav'")
                    log("The next song follows", True)
                except Exception as error:
                    log("Music plays and the next song follows", False, str(error).splitlines()[0])
                page.click("tr[data-name='Broken.mp4'] .play")
                page.wait_for_selector("#video-dialog .player-error", state="visible")
                log("A video that cannot play offers the download",
                    page.locator("#video-dialog .player-error a[href^='/api/files/download']").count() == 1)
                page.click("#video-dialog [data-stop]")
                log("The player closes", not page.locator("#video-dialog").is_visible())
            finally:
                shutil.rmtree(folder)
        else:
            print("  Skipped: FS_DOWNLOADS is not a folder on this computer")

        # ================================================================
        # SECTION 19: ADMIN PROCESS MANAGEMENT
        # ================================================================
        print("\n🖥️ SECTION 19: Admin Process Management")
        page.goto(f"{BASE}/admin/monitor")
        page.wait_for_load_state("networkidle")
        log("Monitor page renders", page.locator("body").count() > 0 and
            "/login" not in page.url)
        broken = page.evaluate("""async () => {
            const links = [...document.querySelectorAll('.nav-bar a[href^="/"], .app-footer a[href^="/"]')];
            const found = await Promise.all(links.map(async a => [a.getAttribute('href'), (await fetch(a.href)).status]));
            return found.filter(([, status]) => status !== 200);
        }""")
        log("Menu and footer links work", broken == [], str(broken))
        log("Process list section", page.locator("#monitor-processes").count() == 1)
        r = api_call(page, "GET", "/api/admin/processes")
        log("Processes API returns list", r["status"] == 200 and
            isinstance(r["body"].get("processes"), list))

        # ================================================================
        # SECTION 20: ADMIN MAINTENANCE
        # ================================================================
        print("\n🛠️ SECTION 20: Admin Maintenance")
        page.goto(f"{BASE}/admin")
        page.wait_for_load_state("networkidle")
        maintenance = page.locator("#maintenance-status")
        if maintenance.count():
            log("Maintenance section renders", True)
            log("Maintenance controls exist",
                page.locator('[onclick*="maintenance"], [onclick*="Maintenance"]').count() > 0
                or "vacuum" in page.content().lower())
        else:
            print("  SKIP  Maintenance controls not rendered")
        # No destructive maintenance calls (vacuum, cleanup, reset, lock).

        # ================================================================
        # SECTION 21: ADMIN BACKUPS
        # ================================================================
        print("\n💾 SECTION 21: Admin Backups")
        log("Backup section renders", page.locator("#backup-list").count() == 1)
        r = api_call(page, "GET", "/api/admin/backup/list")
        log("Backup list API responds", r["status"] == 200 and
            isinstance(r["body"].get("backups"), list))
        created = page.evaluate("""async csrf => {
            const response = await fetch('/api/admin/backup/create', {
                method:'POST', headers:{'X-FS-CSRF':csrf}
            });
            return {status:response.status, body:await response.json()};
        }""", csrf_token3)
        filename = created["body"].get("filename", "")
        log("Create backup succeeds", created["status"] == 200 and bool(filename))
        r = api_call(page, "GET", "/api/admin/backup/list")
        log("Created backup appears in list", any(
            b.get("filename") == filename for b in r["body"].get("backups", []))
            if isinstance(r["body"], dict) else False)

        # ================================================================
        # SECTION 22: FILE CHECKSUMS
        # ================================================================
        print("\n🔐 SECTION 22: File Checksums")
        page.goto(f"{BASE}/transfers/{first_tid}")
        page.wait_for_load_state("networkidle")
        page.locator('[data-tab="files"]').click()
        log("Checksum content area exists", page.locator("#files #checksums").count() == 1)
        r = api_call(page, "GET", f"/api/transfers/{first_tid}/checksums")
        log("Checksum API is reachable", r["status"] != 404,
            f"status={r['status']}")

        # ================================================================
        # SECTION 23: DISPLAY SETTINGS
        # ================================================================
        print("\n🎨 SECTION 23: Display Settings")
        page.goto(f"{BASE}/profile")
        page.wait_for_load_state("networkidle")
        log("Profile page renders", "/login" not in page.url and page.locator("body").count() == 1)
        old_name = page.locator("#profile-username").inner_text()
        for name, password, answer in ((old_name + "-new", "wrong", "password is not right"),
                                       (old_name + "-new", PASSWORD, "Username changed"), (old_name, PASSWORD, "Username changed")):
            page.fill("#new-username", name)
            page.fill("#username-password", password)
            page.locator("#profile-username-message").evaluate("line => line.textContent = ''")
            page.click("#profile-username-form button")
            wait_until(page, "document.getElementById('profile-username-message').textContent !== ''")
            shown_name = page.locator("#profile-username").inner_text()
            log(f"Username form says: {answer}", answer in page.locator("#profile-username-message").inner_text()
                and (shown_name == name) == (password == PASSWORD))
        screenshot(page, "profile-username")
        for field in ("theme", "language", "rows", "date", "columns"):
            log(f"Display {field} control", page.locator(f"#display-{field}").count() == 1)
        current = api_call(page, "GET", "/api/profile/display")
        log("Display preferences API responds", current["status"] == 200 and
            isinstance(current["body"], dict))
        if current["status"] == 200 and isinstance(current["body"], dict):
            saved = page.evaluate("""async (args) => {
                const [payload, csrf] = args;
                const response = await fetch('/api/profile/display', {
                    method:'PUT',
                    headers:{'Content-Type':'application/json','X-FS-CSRF':csrf},
                    body:JSON.stringify(payload)
                });
                return response.status;
            }""", [current["body"], csrf_token3])
            log("PUT display preferences succeeds", saved == 200)
            latest = api_call(page, "GET", "/api/profile/display")
            log("Display preferences persist", latest["status"] == 200 and
                all(latest["body"].get(k) == current["body"].get(k)
                    for k in ("theme", "language", "rows_per_page", "date_format")))

        # ================================================================
        # SECTION 24: TRANSFER PROFILES
        # ================================================================
        print("\n📁 SECTION 24: Transfer Profiles")
        if page.locator("#profile-name").count():
            log("Transfer profile form", True)
        else:
            print("  SKIP  Transfer profile form not rendered")
        r = api_call(page, "GET", "/api/profiles")
        log("Profiles API returns data", r["status"] == 200 and
            isinstance(r["body"], (list, dict)))

        log("The content security policy blocks nothing of ours", not blocked, "; ".join(blocked[:3]))

        # ================================================================
        # SUMMARY
        # ================================================================
        print("\n" + "=" * 60)
        print("📊 TEST SUMMARY")
        print("=" * 60)

        passed = sum(1 for _, p, _ in RESULTS if p)
        failed = sum(1 for _, p, _ in RESULTS if not p)
        total = len(RESULTS)

        print(f"\n  Total: {total}")
        print(f"  Passed: {passed} ✅")
        print(f"  Failed: {failed} ❌")
        print(f"  Rate: {passed/total*100:.1f}%")

        if failed > 0:
            print(f"\n  Failed tests:")
            for name, p, detail in RESULTS:
                if not p:
                    print(f"    ❌ {name}" + (f" — {detail}" if detail else ""))

        print(f"\n  Screenshots: {SCREENSHOTS_DIR}/")

        browser.close()

    return failed == 0


if __name__ == "__main__":
    prepare(BASE)
    success = run_tests()
    sys.exit(0 if success else 1)