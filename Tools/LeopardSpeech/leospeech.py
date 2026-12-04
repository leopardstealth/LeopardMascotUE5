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
args = ap.parse_args()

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
