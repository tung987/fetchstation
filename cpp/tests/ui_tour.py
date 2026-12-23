#!/usr/bin/env python3
"""
FetchStation UI Tour — exercises every function and flow,
capturing a screenshot at each step for visual review.
"""

import json
import os
import sys
import time
from playwright.sync_api import sync_playwright
from sign_in import PASSWORD, prepare

BASE = os.environ.get("FS_BASE_URL", "https://localhost:8443")
DOWNLOADS = os.environ.get("FS_DOWNLOADS", "/downloads")
SCREENSHOTS = "/tmp/tf-ui-tour"
os.makedirs(SCREENSHOTS, exist_ok=True)

STEP = 0

def shot(page, name):
    global STEP
    STEP += 1
    path = f"{SCREENSHOTS}/{STEP:02d}-{name}.png"
    page.screenshot(path=path, full_page=True)
    print(f"  📸 {STEP:02d}  {name}")
    return path

def log(msg):
    print(f"  ℹ️   {msg}")

def run():
    with sync_playwright() as p:
        browser = p.chromium.launch(headless=True)
        page = browser.new_page(ignore_https_errors=True, viewport={"width": 1280, "height": 900})

        # ============================================================
        print("\n" + "=" * 60)
        print("  1. LOGIN PAGE")
        print("=" * 60)
        # ============================================================

        page.goto(f"{BASE}/login")
        page.wait_for_load_state("networkidle")
        shot(page, "login-page")

        # Fill in credentials
        page.fill("#username", "admin")
        page.fill("#password", PASSWORD)
        shot(page, "login-filled")

        # Submit via JS fetch (the form handler does this)
        result = page.evaluate("""async () => {
            const resp = await fetch('/api/auth/login', {
                method: 'POST',
                headers: {'Content-Type': 'application/json'},
                body: JSON.stringify({username: 'admin', password: 'admin-password'})
            });
            return {status: resp.status, body: await resp.json()};
        }""".replace("'admin-password'", json.dumps(PASSWORD)))
        log(f"Login response: status={result['status']} csrf={result['body'].get('csrf_token','')[:20]}...")

        # ============================================================
        print("\n" + "=" * 60)
        print("  2. DASHBOARD (after login)")
        print("=" * 60)
        # ============================================================

        page.goto(f"{BASE}/")
        page.wait_for_load_state("networkidle")
        shot(page, "dashboard-empty")
        log(f"Title: {page.title()}")

        # Check nav bar elements
        nav = page.locator(".nav-bar")
        log(f"Nav bar exists: {nav.count() > 0}")
        logo = page.locator(".nav-bar .logo")
        log(f"Logo text: {logo.inner_text() if logo.count() > 0 else 'N/A'}")
        active = page.locator(".nav-bar a.active")
        log(f"Active nav link: {active.inner_text() if active.count() > 0 else 'N/A'}")
        sse_dot = page.locator(".sse-dot")
        log(f"SSE dot class: {sse_dot.get_attribute('class') if sse_dot.count() > 0 else 'N/A'}")
        nav_user = page.locator(".nav-user")
        log(f"Nav user: {nav_user.inner_text() if nav_user.count() > 0 else 'N/A'}")

        # Check add panel
        add_panel = page.locator(".add-panel")
        log(f"Add panel exists: {add_panel.count() > 0}")
        add_source = page.locator("#add-source")
        log(f"Source input placeholder: {add_source.get_attribute('placeholder')}")
        add_dest = page.locator("#add-destination")
        log(f"Dest input value: {add_dest.input_value()}")

        # Check stats bar
        stats = page.locator(".stats-bar")
        if stats.count() > 0:
            log(f"Stats bar text: {stats.inner_text()}")

        # ============================================================
        print("\n" + "=" * 60)
        print("  3. ADD TRANSFER — HTTP URL")
        print("=" * 60)
        # ============================================================

        page.fill("#add-source", "http://example.com/ubuntu-24.04.iso")
        page.fill("#add-destination", DOWNLOADS + "/iso")
        shot(page, "add-form-filled")

        # Click Add Transfer button
        page.click("button:has-text('Add Transfer')")
        time.sleep(2)
        page.wait_for_load_state("networkidle")
        shot(page, "after-add-http")

        # Check toast
        toast = page.locator("#add-toast")
        if toast.count() > 0:
            toast_class = toast.get_attribute("class") or ""
            toast_text = toast.inner_text()
            log(f"Toast: class='{toast_class}' text='{toast_text}'")

        # ============================================================
        print("\n" + "=" * 60)
        print("  4. ADD TRANSFER — MAGNET LINK")
        print("=" * 60)
        # ============================================================

        page.fill("#add-source", "magnet:?xt=urn:btih:0864akej2bn3k6dp2q7h5v9r4w1x3y6z&dn=ubuntu-24.04.iso")
        page.fill("#add-destination", DOWNLOADS + "/torrents")
        page.click("button:has-text('Add Transfer')")
        time.sleep(2)
        page.wait_for_load_state("networkidle")
        shot(page, "after-add-magnet")

        # ============================================================
        print("\n" + "=" * 60)
        print("  5. ADD TRANSFER — YOUTUBE URL")
        print("=" * 60)
        # ============================================================

        page.fill("#add-source", "https://www.youtube.com/watch?v=dQw4w9WgXcQ")
        page.fill("#add-destination", DOWNLOADS + "/videos")
        page.click("button:has-text('Add Transfer')")
        time.sleep(2)
        page.wait_for_load_state("networkidle")
        shot(page, "after-add-youtube")

        # ============================================================
        print("\n" + "=" * 60)
        print("  6. ADD TRANSFER — ED2K LINK")
        print("=" * 60)
        # ============================================================

        page.fill("#add-source", "ed2k://|file|ubuntu-24.04-desktop-amd64.iso|1234567890|AABBCCDDEEFF00112233445566778899|/")
        page.fill("#add-destination", DOWNLOADS + "/ed2k")
        page.click("button:has-text('Add Transfer')")
        time.sleep(2)
        page.wait_for_load_state("networkidle")
        shot(page, "after-add-ed2k")

        # ============================================================
        print("\n" + "=" * 60)
        print("  7. DASHBOARD WITH ALL TRANSFERS")
        print("=" * 60)
        # ============================================================

        page.goto(f"{BASE}/")
        page.wait_for_load_state("networkidle")
        shot(page, "dashboard-all-transfers")

        rows = page.locator(".transfer-row")
        log(f"Transfer rows: {rows.count()}")

        # Check each row's status badge
        for i in range(min(rows.count(), 10)):
            row = rows.nth(i)
            tid = row.get_attribute("data-transfer-id") or "?"
            badge = row.locator(".status-badge")
            status = badge.inner_text().strip() if badge.count() > 0 else "?"
            name_link = row.locator(".transfer-name a")
            name = name_link.inner_text()[:50] if name_link.count() > 0 else "?"
            actions = row.locator(".transfer-actions .btn")
            btn_count = actions.count()
            log(f"  Row {i+1}: id={tid[:12]}... status={status} name={name}... buttons={btn_count}")

        # ============================================================
        print("\n" + "=" * 60)
        print("  8. TRANSFER CONTROL — PAUSE")
        print("=" * 60)
        # ============================================================

        # Find a Running row and click Pause
        running_rows = page.locator(".transfer-row:has(.status-badge.status-running)")
        if running_rows.count() > 0:
            first_running = running_rows.first
            tid = first_running.get_attribute("data-transfer-id")
            log(f"Pausing transfer: {tid[:12]}...")

            pause_btn = first_running.locator("button:has-text('Pause')")
            if pause_btn.count() > 0:
                pause_btn.click()
                time.sleep(2)
                page.wait_for_load_state("networkidle")
                shot(page, "after-pause")

                # Check status changed
                badge = first_running.locator(".status-badge")
                new_status = badge.inner_text().strip() if badge.count() > 0 else "?"
                log(f"Status after pause: {new_status}")

                # ============================================================
                print("\n" + "=" * 60)
                print("  9. TRANSFER CONTROL — RESUME")
                print("=" * 60)
                # ============================================================

                resume_btn = first_running.locator("button:has-text('Resume')")
                if resume_btn.count() > 0:
                    resume_btn.click()
                    time.sleep(2)
                    page.wait_for_load_state("networkidle")
                    shot(page, "after-resume")

                    badge = first_running.locator(".status-badge")
                    new_status = badge.inner_text().strip() if badge.count() > 0 else "?"
                    log(f"Status after resume: {new_status}")
                else:
                    log("No Resume button found")
            else:
                log("No Pause button found on running row")
        else:
            log("No running transfers found — trying any row with actions")
            any_row = page.locator(".transfer-row").first
            if any_row.count() > 0:
                shot(page, "dashboard-for-controls")

        # ============================================================
        print("\n" + "=" * 60)
        print("  10. TRANSFER DETAIL PAGE")
        print("=" * 60)
        # ============================================================

        # Click first transfer name link
        first_link = page.locator(".transfer-name a").first
        if first_link.count() > 0:
            tid = first_link.get_attribute("href")
            log(f"Clicking detail link: {tid}")
            first_link.click()
            page.wait_for_load_state("networkidle")
            shot(page, "transfer-detail")

            # Check detail elements
            back_link = page.locator("a.back-link")
            log(f"Back link: {back_link.count() > 0} text='{back_link.inner_text() if back_link.count() > 0 else ''}'")

            detail_card = page.locator(".detail-card")
            log(f"Detail card exists: {detail_card.count() > 0}")

            detail_table = page.locator(".detail-table")
            if detail_table.count() > 0:
                rows_dt = detail_table.locator("tr")
                log(f"Detail table rows: {rows_dt.count()}")
                labels = detail_table.locator(".label")
                for i in range(labels.count()):
                    label_text = labels.nth(i).inner_text()
                    value_td = labels.nth(i).locator("xpath=following-sibling::td[1]")
                    value_text = value_td.inner_text()[:60] if value_td.count() > 0 else ""
                    log(f"  {label_text}: {value_text}")

            # Check action buttons on detail page
            detail_btns = page.locator(".detail-card .btn")
            log(f"Detail page buttons: {detail_btns.count()}")
            for i in range(detail_btns.count()):
                log(f"  Button {i+1}: {detail_btns.nth(i).inner_text()}")

            # Go back
            back_link.click()
            page.wait_for_load_state("networkidle")
            log(f"Back to: {page.title()}")

        # ============================================================
        print("\n" + "=" * 60)
        print("  11. ADMIN PAGE")
        print("=" * 60)
        # ============================================================

        page.goto(f"{BASE}/admin")
        page.wait_for_load_state("networkidle")
        shot(page, "admin-page")

        # Check admin sections
        sections = page.locator(".settings-panel")
        log(f"Admin sections: {sections.count()}")
        for i in range(sections.count()):
            h2 = sections.nth(i).locator("h2")
            title = h2.inner_text() if h2.count() > 0 else "?"
            log(f"  Section {i+1}: {title}")

        # Users table
        users_table = page.locator("#user-list")
        if users_table.count() > 0:
            user_rows = users_table.locator("li")
            log(f"User rows: {user_rows.count()}")
            for i in range(user_rows.count()):
                cells = user_rows.nth(i).locator(".admin-item strong, .badge")
                username = cells.nth(0).inner_text() if cells.count() > 0 else "?"
                role = cells.nth(1).inner_text() if cells.count() > 1 else "?"
                log(f"  User: {username} ({role})")

        # Protocols
        proto_items = page.locator("#panel-protocols li")
        log(f"Protocol items: {proto_items.count()}")
        for i in range(proto_items.count()):
            log(f"  {proto_items.nth(i).inner_text()}")

        # RSS Feeds
        rss_input = page.locator("#rss-url-input")
        log(f"RSS input exists: {rss_input.count() > 0}")
        rss_add_btn = page.locator("button:has-text('Add feed')")
        log(f"RSS Add button: {rss_add_btn.count() > 0}")

        # Watch Directories
        wd_input = page.locator("#watchdir-path-input")
        log(f"WatchDir input exists: {wd_input.count() > 0}")
        wd_add_btn = page.locator("button:has-text('Add folder')")
        log(f"WatchDir Add button: {wd_add_btn.count() > 0}")

        # ============================================================
        print("\n" + "=" * 60)
        print("  12. ADMIN — ADD RSS FEED")
        print("=" * 60)
        # ============================================================

        page.click("#admin-nav a[href='#rss']")
        page.fill("#rss-url-input", "https://example.com/linux-iso.rss")
        shot(page, "admin-rss-filled")

        page.click("button:has-text('Add feed')")
        time.sleep(2)
        page.wait_for_load_state("networkidle")
        shot(page, "admin-rss-added")

        # Check RSS table now has the feed
        rss_rows = page.locator("#panel-rss .admin-list li")
        log(f"RSS rows after add: {rss_rows.count()}")

        # ============================================================
        print("\n" + "=" * 60)
        print("  13. ADMIN — ADD WATCH DIRECTORY")
        print("=" * 60)
        # ============================================================

        page.click("#admin-nav a[href='#folders']")
        page.fill("#watchdir-path-input", "/var/lib/fetchstation/watch")
        page.click("button:has-text('Add folder')")
        time.sleep(2)
        page.wait_for_load_state("networkidle")
        shot(page, "admin-watchdir-added")

        wd_rows = page.locator("#panel-folders .admin-list li")
        log(f"WatchDir rows after add: {wd_rows.count()}")

        # ============================================================
        print("\n" + "=" * 60)
        print("  14. ADMIN — DELETE RSS FEED")
        print("=" * 60)
        # ============================================================

        delete_btn = page.locator("#panel-rss button:has-text('Remove')").first
        if delete_btn.count() > 0:
            page.click("#admin-nav a[href='#rss']")
            page.once("dialog", lambda dialog: dialog.accept())
            delete_btn.click()
            time.sleep(2)
            page.wait_for_load_state("networkidle")
            shot(page, "admin-rss-deleted")
            rss_rows_after = page.locator("#panel-rss .admin-list li")
            log(f"RSS rows after delete: {rss_rows_after.count()}")

        # ============================================================
        print("\n" + "=" * 60)
        print("  15. ADMIN — DELETE WATCH DIRECTORY")
        print("=" * 60)
        # ============================================================

        delete_wd_btn = page.locator("#panel-folders button:has-text('Remove')").first
        if delete_wd_btn.count() > 0:
            page.click("#admin-nav a[href='#folders']")
            page.once("dialog", lambda dialog: dialog.accept())
            delete_wd_btn.click()
            time.sleep(2)
            page.wait_for_load_state("networkidle")
            shot(page, "admin-watchdir-deleted")

        # ============================================================
        print("\n" + "=" * 60)
        print("  16. STATIC ASSETS — CSS")
        print("=" * 60)
        # ============================================================

        page.goto(f"{BASE}/css/style.css")
        page.wait_for_load_state("networkidle")
        css_text = page.locator("body").inner_text()
        log(f"CSS length: {len(css_text)} chars")
        log(f"Has .nav-bar: {'.nav-bar' in css_text}")
        log(f"Has .transfer-table: {'.transfer-table' in css_text}")
        log(f"Has .status-badge: {'.status-badge' in css_text}")
        log(f"Has .btn-primary: {'.btn-primary' in css_text}")
        log(f"Has .add-panel: {'.add-panel' in css_text}")
        log(f"Has .admin-section: {'.admin-section' in css_text}")
        log(f"Has .sse-dot: {'.sse-dot' in css_text}")
        log(f"Has @media: {'@media' in css_text}")
        shot(page, "css-source")

        # ============================================================
        print("\n" + "=" * 60)
        print("  17. STATIC ASSETS — JS")
        print("=" * 60)
        # ============================================================

        page.goto(f"{BASE}/js/sse-client.js")
        page.wait_for_load_state("networkidle")
        js_text = page.locator("body").inner_text()
        log(f"JS length: {len(js_text)} chars")
        log(f"Has TransferEventStream: {'TransferEventStream' in js_text}")
        log(f"Has addTransfer: {'addTransfer' in js_text}")
        log(f"Has showToast: {'showToast' in js_text}")
        log(f"Has logout: {'logout' in js_text}")
        log(f"Has transferControl: {'transferControl' in js_text}")
        log(f"Has updateTransferRow: {'updateTransferRow' in js_text}")
        shot(page, "js-source")

        # ============================================================
        print("\n" + "=" * 60)
        print("  18. AUTH GUARDS — UNAUTHENTICATED ACCESS")
        print("=" * 60)
        # ============================================================

        # Clear cookies
        context = page.context
        context.clear_cookies()

        # Try dashboard without auth
        page.goto(f"{BASE}/")
        page.wait_for_load_state("networkidle")
        log(f"Unauthenticated / → URL: {page.url}")
        shot(page, "unauth-dashboard-redirect")

        # Try API without auth
        r = page.evaluate("""async () => {
            const resp = await fetch('/api/transfers');
            return {status: resp.status};
        }""")
        log(f"Unauthenticated /api/transfers → status={r['status']}")

        # Login page works unauthenticated
        page.goto(f"{BASE}/login")
        page.wait_for_load_state("networkidle")
        log(f"Login page title: {page.title()}")
        shot(page, "unauth-login-page")

        # ============================================================
        print("\n" + "=" * 60)
        print("  19. LOGOUT FLOW")
        print("=" * 60)
        # ============================================================

        # Re-login
        page.evaluate("""async () => {
            await fetch('/api/auth/login', {
                method: 'POST',
                headers: {'Content-Type': 'application/json'},
                body: JSON.stringify({username: 'admin', password: 'admin-password'})
            });
        }""".replace("'admin-password'", json.dumps(PASSWORD)))

        # Go to dashboard
        page.goto(f"{BASE}/")
        page.wait_for_load_state("networkidle")
        shot(page, "before-logout")

        # Click Logout button in nav
        logout_btn = page.locator(".nav-bar button:has-text('Logout')")
        if logout_btn.count() > 0:
            log("Clicking Logout button in nav bar")
            logout_btn.click()
            time.sleep(2)
            page.wait_for_load_state("networkidle")
            shot(page, "after-logout")
            log(f"After logout URL: {page.url}")
        else:
            log("No Logout button found in nav — using API")
            page.evaluate("""async () => {
                await fetch('/api/auth/logout', {method: 'POST'});
            }""")
            page.goto(f"{BASE}/")
            page.wait_for_load_state("networkidle")
            shot(page, "after-logout-api")
            log(f"After logout URL: {page.url}")

        # ============================================================
        print("\n" + "=" * 60)
        print("  20. SSE ENDPOINT")
        print("=" * 60)
        # ============================================================

        # Re-login for SSE test
        page.evaluate("""async () => {
            await fetch('/api/auth/login', {
                method: 'POST',
                headers: {'Content-Type': 'application/json'},
                body: JSON.stringify({username: 'admin', password: 'admin-password'})
            });
        }""".replace("'admin-password'", json.dumps(PASSWORD)))

        sse_result = page.evaluate("""async () => {
            const controller = new AbortController();
            setTimeout(() => controller.abort(), 3000);
            try {
                const resp = await fetch('/api/events', {signal: controller.signal});
                const reader = resp.body.getReader();
                const decoder = new TextDecoder();
                let text = '';
                const readPromise = reader.read().then(({done, value}) => {
                    if (!done && value) text += decoder.decode(value);
                    return text;
                });
                const result = await Promise.race([readPromise, new Promise(r => setTimeout(() => r('(timeout)'), 3500))]);
                reader.cancel();
                return result;
            } catch(e) {
                return '(error: ' + e.message + ')';
            }
        }""")
        log(f"SSE response: {sse_result[:100]}")

        # ============================================================
        print("\n" + "=" * 60)
        print("  21. HEALTH ENDPOINT")
        print("=" * 60)
        # ============================================================

        page.goto(f"{BASE}/health")
        page.wait_for_load_state("networkidle")
        health_text = page.locator("body").inner_text()
        log(f"Health response: {health_text.strip()}")
        shot(page, "health-endpoint")

        # ============================================================
        print("\n" + "=" * 60)
        print("  22. PROTOTYPE VARIANTS")
        print("=" * 60)
        # ============================================================

        for variant in ["a", "b", "c"]:
            page.goto(f"{BASE}/prototype/dashboard-{variant}")
            page.wait_for_load_state("networkidle")
            title = page.title()
            body_text = page.locator("body").inner_text()[:100]
            log(f"Variant {variant.upper()}: title='{title}' body='{body_text}...'")
            shot(page, f"prototype-{variant}")

        # ============================================================
        print("\n" + "=" * 60)
        print("  23. RESPONSIVE — MOBILE VIEWPORT")
        print("=" * 60)
        # ============================================================

        page.set_viewport_size({"width": 375, "height": 812})
        page.goto(f"{BASE}/")
        page.wait_for_load_state("networkidle")
        shot(page, "mobile-dashboard")

        page.goto(f"{BASE}/login")
        page.wait_for_load_state("networkidle")
        shot(page, "mobile-login")

        page.set_viewport_size({"width": 1280, "height": 900})

        # ============================================================
        print("\n" + "=" * 60)
        print("  SUMMARY")
        print("=" * 60)

        browser.close()

    print(f"\n  Total screenshots: {STEP}")
    print(f"  Directory: {SCREENSHOTS}/")
    print("\n  Done!")

if __name__ == "__main__":
    prepare(BASE)
    run()