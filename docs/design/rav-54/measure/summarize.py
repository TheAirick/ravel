import json,sys,collections
for line in open(sys.argv[1]):
    s=json.loads(line)
    by=collections.OrderedDict()
    for p in s["procs"]:
        k=p["comm"]; b=by.setdefault(k,[0,0,0,0]); b[0]+=1;b[1]+=p["pss_kb"];b[2]+=p["private_kb"];b[3]+=p["rss_kb"]
    print(f'== {s["label"]}: n={s["n"]} PSS={s["pss_kb"]/1024:.0f}MB private={s["private_kb"]/1024:.0f}MB RSS={s["rss_kb"]/1024:.0f}MB ticks={s["ticks"]}')
    for k,b in by.items(): print(f'   {k:18s} x{b[0]}  PSS {b[1]/1024:6.1f}  priv {b[2]/1024:6.1f}  RSS {b[3]/1024:6.1f}')
