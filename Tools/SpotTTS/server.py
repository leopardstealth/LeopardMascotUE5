"""SpotTTS (Dec 6): !spotTTS in Leopard's own voice (Chatterbox, MIT) for the LeopardAlwaysOn bot.

Runs on the spare PC as the scheduled task \\TwitchAlwaysOn\\SpotTTS (X:\\SpotTTS\\venv, Below Normal). Keeps the model
on the GPU (~3 GB) and answers this PC and the streaming PC (192.168.1.137) only:
  POST /tts          body {"text": "..."}                         ->  audio/wav (mono 16-bit)
  POST /alertvoice   body {"name", "recip", "line"} or {"message"}       ->  audio/wav + header X-Said (url-quoted), or 204
  GET  /afk                                                       ->  {"ok", "face_age", "err"}
  GET  /health                                                    ->  {"ok": true, ...}
The voice is copied from X:\\SpotTTS\\voice\\leopard.wav (his pick Dec 6: clone-A = 4.0-19.9 s of his reading).
The bot (alwayson.spotshop.voice_tts) filters the text first and falls back to the Windows voice if this is down.

AFK mode for the 3D alert (his ask Dec 6, the alert app's helper on the streaming PC calls these):
- /alertvoice: the alert's thanks line in his voice ({name} filled in; a name with a filtered word becomes "my friend"),
  or a resub's message: Spots word filter (the whole message is dropped if it has one), no links, cut at 80 characters
  on a whole word (his pick: cut, not skip).
- /afk: how long ago his face was last on the facecam. While the app asks (at least once a minute), a thread takes a
  small still of the facecam source (CAM_MAIN2) from the streaming PC's OBS every second and looks for a face with the
  YuNet model Spots' face tracking uses. Reads only; it changes nothing in OBS. Stops a minute after the last ask.
"""
import io, json, logging, os, re, sys, threading, time, tomllib, wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import quote

ROOT = Path(r"X:\SpotTTS")
os.environ.setdefault("HF_HOME", str(ROOT / "hf"))
REF = ROOT / "voice" / "leopard.wav"
PORT = 8765
MAX_CHARS = 120
ALERT_MAX = 200
MSG_MAX = 80
ALLOWED = {"127.0.0.1", "192.168.1.137"}   # this PC + the streaming PC (the 3D alert app's helper)
logging.basicConfig(filename=ROOT / "server.log", level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
log = logging.getLogger("spottts")

import torch  # noqa: E402
from chatterbox.tts import ChatterboxTTS  # noqa: E402

lock = threading.Lock()
state = {"loaded": False, "served": 0, "last_secs": None, "started": time.strftime("%Y-%m-%d %H:%M:%S")}


def load():
    t = time.time()
    m = ChatterboxTTS.from_pretrained(device="cuda" if torch.cuda.is_available() else "cpu")
    m.prepare_conditionals(str(REF), exaggeration=0.5)   # his voice, once
    m.generate("Warming up.", cfg_weight=0.5)            # the first call is slow; do it now, not for a viewer
    log.info("loaded on %s in %.1fs", m.device, time.time() - t)
    state["loaded"] = True
    return m


model = load()


def speak(text: str) -> bytes:
    with lock:
        t = time.time()
        w = model.generate(text, cfg_weight=0.5)
        pcm = (w.clamp(-1, 1).squeeze(0).cpu().numpy() * 32767).astype("<i2").tobytes()
        buf = io.BytesIO()
        with wave.open(buf, "wb") as f:
            f.setnchannels(1); f.setsampwidth(2); f.setframerate(model.sr); f.writeframes(pcm)
        state["served"] += 1
        state["last_secs"] = round(time.time() - t, 2)
        log.info("%d chars -> %.1fs audio in %.1fs", len(text), len(pcm) / 2 / model.sr, time.time() - t)
        return buf.getvalue()


# ---------------------------------------------------------------- word filter (same list and rules as Spots)
BLOCKED_FILE = Path(r"C:\TwitchAlwaysOn\alwayson\blocked_words.txt")
_LEET = str.maketrans("013457@$!|", "oieastasii")
_ENDINGS = r"(?:s|es|ed|ing|er|ers|z)?"
_URL = re.compile(r"(https?://|www\.|\b[a-z0-9-]+\.(com|net|org|tv|gg|io|ly|me|co)\b)", re.I)
_blocked = {"mtime": None, "words": (), "anywhere": ()}


def _norm(s: str) -> str:
    s = re.sub(r"[^a-z ]", " ", s.lower().translate(_LEET))
    return re.sub(r"(.)\1+", r"\1", " ".join(s.split()))


def _load_blocked():
    try:
        mt = BLOCKED_FILE.stat().st_mtime
    except OSError:
        return
    if mt == _blocked["mtime"]:
        return
    words, anywhere = [], []
    for line in BLOCKED_FILE.read_text(encoding="utf-8").splitlines():
        line = line.split("#", 1)[0].strip()
        if line.startswith("*"):
            anywhere.append(_norm(line[1:]).replace(" ", ""))
        elif line:
            words.append(_norm(line))
    _blocked.update(mtime=mt, words=tuple(w for w in words if w), anywhere=tuple(w for w in anywhere if w))


def blocked(text: str) -> bool:
    _load_blocked()
    n = _norm(text)
    squashed = re.sub(r"(.)\1+", r"\1", n.replace(" ", ""))
    if any(w in squashed for w in _blocked["anywhere"]):
        return True
    return any(re.search(rf"\b{re.escape(w)}{_ENDINGS}\b", n) for w in _blocked["words"])


def clean_message(text: str) -> str:
    """A viewer's resub message for his voice: '' if it has a filtered word or a link; else cut at MSG_MAX on a word."""
    t = " ".join(str(text).split())
    if not t or _URL.search(t) or blocked(t):
        return ""
    if len(t) > MSG_MAX:
        cut = t[:MSG_MAX + 1]
        t = cut.rsplit(" ", 1)[0] if " " in cut else t[:MSG_MAX]
        t = t.rstrip(" ,;:-")
    return t


def _safe_name(name: str, fallback: str = "my friend") -> str:
    name = " ".join(str(name).split())[:60]
    return (fallback or "my friend") if not name or blocked(name) else name


def alert_line(name: str, line: str, recip: str = "", fallback: str = "my friend") -> str:
    """{name} / {recip} filled in; a name with a filtered word becomes his fallback line (Dec 6: "Someone with a cringy
    or unpronounceable name")."""
    return " ".join(str(line).replace("{name}", _safe_name(name, fallback)).replace("{recip}", _safe_name(recip, fallback)).split())[:ALERT_MAX]


# ---------------------------------------------------------------- facecam watch for AFK mode
CAM = "CAM_MAIN2"
YUNET = Path(r"C:\TwitchAlwaysOn\runtime\models\face\face_detection_yunet_2023mar.onnx")
cam = {"asked": 0.0, "running": False, "last_face": None, "started": None, "ok": False, "err": "not started", "bright": -1, "faces": 0, "size": ""}


def _obs_settings():
    """(host, port, password) the bot uses for the streaming PC's OBS (config.toml + secrets.toml). Never logged."""
    cfg = tomllib.load(open(r"C:\TwitchAlwaysOn\config.toml", "rb")).get("stream_obs", {})
    sec = tomllib.load(open(r"C:\TwitchAlwaysOn\secrets.toml", "rb")).get("stream_obs", {})
    return str(cfg.get("host", "")), int(cfg.get("port", 4455)), str(sec.get("password", ""))


def cam_loop():
    import base64
    import cv2
    import numpy as np
    import obsws_python

    net = cv2.FaceDetectorYN.create(str(YUNET), "", (320, 320), 0.6, 0.3, 50)
    c = None
    cam["started"] = time.time()
    log.info("AFK camera watch started")
    try:
        while time.time() - cam["asked"] < 60:
            t0 = time.time()
            try:
                if c is None:
                    host, port, pw = _obs_settings()
                    c = obsws_python.ReqClient(host=host, port=port, password=pw, timeout=5)
                r = c.get_source_screenshot(CAM, "jpg", 384, 216, 70)
                img = cv2.imdecode(np.frombuffer(base64.b64decode(r.image_data.split(",", 1)[1]), np.uint8), cv2.IMREAD_COLOR)
                if img is None:
                    raise ValueError("empty picture")
                h, w = img.shape[:2]
                net.setInputSize((w, h))
                _, faces = net.detect(img)
                cam["bright"], cam["size"] = round(float(img.mean()), 1), "%dx%d" % (w, h)   # for checks: black = camera off
                cam["faces"] = 0 if faces is None else len(faces)
                if cam["faces"]:
                    cam["last_face"] = time.time()
                cam["ok"], cam["err"] = True, ""
            except Exception as e:
                cam["ok"], cam["err"] = False, f"{type(e).__name__}: {str(e)[:120]}"
                try:
                    if c is not None:
                        c.disconnect()
                except Exception:
                    pass
                c = None
                time.sleep(4)
            time.sleep(max(0.0, 1.0 - (time.time() - t0)))
    finally:
        try:
            if c is not None:
                c.disconnect()
        except Exception:
            pass
        cam["running"] = False
        log.info("AFK camera watch stopped (nobody asked for a minute)")


def afk_reading() -> dict:
    cam["asked"] = time.time()
    if not cam["running"]:
        cam["running"] = True
        cam["last_face"] = None
        threading.Thread(target=cam_loop, name="afkcam", daemon=True).start()
        return {"ok": False, "face_age": -1, "err": "starting"}
    if not cam["ok"]:
        return {"ok": False, "face_age": -1, "err": cam["err"]}
    ref = cam["last_face"] or cam["started"] or time.time()
    return {"ok": True, "face_age": round(time.time() - ref, 1), "err": "", "bright": cam["bright"], "faces": cam["faces"], "size": cam["size"]}


class H(BaseHTTPRequestHandler):
    def _send(self, code, body, ctype="application/json", headers=None):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def _allowed(self) -> bool:
        if self.client_address[0] in ALLOWED:
            return True
        self._send(403, b"{}")
        return False

    def do_GET(self):  # noqa: N802
        if not self._allowed():
            return
        if self.path == "/health":
            self._send(200, json.dumps({"ok": state["loaded"], **state}).encode())
        elif self.path == "/afk":
            self._send(200, json.dumps(afk_reading()).encode())
        else:
            self._send(404, b"{}")

    def _body(self) -> dict:
        n = int(self.headers.get("Content-Length") or 0)
        return json.loads(self.rfile.read(min(n, 8192)) or b"{}")

    def do_POST(self):  # noqa: N802
        if not self._allowed():
            return
        try:
            if self.path == "/tts":
                text = str(self._body().get("text", "")).strip()[:MAX_CHARS]
                if not text:
                    return self._send(400, b'{"error": "no text"}')
                return self._send(200, speak(text), "audio/wav")
            if self.path == "/alertvoice":
                b = self._body()
                if "message" in b and not b.get("line"):
                    text = clean_message(b.get("message", ""))
                    if not text:
                        log.info("alert message dropped (filter or link)")
                        return self._send(204, b"", headers={"X-Said": "filtered"})
                    intro = alert_line(b.get("name", ""), b.get("intro", ""), "", b.get("fallback", "my friend")) if b.get("intro") else ""
                    text = (intro + " " + text).strip()   # his "{name} said" before the viewer's (cut) message
                else:
                    text = alert_line(b.get("name", ""), b.get("line", ""), b.get("recip", ""), b.get("fallback", "my friend"))
                    if not text:
                        return self._send(400, b'{"error": "no line"}')
                return self._send(200, speak(text), "audio/wav", {"X-Said": quote(text)})
            return self._send(404, b"{}")
        except Exception as e:
            log.exception("tts failed")
            self._send(500, json.dumps({"error": str(e)[:200]}).encode())

    def log_message(self, *a):
        pass


if __name__ == "__main__":
    log.info("listening on port %d for %s", PORT, ", ".join(sorted(ALLOWED)))
    ThreadingHTTPServer(("0.0.0.0", PORT), H).serve_forever()
