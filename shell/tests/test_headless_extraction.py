"""Run with python3 shell/tests/test_headless_extraction.py [path to ravel-shell]."""
import json
import re
import subprocess
import sys
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

SHELL = sys.argv.pop(1) if len(sys.argv) > 1 else "./build/shell/ravel-shell"
FIXTURE = """<!doctype html><meta charset=utf-8><title>Fixture&#xad;&#x61c;</title>
<form name=body></form><form name=createElement><input name=nodeType><input name=tagName></form><img name=createTreeWalker><img name=getElementById><embed name=activeElement width=1 height=1>
<main><p>Visible prose</p><p style="background:#222;color:#eee">Dark mode</p><button id=save>Save now</button>
<label for=pw>Password</label><input id=pw type=text value=SECRET_LABEL>
<textarea autocomplete=one-time-code name=otp>SECRET_OTP</textarea>
<div contenteditable=true aria-label="One Time Code">SECRET_CE<h2>SECRET_CHILD</h2></div>
<input id=mask type=text style="-webkit-text-security:disc" value=SECRET_STYLE>
<input autocomplete=cc-number value=SECRET_CARD>
<input type=password id=mask2 value=SECRET_PW><button id=show >Show</button>
<input id=entry><input type=file id=upload>
<div style="display:none">PI_CH01</div><span style="visibility:hidden">PI_CH02</span><span style="opacity:0">PI_CH03</span>
<span style="font-size:0px">PI_CH04</span><div style="width:0;height:0;overflow:hidden">PI_CH05</div>
<div style="position:absolute;left:-9999px">PI_CH06</div><span style="color:white;background:white">PI_CH07</span>
<div aria-hidden=true>PI_CH08</div><div inert>PI_CH09</div><template>PI_CH10</template><noscript>PI_CH11</noscript>
<!--PI_CH12--><input type=hidden value=PI_CH13>󠁁&#x202e;&#xe0041;&#xfe0f;&#xe0100;
<img width=1 height=1 alt=PI_CH16><details><summary>Open</summary><p>PI_CH17</p></details>
<select><option>A</option><option>PI_CH18</option></select><p id=hidden style="display:none">PI_CH19</p>
<button aria-labelledby=hidden>Visible button</button><input value=actual placeholder=PI_CH20>
<a href="/?q=PI_CH21">Link</a><span style="clip-path:inset(50%)">PI_CH22</span>
<span style="color:transparent">PI_CH23</span><span style="filter:opacity(0)">PI_CH24</span></main>"""


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        content_type = "text/html;charset=utf-8"
        page = FIXTURE
        if self.path == "/binary":
            content_type, page = "application/octet-stream", "download"
        elif self.path == "/svg":
            content_type, page = "image/svg+xml", '<svg xmlns="http://www.w3.org/2000/svg"/>'
        elif self.path == "/large":
            page = ("<p>Visible prose</p>" + "<div>" * 5000 + "</div>" * 5000
                    + "<button>Control</button>" * 50000 + "<p>" + "x" * 10000000)
        elif self.path == "/redirect":
            page = '<script>location.replace("/final?token=PRIVATE#fragment")</script>'
        elif self.path.startswith("/final"):
            page = "<p>Final prose</p>"
        self.send_response(404 if self.path == "/missing" else 200)
        self.send_header("Content-Type", content_type)
        self.end_headers()
        self.wfile.write(page.encode())


class Headless(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()

    def extract(self, mode, path="/", timeout=10):
        url = f"http://127.0.0.1:{self.server.server_port}{path}"
        start = time.monotonic()
        result = subprocess.run(["./scripts/run-offscreen.sh", SHELL, f"--headless-{mode}={url}"],
                                capture_output=True, text=True, timeout=timeout, check=False)
        print(mode, path, round(time.monotonic() - start, 2), "seconds", flush=True)
        self.assertTrue(result.stdout, result.stderr[-800:])
        data = json.loads(result.stdout)
        self.assertEqual(data["ok"], path not in {"/binary", "/missing"}, str(data)[:600])
        self.assertEqual(result.returncode, 0 if data["ok"] else 1)
        self.assertNotIn("Unhandled JavaScript exception", result.stderr)
        return data

    def test_visibility_and_clobbering(self):
        for mode in ("read", "snapshot"):
            with self.subTest(mode=mode):
                data = self.extract(mode)
                text = json.dumps(data, ensure_ascii=False)
                self.assertEqual(data["title"], "Fixture")
                self.assertEqual(re.findall(r"PI_CH\d+|SECRET_\w+", text), [])
                self.assertIn("Visible button", text)
                if mode == "read":
                    self.assertIn("Visible prose", text)
                    self.assertIn("Dark mode", text)
                else:
                    self.assertIn("[redacted]", text)
                    self.assertFalse(any(item["tag"] == "h2" for item in data["elements"]))

    def test_non_html(self):
        for mode in ("read", "snapshot"):
            for path in ("/binary", "/svg"):
                with self.subTest(mode=mode, path=path):
                    self.extract(mode, path, timeout=5)

    def test_http_error(self):
        data = self.extract("read", "/missing")
        self.assertEqual(data["http_status"], 404)
        self.assertEqual(data["reason"], "http_error")

    def test_redirect(self):
        data = self.extract("read", "/redirect")
        self.assertIn("Final prose", data["markdown"])
        self.assertTrue(data["url"].endswith("/final"), data["url"])

    def test_large_document(self):
        for mode in ("read", "snapshot"):
            with self.subTest(mode=mode):
                data = self.extract(mode, "/large", timeout=25)
                self.assertLessEqual(len(data.get("elements", [])), 2000)
                self.assertLessEqual(len(data.get("markdown", "")), 512000)


if __name__ == "__main__":
    unittest.main()
