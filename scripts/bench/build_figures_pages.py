"""RAV-307: the 20 fixed test pages behind the figures for every build, served from the machine itself.

Five each of four kinds, made here from a fixed seed (no copied sites, no live ones), so every run of every
build loads the very same bytes:

* article:  a long read: about 9,000 words, headings, notes, tables and four pictures;
* pictures: a gallery of 18 photo-sized pictures;
* feed:     80 posts with portraits, pictures, buttons and replies, and a counter that ticks;
* app:      a program-like page: a store of 6,000 records, a table, a board and a chart that keep updating.

Each also carries the weight real sites have around their content: a style sheet of some 1,500 rules and a script
bundle (0.3 MB for articles, up to 1.5 MB for apps) that is parsed and partly run.

Every page has a loopback address of its own (127.0.1.1 to 127.0.1.20), so each is a site of its own to the
browser. A page reports to /ready once it has loaded and drawn two frames. Python 3 standard library only.

    python3 scripts/bench/build_figures_pages.py     # sizes of all pages; --serve keeps them up to look at
"""

from __future__ import annotations

import random
import re
import struct
import sys
import threading
import time
import zlib
from functools import lru_cache
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

KINDS = ("article", "pictures", "feed", "app")
COUNT = 20
PORT = 8766
WORDS = (
    "the of and to in a is that for it was on with as by at from or an be this which are not but have had they you were "
    "their one all we can her has there been if more when will would who so no out up into than them its time only some "
    "could these two may then do first any my now such like our over man me even most made after also did many before must "
    "through years where much your way well down should because each just those people how too little state good very make "
    "world still see own men work long here between both life being under never day same another know while last might us "
    "great old year off come since against go came right used take three harbour river winter garden letter bridge morning "
    "engine paper window market station copper valley orchard lantern timber weather measure village council pattern record "
    "season journey distant quiet narrow careful ordinary several remember discover gather prepare arrange describe repair "
    "follow carry answer notice suppose continue consider early later almost perhaps together without above below behind"
).split()
NAMES = "Ada Bo Cleo Dov Edda Finn Gia Hugo Ines Jory Kaia Lev Mina Nils Orla Pim Rhea Sol Tove Uri".split()


def kind_of(n: int) -> str:
    """Page n (1 to 20). The kinds take turns, so the tabs opened first are not all of one kind."""
    return KINDS[(n - 1) % len(KINDS)]


def host_of(n: int) -> str:
    return f"127.0.1.{n}"


def url_of(n: int, session: str, port: int = PORT) -> str:
    return f"http://{host_of(n)}:{port}/?s={session}"


# ---------------------------------------------------------------------------------------------- content

def sentence(r: random.Random) -> str:
    w = [r.choice(WORDS) for _ in range(r.randint(7, 22))]
    if len(w) > 12:
        w[len(w) // 2] += ","
    return " ".join(w).capitalize() + "."


def paragraph(r: random.Random, lo: int = 4, hi: int = 9) -> str:
    out = " ".join(sentence(r) for _ in range(r.randint(lo, hi)))
    return re.sub(r"\b(harbour|bridge|record|journey)\b", r'<a href="#n">\1</a>', out, count=2)


def picture(seed: int, w: int, h: int) -> bytes:
    """A PNG with soft bands and grain: decodes to w*h pixels like a photo, and costs milliseconds to make."""
    r = random.Random(seed)
    base = [r.randint(30, 200) for _ in range(3)]
    slope = [r.uniform(-0.12, 0.12) for _ in range(3)]
    grain = bytes(r.randrange(14) for _ in range(4096))
    line = bytearray()
    for x in range(w * 2):
        for c in range(3):
            line.append(min(255, max(0, int(base[c] + slope[c] * ((x * 7) % w) + 40 * ((x // 37) % 2)) + grain[(x * 3 + c) % 4096])))
    rows = bytearray()
    shift = 0
    for _ in range(h):
        shift = (shift + r.randint(-3, 4)) % w
        rows += b"\0" + line[shift * 3:(shift + w) * 3]

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(bytes(rows), 1)) + chunk(b"IEND", b""))


def style_sheet(n: int) -> str:
    r = random.Random(1000 + n)
    hue = (n * 47) % 360
    out = [f":root{{--a:hsl({hue},55%,38%);--b:hsl({hue},30%,96%)}}*{{box-sizing:border-box}}"
           "body{margin:0;font:16px/1.55 sans-serif;color:#222;background:#fff}header{background:var(--a);color:#fff;padding:14px 24px;"
           "display:flex;gap:18px}main{max-width:1000px;margin:0 auto;padding:24px}img{max-width:100%;display:block}"
           ".card{border:1px solid #ddd;border-radius:10px;padding:14px;margin:0 0 16px;background:#fff;box-shadow:0 1px 3px #0002}"
           ".grid{display:grid;grid-template-columns:repeat(3,1fr);gap:12px}.row{display:flex;gap:10px;align-items:center}"
           ".face{width:44px;height:44px;border-radius:50%}table{border-collapse:collapse;width:100%}td,th{border-bottom:1px solid #e4e4e4;"
           "padding:4px 8px;text-align:left}button{border:0;border-radius:6px;padding:6px 10px;background:var(--b)}"
           ".board{display:grid;grid-template-columns:repeat(5,1fr);gap:8px;align-items:start}.muted{color:#777;font-size:13px}"]
    for i in range(1500):
        out.append(f".u{i % 400}{r.choice(['', ' p', ':hover', ' > a', '.on', ' li + li'])}"
                   f"{{padding:{r.randint(0, 24)}px;margin-top:{r.randint(0, 9)}px;color:hsl({r.randint(0, 359)},40%,35%);"
                   f"border-radius:{r.randint(0, 9)}px;line-height:{1 + r.random():.2f}}}")
    return "\n".join(out)


def script_bundle(n: int, size: int) -> str:
    """Generated code, all different: modules with functions, tables and classes. One in four modules runs."""
    r = random.Random(2000 + n)
    out, total, i = ["'use strict';const M=new Map();"], 0, 0
    while total < size:
        table = ",".join(f'"{r.choice(WORDS)}{k}":{r.randint(1, 9999)}' for k in range(24))
        part = (f"M.set({i},function(x){{const t={{{table}}};class C{i}{{constructor(v){{this.v=v;this.k=Object.keys(t)}}"
                f"sum(){{let s={r.randint(1, 99)};for(const k of this.k)s=(s*31+t[k]+this.v)%{r.randint(10007, 99991)};return s}}"
                f"text(){{return this.k.map((k,j)=>k+':'+(t[k]+j*{r.randint(2, 9)})).join(' ')}}}}"
                f"function f{i}(a,b){{if(a>b)return a-b;return b%(a+{r.randint(2, 50)})}}"
                f"const c=new C{i}(x);return {{s:c.sum()+f{i}(x,{r.randint(5, 500)}),t:c.text(),c}}}});\n")
        out.append(part)
        total += len(part)
        i += 1
    out.append(f"window.kept=[];for(let i=0;i<{i};i+=4)window.kept.push(M.get(i)(i));")
    return "".join(out)


READY_JS = """<script>addEventListener('load',()=>requestAnimationFrame(()=>requestAnimationFrame(()=>setTimeout(()=>{
fetch('/ready'+location.search,{method:'POST',body:JSON.stringify({pics:[...document.images].filter(i=>i.naturalWidth>0).length,
of:document.images.length})})},0))));</script>"""

APP_JS = """<script>
const W=%(words)s,R=[];let seed=%(n)d;const rnd=k=>(seed=(seed*48271)%%2147483647)%%k;
for(let i=0;i<6000;i++)R.push({id:i,name:W[rnd(W.length)]+' '+W[rnd(W.length)],owner:rnd(20),size:rnd(9000),at:rnd(1e9),
 tags:[W[rnd(W.length)],W[rnd(W.length)]],log:Array.from({length:6},()=>rnd(1000))});
const tb=document.querySelector('tbody'),bd=document.querySelector('.board'),cx=document.querySelector('canvas').getContext('2d');
for(const x of R.slice(0,400)){const tr=document.createElement('tr');for(const v of [x.id,x.name,x.owner,x.size,x.tags.join(', ')]){
 const td=document.createElement('td');td.textContent=v;tr.append(td)}tb.append(tr)}
for(let c=0;c<5;c++){const col=document.createElement('div');for(const x of R.slice(c*30,c*30+30)){const d=document.createElement('div');
 d.className='card';d.innerHTML='<b></b><p class=muted></p><button>Open</button>';d.firstChild.textContent=x.name;
 d.children[1].textContent=x.tags.join(' ');col.append(d)}bd.append(col)}
function draw(){cx.clearRect(0,0,900,220);cx.beginPath();for(let i=0;i<180;i++){const y=110+80*Math.sin(i/9+seed%%7)+rnd(20);
 i?cx.lineTo(i*5,y):cx.moveTo(0,y)}cx.stroke()}
draw();setInterval(()=>{const i=rnd(400);R[i].size=rnd(9000);tb.rows[i].cells[3].textContent=R[i].size;draw()},1000);
</script>"""


@lru_cache(maxsize=None)
def page_html(n: int) -> str:
    r, kind = random.Random(n), kind_of(n)
    title = f"{sentence(r).split(',')[0].rstrip('.')[:48]}"
    nav = "<header><b>Test page %d</b>%s</header>" % (n, "".join(f"<a style='color:#fff' href='#{w}'>{w}</a>" for w in r.sample(WORDS, 6)))
    if kind == "article":
        body = f"<h1>{title}</h1>"
        for s in range(18):
            body += f"<h2 class=u{r.randrange(400)}>{sentence(r)}</h2>" + "".join(f"<p>{paragraph(r)}</p>" for _ in range(6))
            if s % 5 == 1:
                body += f"<figure><img src='/p/{s}.png?w=1000&h=560' width=1000 height=560><figcaption class=muted>{sentence(r)}</figcaption></figure>"
            if s % 6 == 2:
                body += "<table>" + "".join("<tr>" + "".join(f"<td>{r.choice(WORDS)} {r.randint(1, 900)}</td>" for _ in range(5)) + "</tr>"
                                            for _ in range(14)) + "</table>"
    elif kind == "pictures":
        body = f"<h1>{title}</h1><div class=grid>" + "".join(
            f"<div class=card><img src='/p/{i}.png?w=1200&h=800' width=1200 height=800 style='height:auto'><p>{sentence(r)}</p></div>"
            for i in range(18)) + "</div>"
    elif kind == "feed":
        body = "<h1>Latest <span id=new class=muted>0 new</span></h1>"
        for i in range(80):
            pic = f"<img src='/p/{100 + i}.png?w=800&h=500' width=800 height=500>" if i % 5 == 0 else ""
            replies = "".join(f"<div class=row><img class=face src='/p/{200 + r.randrange(20)}.png?w=96&h=96'><p>{sentence(r)}</p></div>"
                              for _ in range(r.randint(1, 3)))
            body += (f"<article class='card u{r.randrange(400)}'><div class=row><img class=face src='/p/{200 + r.randrange(20)}.png?w=96&h=96'>"
                     f"<b>{r.choice(NAMES)}</b><span class=muted>{r.randint(1, 59)} min</span></div><p>{paragraph(r, 1, 4)}</p>{pic}"
                     f"<div class=row><button>Like {r.randint(0, 999)}</button><button>Reply</button><button>Share</button></div>{replies}</article>")
        body += "<script>let k=0;setInterval(()=>{document.getElementById('new').textContent=++k+' new'},2000)</script>"
    else:
        body = (f"<h1>{title}</h1><canvas width=900 height=220></canvas><div class=board></div><table><thead><tr><th>No.<th>Name<th>Owner"
                "<th>Size<th>Tags</tr></thead><tbody></tbody></table>" + APP_JS % {"words": repr(WORDS[80:160]), "n": n + 7})
    return ("<!doctype html><html lang=en><head><meta charset=utf-8>"
            f"<title>{title}</title><link rel=icon href='/p/999.png?w=64&h=64'><link rel=stylesheet href='/style.css'>"
            f"<script src='/bundle.js' defer></script></head><body>{nav}<main>{body}</main>{READY_JS}</body></html>")


@lru_cache(maxsize=None)
def resource(n: int, path: str, w: int, h: int) -> tuple[str, bytes] | None:
    """(content type, body) of one file of page n, or None."""
    if path == "/":
        return "text/html; charset=utf-8", page_html(n).encode()
    if path == "/style.css":
        return "text/css", style_sheet(n).encode()
    if path == "/bundle.js":
        size = {"article": 300_000, "pictures": 400_000, "feed": 900_000, "app": 1_500_000}[kind_of(n)]
        return "text/javascript", script_bundle(n, size).encode()
    m = re.fullmatch(r"/p/(\d+)\.png", path)
    if m and 0 < w <= 1200 and 0 < h <= 800:
        return "image/png", picture(n * 1000 + int(m.group(1)), w, h)
    return None


def files_of(n: int) -> list[tuple[str, int, int]]:
    """Every file page n loads, as resource() takes them."""
    pics = {(p, int(w), int(h)) for p, w, h in re.findall(r"'(/p/\d+\.png)\?w=(\d+)&h=(\d+)'", page_html(n))}
    return [("/", 0, 0), ("/style.css", 0, 0), ("/bundle.js", 0, 0), *sorted(pics)]


# ---------------------------------------------------------------------------------------------- server

class Site:
    """All pages, up for the whole measurement. wait_ready() blocks until a page has loaded and drawn."""

    def __init__(self, port: int = PORT):
        self.cond = threading.Condition()
        self.ready: dict[tuple[str, int], tuple[float, str]] = {}  # (session, page) -> (time, what it reported)
        for n in range(1, COUNT + 1):  # made before anything is timed
            for f in files_of(n):
                resource(n, *f)
        self.servers = []
        for n in range(1, COUNT + 1):
            srv = ThreadingHTTPServer((host_of(n), port), self._handler(n))
            srv.daemon_threads = True
            threading.Thread(target=srv.serve_forever, daemon=True).start()
            self.servers.append(srv)

    def wait_ready(self, session: str, n: int, timeout: float) -> tuple[float, str]:
        """(time.monotonic() of the report, its text). TimeoutError if the page never got there."""
        with self.cond:
            if not self.cond.wait_for(lambda: (session, n) in self.ready, timeout):
                raise TimeoutError(f"test page {n} ({kind_of(n)}) did not load within {timeout:.0f} s")
            return self.ready[(session, n)]

    def close(self) -> None:
        for s in self.servers:
            s.shutdown()
            s.server_close()

    def _handler(self, n: int):
        site = self

        class H(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *a):
                pass

            def handle(self):
                try:
                    super().handle()
                except (BrokenPipeError, ConnectionResetError):
                    pass

            def do_GET(self):
                u = urlparse(self.path)
                q = {k: v[0] for k, v in parse_qs(u.query).items()}
                try:
                    got = resource(n, u.path, int(q.get("w", 0)), int(q.get("h", 0)))
                except ValueError:
                    got = None
                code, (ctype, body) = (200, got) if got else (404, ("text/plain", b"not found"))
                self.send_response(code)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", "max-age=3600")
                self.end_headers()
                self.wfile.write(body)

            def do_POST(self):
                now = time.monotonic()
                u = urlparse(self.path)
                text = self.rfile.read(int(self.headers.get("Content-Length") or 0)).decode(errors="replace")
                if u.path == "/ready":
                    with site.cond:
                        site.ready.setdefault((parse_qs(u.query).get("s", [""])[0], n), (now, text))
                        site.cond.notify_all()
                self.send_response(204)
                self.end_headers()

        return H


def main() -> int:
    for n in range(1, COUNT + 1):
        sizes = [len(resource(n, *f)[1]) for f in files_of(n)]
        print(f"{n:2} {kind_of(n):8} {len(sizes):3} files {sum(sizes) / 1e6:6.1f} MB  {url_of(n, 'look')}")
    if "--serve" in sys.argv:
        Site()
        threading.Event().wait()
    return 0


if __name__ == "__main__":
    sys.exit(main())
