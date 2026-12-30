"""Regression for the fetch-await delivery bug: an async function awaits fetch() and its
continuation never resumes under Ravel's Qt event-loop bridge, stalling SPA bootstrands.

Run with python3 scripts/test_fetch_await_delivery.py [path to ravel-shell].

The page runs three probes after load — (A) an async IIFE awaiting fetch, (B) a plain
fetch .then chain, (C) a setTimeout — each of which, on resumption, stamps its marker into
the document title and body. The test re-runs the headless read up to a bounded window and
PASSes once the awaited marker is observed; FAILs when the page loads but the await never
resumes (reporting which plain mechanisms did)."""
import json
import subprocess
import sys
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

SHELL = sys.argv.pop(1) if len(sys.argv) > 1 else "./build/shell/ravel-shell"

PAGE = """<!doctype html><meta charset=utf-8><title>fetch-await</title><script>
function stamp(m){document.title=m;var d=document.createElement('p');d.textContent=m;document.body.appendChild(d);}
stamp('loaded');
fetch('/a').then(()=>stamp('then-resumed')).catch(()=>stamp('then-error'));
setTimeout(()=>stamp('timer-resumed'),200);
(async()=>{try{const r=await fetch('/a');await r.json();stamp('await-resumed');}catch(e){stamp('await-error:'+e);}})();
</script>"""

JSONBODY = b'{"ok":true}'


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        body = PAGE.encode() if self.path == "/" else JSONBODY
        ctype = "text/html;charset=utf-8" if self.path == "/" else "application/json"
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


class FetchAwaitDelivery(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()

    def read_once(self, url, timeout=10):
        result = subprocess.run(["./scripts/run-offscreen.sh", SHELL, f"--headless-read={url}"],
                                 capture_output=True, text=True, timeout=timeout, check=False)
        self.assertTrue(result.stdout, result.stderr[-800:])
        return json.loads(result.stdout)

    def test_awaited_fetch_resumes(self):
        url = f"http://127.0.0.1:{self.server.server_port}/"
        deadline = time.monotonic() + 12
        seen = set()
        while time.monotonic() < deadline:
            data = self.read_once(url)
            blob = json.dumps(data, ensure_ascii=False)
            for mark in ("loaded", "await-resumed", "then-resumed", "timer-resumed", "await-error"):
                if mark in blob:
                    seen.add(mark)
            if "await-resumed" in seen:
                return
            time.sleep(0.2)
        self.fail(f"page loaded but the awaited fetch never resumed in 12s; saw={sorted(seen)}")


if __name__ == "__main__":
    unittest.main()