"""Builds C:\\assets\\LeopardStandalone\\LeopardSpeech\\lines.json (the AFK voice lines) from his answers on the
"AFK Alert Lines" page (artifact DKDNxwz3Kgh5zisTa7j4oV, db lines/<key>, saved as JSON files by ArtifactData list out_dir).
usage: python make_lines.py <dir with the saved lines/*.json>
A current line counts when its tick is on (a missing tick = on, as the page shows it); his own lines ("mine") always count.
"""
import json, os, sys

src = sys.argv[1]
def doc(k):
    d = json.load(open(os.path.join(src, k + ".json"), encoding="utf-8"))
    return d.get("data", d)

def pool(k):
    d = doc(k)
    keep = d.get("keep") or []
    out = [line for i, line in enumerate(d.get("current") or []) if i >= len(keep) or keep[i] is not False]
    out += [m.strip() for m in d.get("mine") or [] if m.strip()]
    seen, res = set(), []
    for x in out:   # same line twice = one entry
        if x not in seen: seen.add(x); res.append(x)
    return res

def slots(k):
    d = doc(k)
    v = {s["id"]: s.get("value", "") for s in d.get("slots") or []}
    v.update(d.get("slotValues") or {})
    return v

money, special, bomb = slots("money"), slots("special"), slots("bomb")
L = {
    "_from": "AFK Alert Lines page (his answers, Dec 6). Rebuild with leotest\\make_lines.py; don't hand-edit.",
    "sub": pool("sub"), "prime": pool("prime"), "resub": pool("resub"), "gift": pool("gift"), "giftx": pool("giftx"),
    "bomb": pool("bomb"), "cheer": pool("cheer"),
    "msgintro": pool("msgintro"),
    "anon": (pool("anon") or ["Anonymous"])[0],
    "fallback": (pool("fallback") or ["my friend"])[0],
    "money": {"1": money.get("t1", ""), "2": money.get("t2", ""), "3": money.get("t3", ""), "0": money.get("prime", "")},
    # his answers: special line comes after the normal one (short, no repeated name); several can fit -> say all
    "special": {"nine": special.get("nine", ""), "years": special.get("years", ""), "day1": special.get("day1", "")},
    "day1": {"partner_year": 2016, "partner_month": 10, "variance": 1},   # his words: 121 or 122 now, ok if not perfect
    "sax": {"min_count": 5, "line": bomb.get("sax", "Thanks for the sax!")},   # gift bombs of 5+ only (not bits)
}
for k in ("sub", "prime", "resub", "gift", "giftx", "bomb", "cheer"):
    if not L[k]: sys.exit("no lines for " + k)
out = r"C:\assets\LeopardStandalone\LeopardSpeech\lines.json"
json.dump(L, open(out, "w", encoding="utf-8"), indent=1, ensure_ascii=False)
print(json.dumps(L, indent=1, ensure_ascii=False))
