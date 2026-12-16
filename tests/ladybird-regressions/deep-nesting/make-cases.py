#!/usr/bin/env python3
"""Write the deep-nesting test pages (RAV-57 C2, RAV-59) into a directory.

    make-cases.py DIR [--depths 500,1000,...]

Pages (each shows the word "deep" at the innermost level):
  div-N.html          N nested <div>s in the markup (the RAV-57 C2 case, reduced)
  span-N.html         N nested <span>s (inline boxes)
  table-N.html        N nested tables (<table><tr><td> per level)
  script-div-N.html   N nested <div>s built by script after load, past the HTML parser's own
                      nesting limit; the title becomes "built N" when done
  script-clone-N.html the same tree, then cloneNode(true), innerHTML and textContent on it
  script-innertext-N.html  the same tree, then document.body.innerText (crashes the renderer at
                      55,000 levels and more on Ladybird master of December 2026: an upstream bug,
                      docs/upstream/ladybird-deep-nesting-crash.md); written for INNERTEXT depths
"""

import sys
from pathlib import Path

DEFAULT = [500, 1000, 2000, 3000, 5000, 8000, 10000, 20000, 100000]
SCRIPTED = [1000, 5000, 20000, 100000]
INNERTEXT = [60000]


def page(title: str, body: str) -> str:
    return "<!DOCTYPE html><html><head><meta charset=utf-8><title>%s</title></head><body>%s</body></html>\n" % (title, body)


def script_tree(n: int, extra: str = "") -> str:
    return page("deep script %d" % n, (
        "<script>"
        "var r=document.body,c=r;"
        "for(var i=0;i<%d;i++){var d=document.createElement('div');c.appendChild(d);c=d}"
        "c.textContent='deep';%s"
        "document.title='built %d';"
        "</script>") % (n, extra, n))


def main(argv):
    out = Path(argv[0])
    depths = DEFAULT
    if len(argv) > 2 and argv[1] == "--depths":
        depths = [int(x) for x in argv[2].split(",")]
    out.mkdir(parents=True, exist_ok=True)
    for n in depths:
        (out / ("div-%d.html" % n)).write_text(page("deep div %d" % n, "<div>" * n + "deep" + "</div>" * n))
        (out / ("span-%d.html" % n)).write_text(page("deep span %d" % n, "<span>" * n + "deep" + "</span>" * n))
        (out / ("table-%d.html" % n)).write_text(
            page("deep table %d" % n, "<table><tr><td>" * n + "deep" + "</td></tr></table>" * n))
    for n in sorted(set(SCRIPTED) | set(d for d in depths if d <= 100000)):
        (out / ("script-div-%d.html" % n)).write_text(script_tree(n))
        (out / ("script-clone-%d.html" % n)).write_text(script_tree(
            n, "var k=r.firstChild.cloneNode(true);var h=r.innerHTML.length;var t=r.textContent.length;"))
    for n in INNERTEXT:
        (out / ("script-innertext-%d.html" % n)).write_text(script_tree(
            n, "document.body.insertAdjacentText('afterbegin','innerText length '+document.body.innerText.length+' ');"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
