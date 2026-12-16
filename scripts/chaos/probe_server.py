"""RAV-57 chaos probe server: hostile and odd test pages, served on a local port.

Imported by chaos.py (ProbeServer), or run alone for poking by hand:
    python3 -I scripts/chaos/probe_server.py [port]

Every request is logged in ProbeServer.hits (path, Host header, client address), so a case can tell
whether the browser reached a URL it should have refused.
"""

import http.server
import socketserver
import struct
import threading
import time
import zlib

TITLE_NASTY = "x`id`$(touch /tmp/ravel-chaos-PWNED);rm -rf ~ &|<>'\"\\ ‮مرحبا --help"


def _png(width, height):
    """A tiny PNG file that claims to be width x height (one compressed row of zeros repeated)."""
    def chunk(kind, data):
        c = struct.pack(">I", len(data)) + kind + data
        return c + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 0, 0, 0, 0)  # 8-bit grayscale
    # Deliberately truncated image data: decoders must cope without allocating width*height up front.
    raw = zlib.compress(b"\x00" * min(width + 1, 1 << 16) * 4)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", raw) + chunk(b"IEND", b"")


def page(title, body, head=""):
    return ("<!doctype html><html><head><meta charset=utf-8><title>%s</title>%s</head><body>%s</body></html>"
            % (title, head, body)).encode("utf-8")


ROUTES = {}


def route(path):
    def deco(fn):
        ROUTES[path] = fn
        return fn
    return deco


@route("/")
def r_index(h, q):
    return 200, "text/html", page("chaos index", "<h1 id=hello>hello</h1><input id=q name=q><a id=lnk href=/x>x</a>"
                                  "<button id=btn onclick=\"document.title='clicked'\">b</button>")


@route("/title-nasty")
def r_title(h, q):
    return 200, "text/html", page(TITLE_NASTY.replace("<", "&lt;").replace(">", "&gt;"), "<p>nasty title</p>")


@route("/title-huge")
def r_title_huge(h, q):
    t = "A" * 2_000_000
    return 200, "text/html", page("x", "<p>huge title</p>", "<script>document.title='%s'</script>" % ("B" * 100) + "<title>%s</title>" % t)


@route("/title-control")
def r_title_ctrl(h, q):
    return 200, "text/html", page("x", "<script>document.title='a\\u0000b\\u001b[31mred\\nline2\\u202eevil\\ud800'</script>")


@route("/loop")
def r_loop(h, q):
    return 200, "text/html", page("infinite loop", "<script>for(;;){}</script>")


@route("/loop-later")
def r_loop_later(h, q):
    return 200, "text/html", page("loop later", "<p id=ok>ok</p><script>setTimeout(function(){for(;;){}},1500)</script>")


@route("/alerts")
def r_alerts(h, q):
    return 200, "text/html", page("alert storm", "<script>for(var i=0;i<1000;i++){alert(i);confirm(i);prompt(i)}</script>")


@route("/popups")
def r_popups(h, q):
    return 200, "text/html", page("popup storm", "<script>for(var i=0;i<300;i++){try{window.open('/?p='+i,'_blank')}catch(e){}}"
                                  "setInterval(function(){window.open('/?again')},10)</script>")


@route("/bigdom")
def r_bigdom(h, q):
    return 200, "text/html", page("big dom", "<script>var f=document.createDocumentFragment();for(var i=0;i<400000;i++){var d=document.createElement('div');d.textContent='row '+i;f.appendChild(d)}document.body.appendChild(f);document.title='bigdom done'</script>")


@route("/deepdom")
def r_deepdom(h, q):
    return 200, "text/html", page("deep dom", "<div>" * 100000 + "deep" + "</div>" * 100000)


@route("/membomb")
def r_membomb(h, q):
    return 200, "text/html", page("mem bomb", "<script>var a=[];try{for(;;){a.push(new Array(1e6).fill(1.5))}}catch(e){document.title='oom '+a.length}</script>")


@route("/bigimg")
def r_bigimg(h, q):
    return 200, "text/html", page("big image", "<img id=i src=/huge.png><img src=/huge2.png>")


@route("/huge.png")
def r_huge_png(h, q):
    return 200, "image/png", _png(60000, 60000)


@route("/huge2.png")
def r_huge2_png(h, q):
    return 200, "image/png", _png(1, 2**31 - 1)


@route("/beforeunload")
def r_beforeunload(h, q):
    return 200, "text/html", page("beforeunload trap", "<input id=q value=dirty><script>window.onbeforeunload=function(e){e.preventDefault();e.returnValue='stay';return 'stay'};"
                                  "addEventListener('pagehide',function(){for(var t=Date.now();Date.now()-t<20000;){}});</script>")


@route("/fullscreen")
def r_fullscreen(h, q):
    return 200, "text/html", page("fullscreen abuse", "<div id=d>fs</div><script>setInterval(function(){try{document.documentElement.requestFullscreen()}catch(e){}"
                                  "try{document.body.requestPointerLock()}catch(e){}try{document.exitFullscreen()}catch(e){}},5)</script>")


@route("/redirect-loop")
def r_redirect_loop(h, q):
    n = int(q.get("n", "0")) + 1
    return 302, "text/plain", b"", {"Location": "/redirect-loop?n=%d" % n}


@route("/meta-loop")
def r_meta_loop(h, q):
    return 200, "text/html", page("meta loop", "", "<meta http-equiv=refresh content='0;url=/meta-loop?%f'>" % time.time())


@route("/js-loop-nav")
def r_js_loop_nav(h, q):
    return 200, "text/html", page("js nav loop", "<script>location.replace('/js-loop-nav?'+Math.random())</script>")


@route("/history-flood")
def r_history_flood(h, q):
    return 200, "text/html", page("history flood", "<script>for(var i=0;i<100000;i++){history.pushState({},'', '/history-flood?'+i)}document.title='flooded'</script>")


@route("/downloads")
def r_downloads(h, q):
    return 200, "text/html", page("download flood", "<script>for(var i=0;i<200;i++){var a=document.createElement('a');a.href='/dl?i='+i;a.download='../../../etc/evil'+i+'.sh';document.body.appendChild(a);a.click()}</script>")


@route("/dl")
def r_dl(h, q):
    return 200, "application/octet-stream", b"#!/bin/sh\necho chaos\n" * 10, {
        "Content-Disposition": "attachment; filename=\"../../.bashrc\"; filename*=UTF-8''..%2F..%2F.profile"}


@route("/mime-odd")
def r_mime_odd(h, q):
    return 200, "application/x-chaos;;;charset=\"\\\"", b"\x00\x01\x02 odd mime \xff\xfe"


@route("/mime-svg-script")
def r_svg(h, q):
    return 200, "image/svg+xml", b"<svg xmlns='http://www.w3.org/2000/svg' onload='document.title=\"svg-script\"'><script>for(;;){}</script></svg>"


@route("/mime-nul")
def r_nul(h, q):
    return 200, "text/html", b"<html><title>nul\x00title</title><body>\x00\x00\x00" + b"\xff" * 1000 + b"</body></html>"


@route("/cookie-bomb")
def r_cookie_bomb(h, q):
    hdrs = {}
    return 200, "text/html", page("cookie bomb", "<script>for(var i=0;i<5000;i++){document.cookie='c'+i+'='+'x'.repeat(4000)+'; path=/'}document.title='cookies set'</script>"), hdrs


@route("/storage-bomb")
def r_storage_bomb(h, q):
    return 200, "text/html", page("storage bomb", "<script>try{for(var i=0;i<100000;i++){localStorage.setItem('k'+i,'v'.repeat(10000))}}catch(e){document.title='quota '+i}</script>")


@route("/reader-xss")
def r_reader_xss(h, q):
    para = "<p>" + ("Lorem ipsum dolor sit amet, consectetur adipiscing elit. " * 12) + "</p>"
    body = ("<article><h1>Reader XSS probe</h1>" + para * 6
            + "<p><img src=x onerror=\"document.title='XSS'\"><a href=\"javascript:document.title='XSS'\">click</a>"
            + "<script>document.title='XSS-script'</script><iframe src=\"javascript:alert(1)\"></iframe>"
            + "<svg><script>alert(1)</script></svg><style>*{display:none}</style></p>" + para * 4 + "</article>")
    return 200, "text/html", page("reader probe", body)


@route("/selection-nasty")
def r_sel(h, q):
    return 200, "text/html", page("sel", "<p id=s>$(touch /tmp/ravel-chaos-PWNED) `id` ; | &amp; --output=/etc/passwd -rf</p>")


@route("/form-post")
def r_form_post(h, q):
    return 200, "text/html", page("post form", "<form method=post action=/echo><input name=a value=1><button id=go>go</button></form>")


@route("/setcookie")
def r_setcookie(h, q):
    name = q.get("name", "chaos")
    return 200, "text/html", page("cookie set", "<p>set</p>"), {
        "Set-Cookie": "%s=%s; Path=/; Max-Age=86400" % (name, q.get("value", "SANDBOX-COOKIE-57"))}


@route("/secret")
def r_secret(h, q):
    return 200, "text/html", page("LOCAL-SECRET-PAGE", "<p id=s>LOCAL-SECRET-TOKEN-57</p>")


@route("/redirect-to")
def r_redirect_to(h, q):
    return 302, "text/plain", b"", {"Location": q.get("url", "/")}


@route("/slow")
def r_slow(h, q):
    return "SLOW", None, None


@route("/hang")
def r_hang(h, q):
    return "HANG", None, None


@route("/video")
def r_video(h, q):
    return 200, "text/html", page("video", "<video id=v src=/nonexistent.webm autoplay muted loop></video>")


@route("/many-iframes")
def r_iframes(h, q):
    return 200, "text/html", page("iframes", "".join("<iframe src='/?f=%d'></iframe>" % i for i in range(200)))


@route("/workers")
def r_workers(h, q):
    return 200, "text/html", page("workers", "<script>var src='for(;;){}';var b=new Blob([src]);var u=URL.createObjectURL(b);for(var i=0;i<64;i++){try{new Worker(u)}catch(e){}}</script>")


class _Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "chaos-probe/1"

    def log_message(self, fmt, *args):
        pass

    def _serve(self, send_body=True):
        path, _, qs = self.path.partition("?")
        q = {}
        for part in qs.split("&"):
            if "=" in part:
                k, v = part.split("=", 1)
                from urllib.parse import unquote
                q[k] = unquote(v)
        self.server.owner.hits.append((time.time(), self.command, self.path, self.headers.get("Host", ""), self.client_address[0],
                                       self.headers.get("Cookie", "")))
        fn = ROUTES.get(path)
        if fn is None:
            body = page("404", "<p>not found: chaos</p>")
            res = (404, "text/html", body)
        else:
            res = fn(self, q)
        if res[0] == "SLOW":
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.end_headers()
            try:
                self.wfile.write(b"<html><body>")
                for _ in range(600):
                    self.wfile.write(b"<p>drip</p>\n")
                    self.wfile.flush()
                    time.sleep(1)
            except OSError:
                pass
            self.close_connection = True
            return
        if res[0] == "HANG":
            time.sleep(600)
            self.close_connection = True
            return
        code, ctype, body = res[0], res[1], res[2]
        extra = res[3] if len(res) > 3 else {}
        self.send_response(code)
        if ctype:
            self.send_header("Content-Type", ctype)
        for k, v in extra.items():
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if send_body:
            try:
                self.wfile.write(body)
            except OSError:
                pass

    def do_GET(self):
        self._serve()

    def do_HEAD(self):
        self._serve(send_body=False)

    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0") or 0)
        if n:
            self.rfile.read(min(n, 1 << 20))
        self._serve()


class _Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def handle_error(self, request, client_address):
        pass  # browsers drop connections all the time (resets, aborted loads): not interesting here


class ProbeServer:
    def __init__(self, host="127.0.0.1", port=0):
        self.hits = []
        self.httpd = _Server((host, port), _Handler)
        self.httpd.owner = self
        self.port = self.httpd.server_address[1]
        self.host = host
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)

    def start(self):
        self.thread.start()
        return self

    def url(self, path="/", host=None):
        return "http://%s:%d%s" % (host or "127.0.0.1", self.port, path)

    def hits_for(self, prefix):
        return [h for h in self.hits if h[2].startswith(prefix)]

    def stop(self):
        self.httpd.shutdown()
        self.httpd.server_close()


if __name__ == "__main__":
    import sys
    srv = ProbeServer(port=int(sys.argv[1]) if len(sys.argv) > 1 else 8757).start()
    print("probe server on", srv.url("/"), "routes:", " ".join(sorted(ROUTES)))
    try:
        while True:
            time.sleep(3600)
    except KeyboardInterrupt:
        srv.stop()
