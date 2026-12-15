#!/usr/bin/env python3
"""Writes the two RAV-54 fixture pages into the directory given (default /tmp/rav54-fixtures)."""
import os, random, sys

out = sys.argv[1] if len(sys.argv) > 1 else "/tmp/rav54-fixtures"
os.makedirs(out, exist_ok=True)
random.seed(7)
words = "ravel linux browser memory sleep freeze unload space tab agent read cookie session process kernel cgroup zram page".split()
para = lambda n: " ".join(random.choice(words) for _ in range(n)).capitalize() + "."
art = "\n".join(f"<h2>Section {i}</h2>" + "".join(f"<p>{para(60)}</p>" for _ in range(6)) for i in range(25))
open(os.path.join(out, "article.html"), "w").write(
    "<!doctype html><html><head><meta charset=utf-8><title>Fixture article</title>"
    "<style>body{font:16px sans-serif;max-width:720px;margin:auto}</style></head>"
    f"<body><h1>Fixture article</h1>{art}</body></html>")
open(os.path.join(out, "app.html"), "w").write("""<!doctype html><html><head><meta charset=utf-8><title>Fixture app</title></head><body><h1>Fixture app</h1><div id=list></div>
<script>
const l=document.getElementById('list');
for(let i=0;i<3000;i++){const d=document.createElement('div');d.textContent='Row '+i+' '+Math.random().toString(36).slice(2);l.appendChild(d);}
window.big=new Array(400000).fill(0).map((_, i)=>({i, s:'x'+i}));
let n=0; setInterval(()=>{n++; document.title='Fixture app '+n;}, 1000);
</script></body></html>""")
