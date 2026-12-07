# Leopard speech sign helper (his ask Dec 3): hold Space in the 3D alert app -> this turns what he says into text.
# Started (and stopped) by the app itself: LeopardStandalone launches it hidden, Below Normal, and it quits when the app does.
# Listens to "Microphone (Voicemod)" (his pick) through ffmpeg; OBS keeps hearing the mic as usual (shared capture).
# Audio stays in memory (last 2 s while Space is up, then only while it is held); nothing is saved or sent anywhere.
# Talks to the app over UDP on 127.0.0.1:
#   app -> here: ping | start N | stop N | cancel | wav PATH (test runs: use this file instead of the mic) | quit
#   here -> app: ready MIC | nomic MSG | loading | text N WORDS | heard N SECONDS
import argparse, ctypes, glob, os, re, socket, subprocess, sys, threading, time, wave, traceback
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
PY = os.path.dirname(sys.executable)
for b in glob.glob(os.path.join(PY, "Lib", "site-packages", "nvidia", "*", "bin")):
    os.add_dll_directory(b)
    os.environ["PATH"] = b + os.pathsep + os.environ["PATH"]

ap = argparse.ArgumentParser()
ap.add_argument("--port", type=int, default=47811)
ap.add_argument("--parent", type=int, default=0)
ap.add_argument("--mic", default="Microphone (Voicemod)")
ap.add_argument("--log", default=os.path.join(HERE, "leospeech.log"))
ap.add_argument("--device", default="cuda")
ap.add_argument("--voice", default="http://192.168.1.99:8765")   # AFK mode: SpotTTS on the spare PC (his cloned voice + facecam check)
args = ap.parse_args()
args.voice = os.environ.get("LEO_VOICE_URL") or args.voice   # test runs only (through an SSH tunnel)

LOGF = open(args.log, "a", encoding="utf-8", buffering=1)
def log(*a):
    LOGF.write(time.strftime("[%H:%M:%S] ") + " ".join(str(x) for x in a) + "\n")

RATE = 16000
PREROLL = int(0.35 * RATE)      # keep this much from before Space went down (first word)
TAIL = 0.35                     # and keep listening this long after Space comes up (last word)
MAXSEC = 30

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
try:
    sock.bind(("127.0.0.1", args.port))
except OSError:
    log("port", args.port, "busy: another helper is running, quitting")
    sys.exit(0)
sock.settimeout(0.5)
app_addr = None
def send(msg):
    if app_addr:
        try: sock.sendto(msg.encode("utf-8"), app_addr)
        except OSError: pass

# ---------------------------------------------------------------- his rule Dec 3: never censor any word on the speech sign.
# No word list, no stars. The speech model itself sometimes writes "f***" for swears; that is undone here (uncensor).
UNSTAR = {"f": "fuck", "s": "shit", "b": "bitch", "a": "ass", "c": "cunt", "d": "dick", "p": "pussy"}
def uncensor(text):
    def rep(m):
        w = m.group(0); head = w[0].lower(); rest = m.group(2) or ""
        base = UNSTAR.get(head)
        if not base: return w
        if rest == "s" and base.endswith(("ch", "sh")): rest = "es"
        out = base + rest
        return out.capitalize() if w[0].isupper() else out
    # "f***", "f**k", "f***ing", "s**t" -> the real word
    return re.sub(r"\b([A-Za-z])[a-z]?\*+[a-z]??(ing|ed|ers|er|s|in')?(?!\w)", rep, text)

# ---------------------------------------------------------------- mic capture (always running, ring buffer)
lock = threading.Lock()
ring = np.zeros(0, np.int16)       # last 2 s while not recording
rec = []                           # chunks while recording
recording = False
mic_ok = False
mic_msg = "starting"
ff = None
def capture_loop():
    global ring, mic_ok, mic_msg, ff
    exe = os.path.join(HERE, "ffmpeg.exe")
    while True:
        cmd = [exe, "-hide_banner", "-loglevel", "error", "-f", "dshow", "-audio_buffer_size", "40", "-i", "audio=" + args.mic,
               "-ac", "1", "-ar", str(RATE), "-f", "s16le", "-"]
        try:
            ff = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL,
                                  creationflags=0x08000000 | 0x00004000)   # no window, below normal
        except OSError as e:
            mic_ok, mic_msg = False, "ffmpeg failed: %s" % e
            log(mic_msg); time.sleep(5); continue
        got = 0
        while True:
            b = ff.stdout.read(3200)   # 0.1 s
            if not b: break
            if not mic_ok:
                mic_ok, mic_msg = True, args.mic
                log("mic open:", args.mic)
            got += len(b)
            a = np.frombuffer(b, np.int16)
            with lock:
                if recording: rec.append(a)
                else: ring = np.concatenate([ring, a])[-2 * RATE:]
        err = ff.stderr.read().decode("utf-8", "replace").strip()[-300:]
        mic_ok, mic_msg = False, "mic stopped: " + (err or "no data")
        log(mic_msg)
        time.sleep(3)

# ---------------------------------------------------------------- speech model
model = None
def load_model():
    global model
    from faster_whisper import WhisperModel
    t = time.time()
    try:
        model = WhisperModel(os.path.join(HERE, "model", "large-v3-turbo"), device=args.device, compute_type="float16" if args.device == "cuda" else "int8", cpu_threads=4)
    except Exception as e:
        log("graphics card model failed (%s): using the processor (slower)" % e)
        model = WhisperModel(os.path.join(HERE, "model", "large-v3-turbo"), device="cpu", compute_type="int8", cpu_threads=4)
    # warm up the same way real speech runs (first real one took 1.1 s instead of 0.2 s in test c110)
    warm = (np.random.default_rng(1).standard_normal(2 * RATE) * 0.05).astype(np.float32)
    list(model.transcribe(warm, language="en", beam_size=5, vad_filter=True, without_timestamps=True, initial_prompt=PROMPT)[0])
    list(model.transcribe(warm, language="en", beam_size=5, vad_filter=False, without_timestamps=True, initial_prompt=PROMPT)[0])
    log("model ready in %.1f s" % (time.time() - t))

PROMPT = "Twitch stream. Hey chat, thanks for the sub!"
def transcribe(n, audio):
    t = time.time()
    try:
        x = audio.astype(np.float32) / 32768.0
        if len(x) < 0.3 * RATE or np.sqrt(np.mean(x * x)) < 0.002:
            log("utterance %s: %.1f s, too short or silent" % (n, len(x) / RATE)); send("text %s " % n); return
        segs, _ = model.transcribe(x, language="en", beam_size=5, vad_filter=True, condition_on_previous_text=False,
                                   without_timestamps=True, initial_prompt=PROMPT)
        words = " ".join(s.text.strip() for s in segs).strip()
        words = uncensor(words)
        log("utterance %s: %.1f s audio -> %.2f s: %s" % (n, len(x) / RATE, time.time() - t, words))
        send("text %s %s" % (n, words))
    except Exception:
        log("transcribe failed:", traceback.format_exc()); send("text %s " % n)

# ---------------------------------------------------------------- AFK mode (his ask Dec 6)
# The app asks: "voice N\tkind\ttier\tname\tmonths\tcount\tbits\trecip\tmessage" -> we get his cloned voice from SpotTTS
# on the spare PC in two parts (the thanks line, then a resub's own message) and answer each part as
# "voice N PART TOTAL SECS\tWAVPATH\tSAID" (SECS 0 = nothing to play: failed, or the message was filtered).
# "cam" -> "cam FACE_AGE why" (seconds since the spare PC last saw his face on the facecam; -1 = can't tell).
# "vping" -> "vstat ok" / "vstat down: why".
import json, queue, random, urllib.request, urllib.parse, tempfile
VOICE_DIR = os.path.join(tempfile.gettempdir(), "LeopardVoice")
os.makedirs(VOICE_DIR, exist_ok=True)
voice_q = queue.Queue()

LINES = {
    "prime": ["Thanks {name} for the Prime sub!", "{name}, thank you for using your Prime on me!"],
    "sub": ["Thanks {name} for the sub!", "Welcome to the club, {name}! Thanks for subscribing!", "{name}, thank you so much for subscribing!"],
    "resub": ["Thanks {name} for {months} months!", "{months} months, {name}! Thank you!", "{name}, thanks for sticking around for {months} months!"],
    "gift": ["Thanks {name} for gifting a sub to {recip}!", "{name} just gifted {recip} a sub! Thank you!"],
    "giftx": ["Thanks {name} for the gifted sub!"],
    "bomb": ["Thanks {name} for {count} gifted subs!", "{name} just gifted {count} subs! Thank you so much!"],
    "cheer": ["Thanks {name} for {bits} bits!", "{bits} bits from {name}! Thank you!"],
}
_last_pick = {}

def speakable(n):
    """A Twitch name the voice can say: no underscores or xX_ _Xx, words and numbers apart, no ALL CAPS (read as letters)."""
    n = (n or "").strip()
    if not n or n.lower().startswith("ananonymous") or n.lower() == "anonymous":
        return "our anonymous gifter"
    n = re.sub(r"^[xX]{2,}_+|_+[xX]{2,}$", "", n)
    n = n.replace("_", " ")
    n = re.sub(r"(?<=[a-z])(?=[A-Z])", " ", n)
    # a number at the end of a word stands apart ("Weridogirl34" -> "Weridogirl 34"); digits inside a word stay ("J0hnny")
    n = " ".join(re.sub(r"(?<=[A-Za-z])(?=\d+$)", " ", w) for w in n.split())
    n = " ".join(w.capitalize() if w.isupper() and len(w) > 3 else w for w in n.split())
    return n or "my friend"

def pick(key):
    opts = LINES[key]
    i = random.randrange(len(opts))
    if len(opts) > 1 and i == _last_pick.get(key):
        i = (i + 1) % len(opts)
    _last_pick[key] = i
    return opts[i]

def alert_template(kind, tier, months, count, bits, recip):
    if kind == 1: key = "prime" if tier == 0 else "sub"
    elif kind == 2: key = "resub"
    elif kind == 3: key = "gift" if recip else "giftx"
    elif kind == 4: key = "bomb"
    else: key = "cheer"
    line = pick(key)
    return line.replace("{months}", str(months)).replace("{count}", str(count)) \
               .replace("{bits} bits", "1 bit" if bits == 1 else "%d bits" % bits)

def voice_post(body, timeout=40):
    req = urllib.request.Request(args.voice + "/alertvoice", data=json.dumps(body).encode(), headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.status, r.read(), urllib.parse.unquote(r.headers.get("X-Said", ""))

def save_wav(n, part, data):
    """Level his voice (peak about -3 dB, at most 4x louder) and save it for the app."""
    import io
    w = wave.open(io.BytesIO(data)); rate, ch = w.getframerate(), w.getnchannels(); a = np.frombuffer(w.readframes(w.getnframes()), np.int16).astype(np.float32); w.close()
    peak = float(np.max(np.abs(a))) if len(a) else 0.0
    if peak > 0: a = a * min(4.0, 0.7 * 32767 / peak)
    path = os.path.join(VOICE_DIR, "v%d_%d_%d.wav" % (os.getpid(), n, part))
    o = wave.open(path, "wb"); o.setnchannels(ch); o.setsampwidth(2); o.setframerate(rate); o.writeframes(np.clip(a, -32767, 32767).astype("<i2").tobytes()); o.close()
    return path, len(a) / float(rate * ch)

def voice_worker():
    while True:
        f = voice_q.get()
        try:
            n = int(f[0]); kind, tier, name, months, count, bits, recip, msg = int(f[1]), int(f[2]), f[3], int(f[4]), int(f[5]), int(f[6]), f[7], f[8]
            total = 2 if (kind == 2 and msg.strip()) else 1
            t = time.time()
            line = alert_template(kind, tier, months, count, bits, recip)
            try:
                st, data, said = voice_post({"name": speakable(name), "recip": speakable(recip) if recip else "", "line": line})
                path, secs = save_wav(n, 1, data)
                log("voice %d part 1: %.1f s audio in %.1f s: %s" % (n, secs, time.time() - t, said))
                send("voice %d 1 %d %.2f\t%s\t%s" % (n, total, secs, path, said))
            except Exception as e:
                log("voice %d failed: %s" % (n, e)); send("voice %d 1 %d 0\t\t%s" % (n, total, str(e)[:80])); continue
            if total == 2:
                t = time.time()
                try:
                    st, data, said = voice_post({"message": msg})
                    if st == 204 or not data:
                        log("voice %d message dropped by the filter" % n); send("voice %d 2 2 0\t\tfiltered" % n)
                    else:
                        path, secs = save_wav(n, 2, data)
                        log("voice %d part 2: %.1f s audio in %.1f s: %s" % (n, secs, time.time() - t, said))
                        send("voice %d 2 2 %.2f\t%s\t%s" % (n, secs, path, said))
                except Exception as e:
                    log("voice %d message failed: %s" % (n, e)); send("voice %d 2 2 0\t\t%s" % (n, str(e)[:80]))
        except Exception:
            log("voice job crashed:", traceback.format_exc())
        # old files out (the app reads each one right away)
        for p in glob.glob(os.path.join(VOICE_DIR, "v*.wav")):
            try:
                if time.time() - os.path.getmtime(p) > 600: os.remove(p)
            except OSError: pass

def cam_ask():
    try:
        with urllib.request.urlopen(args.voice + "/afk", timeout=3) as r:
            d = json.loads(r.read() or b"{}")
        send("cam %.1f %s" % (float(d.get("face_age", -1)) if d.get("ok") else -1.0, d.get("err", "")))
    except Exception as e:
        send("cam -1 spare PC not reachable (%s)" % type(e).__name__)

def vping():
    try:
        with urllib.request.urlopen(args.voice + "/health", timeout=3) as r:
            d = json.loads(r.read() or b"{}")
        send("vstat ok" if d.get("ok") else "vstat loading")
    except Exception as e:
        send("vstat down: spare PC not reachable (%s)" % type(e).__name__)

# ---------------------------------------------------------------- parent watch: quit when the app does
def parent_alive():
    if not args.parent: return True
    k = ctypes.windll.kernel32
    h = k.OpenProcess(0x00100000, False, args.parent)   # SYNCHRONIZE
    if not h: return False
    r = k.WaitForSingleObject(h, 0); k.CloseHandle(h)
    return r == 0x102   # WAIT_TIMEOUT = still running

def main():
    global app_addr, recording, rec, ring
    log("helper start, pid", os.getpid(), "parent", args.parent, "port", args.port)
    threading.Thread(target=capture_loop, daemon=True).start()
    threading.Thread(target=load_model, daemon=True).start()
    threading.Thread(target=voice_worker, daemon=True).start()
    test_wav = None
    cur = None; rec_start = 0.0; last_parent = 0.0
    while True:
        now = time.time()
        if now - last_parent > 1.0:
            last_parent = now
            if not parent_alive(): log("app closed: quitting"); break
        if recording and now - rec_start > MAXSEC:
            log("held over %d s: stopping" % MAXSEC)
            stop(cur, test_wav); recording = False
        try:
            data, addr = sock.recvfrom(4096)
        except socket.timeout:
            continue
        except OSError:
            continue
        app_addr = addr
        msg = data.decode("utf-8", "replace").strip()
        cmd, _, rest = msg.partition(" ")
        if cmd == "ping":
            send("loading" if model is None else ("ready " + mic_msg if mic_ok or test_wav else "nomic " + mic_msg))
        elif cmd == "start":
            with lock:
                rec = [ring[-PREROLL:].copy()]
                recording = True
            cur, rec_start = rest, now
            log("start", rest)
        elif cmd == "stop":
            if recording:
                time.sleep(TAIL)
                stop(rest, test_wav)
        elif cmd == "cancel":
            with lock:
                recording = False; rec = []
            log("cancel")
        elif cmd == "wav":
            test_wav = rest or None
            log("test file:", test_wav)
        elif cmd == "voice":
            f = rest.split("\t")
            f += [""] * (9 - len(f))   # the message strip above eats empty trailing fields
            if len(f) >= 7 and f[0].strip().isdigit(): voice_q.put(f[:9])
        elif cmd == "cam":
            threading.Thread(target=cam_ask, daemon=True).start()
        elif cmd == "vping":
            threading.Thread(target=vping, daemon=True).start()
        elif cmd == "quit":
            break
    try:
        if ff: ff.kill()
    except Exception: pass

def stop(n, test_wav):
    global recording, rec
    with lock:
        audio = np.concatenate(rec) if rec else np.zeros(0, np.int16)
        recording = False; rec = []
    if test_wav:
        w = wave.open(test_wav); audio = np.frombuffer(w.readframes(w.getnframes()), np.int16); w.close()
    send("heard %s %.1f" % (n, len(audio) / RATE))
    while model is None: time.sleep(0.1)
    threading.Thread(target=transcribe, args=(n, audio), daemon=True).start()

if __name__ == "__main__":
    try: main()
    except Exception: log("crash:", traceback.format_exc())
    os._exit(0)
