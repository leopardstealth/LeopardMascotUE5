"""AFK voice lines for the 3D alert (his answers on the "AFK Alert Lines" page, Dec 6). Used by leospeech.py.

lines.json (next to this file, built by leotest\\make_lines.py from his page) holds every line; this file only decides
which one fits:
- one line picked at random per alert from his pool for that alert, never the same one twice in a row;
- {money} = his words for the sub's tier (Prime resubs use the same lines with the Prime words);
- resubs: a short special follow-up right after the normal line for 9 months, exact years (12, 24, 36...) and day-1
  resubs (about the months since he partnered in Oct 2016, +-1, counting up by itself); several can fit -> all are said;
- gift bombs of 5 or more end with "Thanks for the sax!" (not bits);
- names: "Anonymous" for anonymous gifters; names that are hard to say (fancy letters, mostly numbers/symbols, no
  vowels) get his fallback line; the rest is tidied (no underscores, numbers apart, no ALL CAPS);
- resub messages: emotes are left out (Twitch, 7TV, BetterTTV, FrankerFaceZ), except emote names that are real
  English words (his note), which are said.
"""
import json, os, random, re, threading, time, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
LINES_FILE = os.path.join(HERE, "lines.json")
EMOTES_FILE = os.path.join(HERE, "emotes.json")
TOKENIZER = os.path.join(HERE, "model", "large-v3-turbo", "tokenizer.json")
CHANNEL = "leopard"

_lines = {"mtime": None, "data": None}
_last = {}


def lines():
    mt = os.path.getmtime(LINES_FILE)
    if mt != _lines["mtime"]:
        _lines["data"] = json.load(open(LINES_FILE, encoding="utf-8"))
        _lines["mtime"] = mt
    return _lines["data"]


def pick(key, opts, rnd=random):
    i = rnd.randrange(len(opts))
    if len(opts) > 1 and i == _last.get(key):
        i = (i + 1) % len(opts)
    _last[key] = i
    return opts[i]


# ---------------------------------------------------------------- names
def hard_to_say(raw):
    n = (raw or "").strip()
    if any(c.isalpha() and ord(c) > 0x24F for c in n):
        return True                                            # fancy letters ("Ƭǝʂʈ")
    letters = [c for c in n if c.isascii() and c.isalpha()]
    if len(letters) < 3:
        return True
    if len(letters) < 0.5 * len([c for c in n if not c.isspace()]):
        return True                                            # mostly numbers / symbols ("xX_7729_Xx")
    longest = max(re.findall(r"[A-Za-z]+", n), key=len)
    return len(longest) >= 4 and not re.search(r"[aeiouyAEIOUY]", longest)   # "Xvkrtz"


def speakable(raw, L=None):
    L = L or lines()
    n = (raw or "").strip()
    if not n or n.lower().startswith("ananonymous") or n.lower() == "anonymous":
        return L.get("anon", "Anonymous")
    if hard_to_say(n):
        return L.get("fallback", "my friend")
    n = re.sub(r"^[xX]{2,}_+|_+[xX]{2,}$", "", n)
    n = n.replace("_", " ")
    n = re.sub(r"(?<=[a-z])(?=[A-Z])", " ", n)
    n = " ".join(re.sub(r"(?<=[A-Za-z])(?=\d+$)", " ", w) for w in n.split())
    allcaps = n.replace(" ", "").isupper()   # "MR__AZZIX": a whole name in capitals -> "Mr Azzix" (else "M R")
    n = " ".join(w.capitalize() if w.isupper() and (allcaps or len(w) > 3) else w for w in n.split())
    return n or L.get("fallback", "my friend")


# ---------------------------------------------------------------- the line
def day1_months(L, now=None):
    t = time.localtime(now)
    d = L.get("day1", {})
    return (t.tm_year - d.get("partner_year", 2016)) * 12 + (t.tm_mon - d.get("partner_month", 10))


def build_line(kind, tier, months, count, bits, recip, L=None, now=None, rnd=random):
    """The thanks line ({name} / {recip} left for the voice server, which filters names) + any special follow-ups."""
    L = L or lines()
    if kind == 1: key = "prime" if tier == 0 else "sub"
    elif kind == 2: key = "resub"
    elif kind == 3: key = "gift" if recip else "giftx"
    elif kind == 4: key = "bomb"
    else: key = "cheer"
    money = L.get("money", {}).get(str(tier)) or L.get("money", {}).get("1", "hard earned money")
    line = pick(key, L[key], rnd)
    extras = []
    if kind == 2 and months > 0:
        sp = L.get("special", {})
        if months == 9 and sp.get("nine"): extras.append(sp["nine"])
        if months >= 12 and months % 12 == 0 and sp.get("years"):
            extras.append(sp["years"].replace("{years}", str(months // 12)))
        if abs(months - day1_months(L, now)) <= L.get("day1", {}).get("variance", 1) and sp.get("day1"):
            extras.append(sp["day1"])
    sax = L.get("sax", {})
    if kind == 4 and count >= sax.get("min_count", 5) and sax.get("line"):
        extras.append(sax["line"])
    if extras and line.rstrip()[-1:] not in ".!?":
        line = line.rstrip() + "!"   # a beat before the follow-up
    text = " ".join([line] + extras)
    text = text.replace("{months}", str(months)).replace("{count}", str(count)).replace("{money}", money)
    text = text.replace("{bits} bits", "1 bit" if bits == 1 else "%d bits" % bits).replace("{bits}", str(bits))
    text = re.sub(r"\b1 years\b", "1 year", text)
    return text


def msg_intro(L=None, rnd=random):
    L = L or lines()
    opts = [x for x in L.get("msgintro", []) if x.strip()]
    return pick("msgintro", opts, rnd) if opts else ""


# ---------------------------------------------------------------- emotes in resub messages
TWITCH_GLOBAL = set("""Kappa KappaPride Keepo LUL PogChamp PogBones BibleThump Kreygasm ResidentSleeper NotLikeThis SeemsGood
DansGame 4Head WutFace HeyGuys VoHiYo TriHard CoolStoryBob SMOrc PJSalt FailFish CoolCat TwitchUnity HSWP MrDestructoid
OpieOP BloodTrail BabyRage BrokeBack CohenLaugh CorgiDerp duDudu EleGiggle FrankerZ FutureMan GivePLZ TakeNRG HotPokket
KomodoHype MingLee NomNom OSFrog PanicVis PunchTrees SSSsss SwiftRage TheIlluminati TPFufun TwitchLit UnSane BegWan
StinkyCheese StinkyGlitch Jebaited JebaitedLUL BOP PopCorn MercyWing1 MercyWing2 PowerUpL PowerUpR TehePelo DinoDance
GlitchCat GlitchLit HolidayCookie RaccAttack TBAngel ThankEgg TwitchRPG VirtualHug PogChamp ResidentSleeper""".split())
_emotes = {"names": set(), "english": None}


def _english():
    if _emotes["english"] is None:
        words = set()
        try:
            vocab = json.load(open(TOKENIZER, encoding="utf-8"))["model"]["vocab"]
            for tok in vocab:
                if tok.startswith("Ġ") and tok[1:].isalpha() and len(tok) > 2:
                    words.add(tok[1:].lower())
        except Exception:
            pass
        _emotes["english"] = words
    return _emotes["english"]


def _get(url):
    with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "LeopardAlert/1.0"}), timeout=10) as r:
        return json.loads(r.read())


def refresh_emotes(log=print, max_age=86400):
    """His channel's 7TV / BetterTTV / FrankerFaceZ emotes + their global ones, cached a day in emotes.json."""
    try:
        c = json.load(open(EMOTES_FILE, encoding="utf-8"))
        _emotes["names"] = set(c.get("names", []))
        if time.time() - c.get("fetched", 0) < max_age:
            return
    except (OSError, ValueError):
        pass
    names, got = set(), []
    try:
        ffz = _get("https://api.frankerfacez.com/v1/room/" + CHANNEL)
        tid = ffz["room"]["twitch_id"]
        for s in ffz.get("sets", {}).values(): names.update(e["name"] for e in s.get("emoticons", []))
        got.append("ffz")
    except Exception as e:
        log("emotes: FrankerFaceZ failed (%s)" % e); tid = None
    for name, fn in (
        ("ffz global", lambda: [e["name"] for s in _get("https://api.frankerfacez.com/v1/set/global")["sets"].values() for e in s["emoticons"]]),
        ("bttv", lambda: [e["code"] for e in (lambda d: d.get("channelEmotes", []) + d.get("sharedEmotes", []))(_get("https://api.betterttv.net/3/cached/users/twitch/%s" % tid))] if tid else []),
        ("bttv global", lambda: [e["code"] for e in _get("https://api.betterttv.net/3/cached/emotes/global")]),
        ("7tv", lambda: [e["name"] for e in _get("https://7tv.io/v3/users/twitch/%s" % tid)["emote_set"]["emotes"]] if tid else []),
        ("7tv global", lambda: [e["name"] for e in _get("https://7tv.io/v3/emote-sets/global")["emotes"]]),
    ):
        try:
            names.update(fn()); got.append(name)
        except Exception as e:
            log("emotes: %s failed (%s)" % (name, e))
    if names:
        _emotes["names"] = names
        try:
            json.dump({"fetched": time.time(), "from": got, "names": sorted(names)}, open(EMOTES_FILE, "w", encoding="utf-8"))
        except OSError:
            pass
    log("emotes: %d names from %s" % (len(names), ", ".join(got) or "nowhere (using the last list)"))


def refresh_emotes_bg(log=print):
    threading.Thread(target=refresh_emotes, args=(log,), daemon=True).start()


def is_emote(w):
    if w in _emotes["names"] or w in TWITCH_GLOBAL:
        return True
    return bool(re.fullmatch(r"[a-z][a-z0-9]{2,11}[A-Z0-9][A-Za-z0-9]*", w))   # channel sub emotes: "leopardHype"


def sayable_word(w):
    """An emote name that is a real English word (his note) is said: plain word shape + in the speech model's vocabulary."""
    if not (w.islower() or w.istitle() or (w.isupper() and len(w) <= 4)) or not w.isalpha():
        return False
    E, lw = _english(), w.lower()
    if lw in E:
        return True
    # two real words joined ("Clueless" = clue + less); emote endings like "Sad-ge", "Okay-ge" don't count
    return any(lw[:i] in E and lw[i:] in E for i in range(4, len(lw) - 3))   # both parts 4+ letters


def strip_emotes(msg):
    out = []
    for tok in msg.split():
        core = tok.strip(".,!?;:\"'()[]*~")
        if core and is_emote(core) and not sayable_word(core):
            continue
        out.append(tok)
    text = " ".join(out)
    text = re.sub(r"(?<!\w)(:\)|:\(|:D|:P|;\)|<3|xD|XD|:O|:/)(?!\w)", " ", text)   # typed smileys
    return " ".join(text.split())
