from pathlib import Path
from playwright.sync_api import sync_playwright
from sign_in import PASSWORD, prepare
import json
import os
import re

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / 'cpp/build/theme-snapshots'
OUT.mkdir(parents=True, exist_ok=True)
BASE = os.environ.get('FS_SNAPSHOT_BASE', 'https://localhost:8443')
prepare(BASE)
results = []

with sync_playwright() as playwright:
    browser = playwright.chromium.launch(headless=True)
    tasks = [
        *[(name, theme, 1440, 'light')
          for name in ['login', 'dashboard', 'transfer-detail', 'admin', 'profile']
          for theme in ['light', 'dark']],
        ('dashboard', 'auto', 1440, 'dark'),
        ('dashboard', 'auto', 1440, 'light'),
        *[(name, theme, 768, 'light')
          for name in ['login', 'dashboard']
          for theme in ['light', 'dark']],
    ]
    for name, theme, width, scheme in tasks:
        filename = f'{name}-{theme}' + (f'-{scheme}' if theme == 'auto' else '') + f'-{width}.png'
        try:
            context = browser.new_context(
                ignore_https_errors=True,
                viewport={'width': width, 'height': 900},
                device_scale_factor=1,
                color_scheme=scheme,
            )
            context.add_init_script(f"""(() => {{
                localStorage.setItem('tf-theme', {json.dumps(theme)});
                localStorage.setItem('tf-auto-refresh', 'off');
            }})();""")
            page = context.new_page()
            response = page.goto(BASE + '/login', wait_until='domcontentloaded')
            if response.status != 200:
                raise RuntimeError(f'login status {response.status}')
            if name != 'login':
                login_result = page.evaluate("""async () => {
                    const r = await fetch('/api/auth/login', {
                        method: 'POST',
                        headers: {'Content-Type':'application/json'},
                        body: JSON.stringify({username:'admin',password:'admin-password'})
                    });
                    return {status:r.status, body:await r.json()};
                }""".replace("'admin-password'", json.dumps(PASSWORD)))
                if login_result['status'] != 200:
                    raise RuntimeError(f'admin login failed: {login_result}')
                routes = {'dashboard': '/', 'admin': '/admin', 'profile': '/profile'}
                route = routes.get(name)
                if name == 'transfer-detail':
                    dashboard = page.goto(BASE + '/', wait_until='domcontentloaded')
                    selectors = page.locator('a[href^="/transfers/"]')
                    if selectors.count():
                        route = selectors.first.get_attribute('href')
                    else:
                        csrf = page.locator('meta[name="csrf-token"]').get_attribute('content') or ''
                        created = page.evaluate("""async csrf => {
                            const r = await fetch('/api/transfers', {
                                method:'POST',
                                headers:{'Content-Type':'application/json','X-FS-CSRF':csrf},
                                body:JSON.stringify({
                                    source:'https://example.com/fetchstation-theme-preview.iso',
                                    destination:'/downloads'
                                })
                            });
                            return {status:r.status, body:await r.json()};
                        }""", csrf)
                        if created['status'] != 201 or not created['body'].get('id'):
                            raise RuntimeError(f'cannot create detail transfer: {created}')
                        route = '/transfers/' + str(created['body']['id'])
                response = page.goto(BASE + route, wait_until='domcontentloaded')
                if response.status != 200:
                    raise RuntimeError(f'{route} HTTP {response.status}')
            page.wait_for_timeout(400)
            if page.locator('body').count() == 0 or len(page.locator('body').inner_text().strip()) < 30:
                raise RuntimeError('blank or near-empty page')
            actual_theme = page.locator('body').get_attribute('class') or ''
            if 'theme-' + theme not in actual_theme:
                raise RuntimeError(f'theme mismatch: expected {theme}, got {actual_theme}')
            filename_path = OUT / filename
            page.screenshot(path=str(filename_path), full_page=True)
            size = filename_path.stat().st_size
            if size < 5000:
                raise RuntimeError(f'suspicious screenshot size {size}')
            message = f'OK {filename} {size} bytes HTTP 200 body={actual_theme!r}'
            results.append(message)
            print(message, flush=True)
            context.close()
        except Exception as exc:
            message = f'FAIL {filename}: {type(exc).__name__}: {exc}'
            results.append(message)
            print(message, flush=True)
            try:
                context.close()
            except Exception:
                pass
    browser.close()

(OUT / 'capture-results.txt').write_text('\n'.join(results) + '\n')
if any(line.startswith('FAIL') for line in results):
    raise SystemExit(1)
