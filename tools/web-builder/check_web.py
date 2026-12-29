"""Exercise a staged Radical browser VPK builder with a local game install and headless Chromium."""
import argparse
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import threading
import time
import zipfile


class SiteHandler(SimpleHTTPRequestHandler):
    extensions_map = {**SimpleHTTPRequestHandler.extensions_map, ".js": "text/javascript",
                      ".mjs": "text/javascript", ".wasm": "application/wasm"}

    def log_message(self, *args):
        pass


def verify(path, title_id):
    with zipfile.ZipFile(path) as z:
        bad = z.testzip()
        if bad:
            raise ValueError(f"CRC failure in {bad}")
        with z.open("eboot.bin") as exe:
            if exe.read(4) != b"SCE\0":
                raise ValueError("Missing Vita executable header")
        config = z.read("radical-game.txt").decode().splitlines()
        if f"title_id {title_id}" not in config:
            raise ValueError(f"Expected title ID {title_id}")
        for name in ("sce_sys/param.sfo", "sce_sys/icon0.png", "sce_sys/livearea/contents/template.xml"):
            if not z.getinfo(name).file_size:
                raise ValueError(f"Empty {name}")
        print(f"Verified {len(z.infolist())} entries, {path.stat().st_size:,} bytes")
    with path.open("rb") as stream:
        print("VPK SHA-256", hashlib.file_digest(stream, "sha256").hexdigest())


def exercise(page, url, game, output, timeout=2400):
    # A real writable file in the browser's temporary profile replaces only the native dialog.
    page.add_init_script("""window.showSaveFilePicker = async ({suggestedName}) => {
        const root = await navigator.storage.getDirectory();
        window.savedVpk = await root.getFileHandle(suggestedName, {create: true});
        return window.savedVpk;
    }""")
    errors = []
    page.on("pageerror", lambda error: errors.append(error))
    page.goto(url, wait_until="domcontentloaded")
    deadline = time.monotonic() + 30
    while page.locator("#heading").text_content() != "Build your VPK":
        if errors:
            raise RuntimeError(str(errors[0]))
        if time.monotonic() >= deadline:
            raise TimeoutError("Browser builder did not initialize")
        page.wait_for_timeout(250)
    page.locator("#dir-input").set_input_files(str(game))
    start = time.monotonic()
    save_requested = False
    last = None
    while time.monotonic() - start < timeout:
        page.wait_for_timeout(1000)
        if errors:
            raise RuntimeError(str(errors[0]))
        heading, status, step = page.evaluate(
            "['heading','status','step'].map(id => document.getElementById(id).textContent)")
        if (heading, step) != last:
            print(f"{time.monotonic() - start:.0f}s {heading} {step}", flush=True)
            last = heading, step
        if heading in ("Build failed", "Check your game folder") or page.locator("#status.err").count():
            raise RuntimeError(status + "\n" + page.locator("#log").text_content())
        if heading == "Ready to save" and not save_requested:
            save_requested = True
            page.locator("#save").click()
        if heading == "VPK saved":
            break
    else:
        raise TimeoutError(f"Browser build stalled at {last}")
    print(page.locator("#log").text_content())
    with page.expect_download(timeout=120000) as download:
        page.evaluate("""async () => {
            const file = await window.savedVpk.getFile();
            const a = document.createElement('a');
            a.href = URL.createObjectURL(file);
            a.download = file.name;
            a.click();
        }""")
    download.value.save_as(output)


class SiteServer(ThreadingHTTPServer):
    # Multiple WASM workers load framework files in parallel.
    request_queue_size = 256


def check(site, game, channel=None, verify_port=None, *, timeout=2400):
    site, game = Path(site).resolve(), Path(game).resolve()
    manifest = json.loads((site / "web/base/base-manifest.json").read_text(encoding="utf-8"))
    if not game.is_dir():
        raise ValueError("Pass the installed game folder with --game.")
    from playwright.sync_api import sync_playwright

    with tempfile.TemporaryDirectory(dir=site.parent) as tmp, sync_playwright() as pw:
        output = Path(tmp) / "test.vpk"
        with SiteServer(("127.0.0.1", 0), partial(SiteHandler, directory=site)) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                with pw.chromium.launch(channel=channel, headless=True) as browser:
                    exercise(browser.new_page(), f"http://127.0.0.1:{server.server_port}/web/", game, output, timeout)
            finally:
                server.shutdown()
                thread.join()
        verify(output, manifest["title_id"])
        if verify_port:
            verify_port(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--site", type=Path, required=True, help="fully staged site under work/")
    parser.add_argument("--game", type=Path, required=True)
    parser.add_argument("--channel", choices=("msedge", "chrome"), help="default to Playwright Chromium")
    parser.add_argument("--timeout", type=int, default=2400, help="build timeout in seconds")
    args = parser.parse_args()
    check(args.site, args.game, args.channel, timeout=args.timeout)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, RuntimeError, TimeoutError) as exc:
        sys.exit(str(exc))
