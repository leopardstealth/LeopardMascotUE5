"""His AFK voice-line rules (AFK Alert Lines page, Dec 6) as checks. Run with the helper's Python:
C:\\assets\\LeopardStandalone\\LeopardSpeech\\cpython-...\\python.exe test_lines.py
"""
import random, sys, time
sys.path.insert(0, r"C:\assets\LeopardStandalone\LeopardSpeech")
import afklines as A

L = A.lines()
fails = []
def check(ok, what):
    if not ok: fails.append(what)

DEC26 = time.mktime((2026, 12, 6, 12, 0, 0, 0, 0, -1))
JAN28 = time.mktime((2028, 1, 6, 12, 0, 0, 0, 0, -1))
r = random.Random(7)

def many(kind, tier=1, months=1, count=1, bits=0, recip="", now=DEC26, n=60):
    return [A.build_line(kind, tier, months, count, bits, recip, L, now, r) for _ in range(n)]

# every line from his page gets used, nothing left unfilled, never the same line twice in a row
for kind, key, kw in ((1, "sub", {}), (1, "prime", {"tier": 0}), (2, "resub", {"months": 5}), (3, "gift", {"recip": "R"}),
                      (3, "giftx", {}), (4, "bomb", {"count": 3}), (5, "cheer", {"bits": 100})):
    out = many(kind, **kw)
    check(all("{" not in x.replace("{name}", "").replace("{recip}", "") for x in out), key + ": a fill-in was left in")
    check(all(a != b for a, b in zip(out, out[1:])), key + ": same line twice in a row")
    check(len(set(out)) == len(L[key]), key + ": not all %d of his lines used (%d)" % (len(L[key]), len(set(out))))

# {money} by tier (Prime resubs = same lines, Prime words)
for tier, want, never in ((1, "hard earned money", "extra"), (2, "extra hard earned money", "extra extra"), (3, "extra extra hard earned money", None), (0, "Bezos Bucks", "hard earned")):
    out = [x for x in many(2, tier=tier, months=5) if "{money}" not in x]
    withm = [x for x in out if want in x]
    check(withm, "resub tier %d never says %r" % (tier, want))
    if never: check(not any(never in x for x in withm if tier != 3) or tier == 3, "resub tier %d says %r" % (tier, never))
for tier in (1, 2, 3):
    check(any(L["money"][str(tier)] in x for x in many(1, tier=tier)), "new sub tier %d never uses its money words" % tier)

# special resubs: after the normal line, short, several can be said
def special(months, now=DEC26):
    return many(2, months=months, now=now, n=12)
check(all(x.endswith("That's the full term gestational period of a human fetus!") for x in special(9)), "9 months: no fetus line at the end")
check(all("That's 2 years!" in x for x in special(24)), "24 months: no 'That's 2 years!'")
check(all("That's 1 year!" in x and "1 years" not in x for x in special(12)), "12 months: not 'That's 1 year!'")
check(not any("years" in x.lower() and "That's" in x for x in special(26)), "26 months: said years (only exact years)")
for m in (121, 122, 123):
    check(all("day 1 resub" in x for x in special(m)), "day 1 missing at %d months (Dec 2026)" % m)
for m in (119, 125, 65):
    check(not any("day 1" in x for x in special(m)), "day 1 said at %d months (Dec 2026)" % m)
check(all("day 1 resub" in x for x in special(135, JAN28)), "day 1 doesn't count up (135 months in Jan 2028)")
both = special(132, time.mktime((2027, 10, 6, 12, 0, 0, 0, 0, -1)))   # Oct 2027: 132 = day 1 and 11 years
check(all("That's 11 years!" in x and "day 1 resub" in x for x in both), "day 1 + years: not both said")
check(all(x.count(" Weridogirl") == 0 for x in both), "special line repeats a name")
check(all("{name}" in x.split("That's")[0] and "{name}" not in x.split("That's", 1)[1] for x in special(24)), "special follow-up repeats {name}")
check(all(not x.split(" That's")[0].endswith(("money", "months")) for x in special(24)), "no beat (!) before the follow-up")

# sax: gift bombs of 5+ end with it; not under 5, not bits
check(all(x.endswith("Thanks for the sax!") for x in many(4, count=5)), "bomb of 5 doesn't end with the sax line")
check(not any("sax" in x for x in many(4, count=4)), "bomb of 4 says the sax line")
check(not any("sax" in x for x in many(5, bits=10000)), "bits say the sax line")
check(all("1 bit" in x and "1 bits" not in x for x in many(5, bits=1) if "bit" in x), "'1 bits'")

# names
check(A.speakable("AnAnonymousGifter", L) == "Anonymous", "anonymous gifter isn't 'Anonymous'")
for n in ("xX_7729_Xx", "\u01ac\u01dd\u0282\u0288", "x9999", "__", "Xvkrtz"):
    check(A.speakable(n, L) == L["fallback"], "hard-to-say name %r was said" % n)
for n, want in (("Weridogirl34", "Weridogirl 34"), ("WERIDOGIRL34", "Weridogirl 34"), ("J0HNNY_5IVE", "J0hnny 5ive"), ("PizzaTrainz", "Pizza Trainz"), ("Lucky8605", "Lucky 8605"), ("MR__AZZIX", "Mr Azzix")):
    check(A.speakable(n, L) == want, "name %r -> %r (want %r)" % (n, A.speakable(n, L), want))

# emotes in messages: out, unless the emote name is a real word
A.refresh_emotes(log=lambda m: print(m))
check(len(A._emotes["names"]) > 300, "emote lists not loaded (%d)" % len(A._emotes["names"]))
for msg, want in (("KEKW that boss was COPIUM lmao", "that boss was lmao"), ("pepeLaugh nice run leopardHype", "nice run"),
                  ("Kappa love the stream :)", "love the stream"), ("this is SaxTime", "this is"), ("Clueless me again", "Clueless me again"),
                  ("GIGACHAD GIGACHAD", ""), ("Sadge we lost", "we lost"), ("Modge fine", "fine")):
    got = A.strip_emotes(msg)
    check(got == want, "emotes: %r -> %r (want %r)" % (msg, got, want))
check(A.msg_intro(L) == "{name} said", "message intro isn't his '{name} said'")

print("sample lines:")
for args in ((2, 1, 24, 0, 0, ""), (2, 0, 122, 0, 0, ""), (2, 3, 9, 0, 0, ""), (4, 1, 0, 20, 0, ""), (1, 2, 1, 0, 0, ""), (5, 1, 0, 0, 1, "")):
    print("  ", A.build_line(*args, L=L, now=DEC26, rnd=r))
print("FAILS (%d)" % len(fails))
for f in fails: print("  -", f)
sys.exit(1 if fails else 0)
