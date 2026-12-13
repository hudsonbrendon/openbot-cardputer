#!/usr/bin/env python3
"""Cardputer <-> OpenBot bridge.

OpenBot's automation API only listens on localhost, so the Cardputer talks to
this small LAN server instead. It also does the voice work the ESP32 can't:
speech-to-text with whisper.cpp and text-to-speech with macOS `say`.

Replies are plain text (no JSON) so the firmware needs no parser:
  GET  /agents                      -> "id\tname" per line
  POST /ask?agent=ID   body=text    -> delivery id
  POST /voice?agent=ID body=PCM     -> "delivery\ttranscript" (delivery empty if nothing heard)
  GET  /job?agent=ID&delivery=D     -> first line status, rest = answer
  GET  /speak?agent=ID&delivery=D   -> raw PCM s16le 16 kHz mono of the answer
  POST /new?agent=ID                -> "ok" (new chat)
  POST /pair?code=C                 -> the token, for the one-time code `bridge.py pair` prints (no token needed)
  GET  /history?agent=ID           -> last messages of the agent's chat, each "u" (you) or "a" (agent)
                                       + text, separated by \x1e
  GET  /avatar?agent=ID[&mood=M]    -> cache key, or 64x64 RGB565 frames of the agent's avatar in mood M
PCM in and out is signed 16-bit little-endian, 16 kHz, mono.
"""
import array
import hashlib
import hmac
import json
import os
import re
import secrets
import sqlite3
import struct
import subprocess
import threading
import time
import sys
import tempfile
import urllib.error
import urllib.request
import uuid
import wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, quote, urlparse

HOME = Path.home()
AUTO = Path(os.environ.get("OPENBOT_AUTOMATION_DIR", HOME / "Library/Application Support/OpenBot/automation"))
CONF = Path(os.environ.get("CARDPUTER_CONF", HOME / ".config/openbot-cardputer"))
PORT = int(os.environ.get("PORT", "8787"))
WHISPER = os.environ.get("WHISPER_CLI", "/opt/homebrew/bin/whisper-cli")
# Names whisper should spell right (yours, your agents', products you mention).
WHISPER_PROMPT = os.environ.get("WHISPER_PROMPT", "OpenBot, Cardputer, Home Assistant.")
MODEL = os.environ.get("WHISPER_MODEL", str(HOME / ".local/share/whisper/ggml-large-v3-turbo.bin"))
VOICE = os.environ.get("VOICE", "Luciana")
SPEAK_MAX = int(os.environ.get("SPEAK_MAX", "600"))
# Told to the agent with every message, so answers fit a 240x135 screen and a tiny speaker.
HINT = os.environ.get(
    "HINT",
    "\n\n[Mensagem enviada do Cardputer: responda curto, em texto simples, sem markdown, tabelas nem emoji.]",
)
DB = HOME / "Library/Application Support/OpenBot/openbot.db"
NODE = os.environ.get("NODE", "/opt/homebrew/bin/node")
AVATAR_BUILD = CONF / "avatar-build"  # made by setup.sh from the OpenBot app
AVATARS = CONF / "avatars"
MOODS = ("idle", "listen", "think", "wait", "talk", "fail")
RATE = 16000
MAX_AUDIO = RATE * 2 * 60  # 60 s
# whisper.cpp says these over silence or noise
HALLUCINATIONS = ("amara.org", "legendas pela comunidade", "obrigado por assistir", "inscreva-se")


PAIR_TTL = 600  # s a pairing code stays valid
PAIR_TRIES = 5  # wrong codes before it is thrown away
pair_lock = threading.Lock()
pair_misses, pair_seen = 0, 0.0  # wrong tries for the code written at time pair_seen


def new_pair_code():
    """A fresh 6-digit code for pairing a Cardputer; replaces the previous one."""
    global pair_misses
    code = f"{secrets.randbelow(10**6):06d}"
    f = CONF / "pair"
    CONF.mkdir(parents=True, exist_ok=True)
    f.write_text(code)
    f.chmod(0o600)
    pair_misses = 0
    return code


def redeem_pair_code(code):
    """The token if code is the current pairing code (then used up), else None."""
    global pair_misses, pair_seen
    f = CONF / "pair"
    with pair_lock:
        if not f.exists():
            return None
        if f.stat().st_mtime != pair_seen:  # a new code (written by `bridge.py pair`, another process)
            pair_misses, pair_seen = 0, f.stat().st_mtime
        if time.time() - f.stat().st_mtime > PAIR_TTL:
            f.unlink()
            return None
        if hmac.compare_digest(code.encode(), f.read_text().strip().encode()):
            f.unlink()
            return bridge_token()
        pair_misses += 1
        if pair_misses >= PAIR_TRIES:  # no guessing 1 in a million five times
            f.unlink()
        return None


def bridge_token():
    f = CONF / "token"
    if not f.exists():
        CONF.mkdir(parents=True, exist_ok=True)
        f.write_text(secrets.token_hex(16))
        f.chmod(0o600)
    return f.read_text().strip()


class OpenBotError(Exception):
    pass


def openbot(method, path, body=None):
    try:
        url = (AUTO / "url").read_text().strip()
        tok = (AUTO / "token").read_text().strip()
    except FileNotFoundError:
        raise OpenBotError("OpenBot fechado ou nenhum agente com Scripts locais")
    headers = {"authorization": f"Bearer {tok}"}
    data = None
    if body is not None:
        headers["content-type"] = "application/json"
        data = json.dumps(body).encode()
    req = urllib.request.Request(url + path, data=data, method=method, headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            raw = r.read()
            return json.loads(raw) if raw else None
    except urllib.error.HTTPError as e:
        try:
            msg = json.loads(e.read()).get("error")
        except Exception:
            msg = None
        raise OpenBotError(msg or f"OpenBot HTTP {e.code}")
    except urllib.error.URLError:
        raise OpenBotError("OpenBot nao responde")


def agent_path(agent):
    return "/v1/agents/" + quote(agent, safe="")


EMOJI = re.compile("[\U00010000-\U0010ffff☀-➿️‍]")


def plain(text):
    """Markdown answer -> text the little screen and `say` can handle."""
    t = text or ""
    t = re.sub(r"```[^\n]*\n?", "", t)
    t = re.sub(r"!?\[([^\]]*)\]\([^)]*\)", r"\1", t)
    t = re.sub(r"(\*\*|__|`)", "", t)
    t = re.sub(r"^\s{0,3}(#{1,6}|>)\s*", "", t, flags=re.M)
    t = re.sub(r"^\s*[-*+]\s+", "- ", t, flags=re.M)
    t = EMOJI.sub("", t)
    return re.sub(r"\n{3,}", "\n\n", t).strip()


def speakable(text, limit=SPEAK_MAX):
    t = re.sub(r"https?://\S+", "link", plain(text))
    t = re.sub(r"\s+", " ", t).strip()
    if len(t) <= limit:
        return t
    cut = t[:limit]
    end = max(cut.rfind(". "), cut.rfind("! "), cut.rfind("? "))
    return (cut[: end + 1] if end > limit // 3 else cut.rsplit(" ", 1)[0]) + " ... o resto está na tela."


def ask(agent, text):
    receipt = openbot("POST", agent_path(agent) + "/messages",
                      {"text": text + HINT, "clientMessageId": f"cardputer-{uuid.uuid4()}"})
    for d in receipt.get("deliveries", []):
        if d.get("recipientAgentId") == agent:
            return d["id"]
    raise OpenBotError("OpenBot nao enfileirou a mensagem")


def job(agent, delivery):
    base = agent_path(agent)
    d = openbot("GET", f"{base}/deliveries/{quote(delivery, safe='')}")
    status = d.get("status", "?")
    if status not in ("completed", "failed", "interrupted", "cancelled"):
        p = openbot("GET", f"{base}/pending")
        if any(p.get(k) for k in ("prompts", "approvals", "browserTakeovers")):
            status = "needs-person"
    answer = plain(d.get("answer") or "") or (d.get("error") or "")
    return status, answer[:4000]


render_lock = threading.Lock()


def avatar_dir(agent):
    """Folder with the agent's animated avatar (MOODS .bin files), rendered on first use."""
    db = sqlite3.connect(DB.as_uri() + "?mode=ro", uri=True)
    try:
        row = db.execute("select agent_json from projection_agents where agent_id = ?", (agent,)).fetchone()
    finally:
        db.close()
    if not row:
        raise OpenBotError("agente nao encontrado")
    a = json.loads(row[0])
    look = {"id": agent, "avatarSeed": a.get("avatarSeed"), "avatarHue": a.get("avatarHue"), "avatarColor": a.get("avatarColor")}
    key = hashlib.sha1(json.dumps(look, sort_keys=True).encode()).hexdigest()[:12]
    out = AVATARS / key
    with render_lock:
        if not all((out / f"{m}.bin").exists() for m in MOODS):
            subprocess.run([NODE, str(Path(__file__).parent / "avatar/render.mjs"), str(AVATAR_BUILD), json.dumps(look), str(out)],
                           check=True, timeout=180, capture_output=True)
    return key, out


HISTORY = 30  # messages (the Cardputer has ~150 KB of RAM to spare)


def history(agent):
    """The agent's main chat, as in the OpenBot window: your messages and its final answers."""
    db = sqlite3.connect(DB.as_uri() + "?mode=ro", uri=True)
    try:
        rows = db.execute(
            """select m.author, json_extract(m.message_json, '$.text') from projection_thread_messages m
               join projection_agents a on a.thread_id = m.thread_id
               where a.agent_id = ? and m.status = 'completed'
                 and ((m.author = 'user' and m.item_type is null) or (m.author = 'assistant' and m.item_type = 'agentMessage'))
               order by m.created_at desc, m.ordinal desc limit ?""", (agent, HISTORY)).fetchall()
    finally:
        db.close()
    out = []
    for author, text in reversed(rows):
        text = (text or "").replace(HINT, "").replace("\x1e", " ")
        text = plain(text) if author == "assistant" else text.strip()
        if text:
            out.append(("u" if author == "user" else "a") + text[:1200])
    return "\x1e".join(out)


FRAME = 64 * 64  # pixels; must match AV in the firmware


def delta(raw):
    """RGB565 frames -> first frame whole, then per frame only the runs of pixels that changed:
    u16 run count, then per run u16 start pixel, u16 length, the pixels. ~10x smaller (the
    face barely moves between frames), so every agent's face fits on the Cardputer."""
    a = array.array("H", raw)
    out = bytearray(raw[: FRAME * 2])
    for f in range(1, len(a) // FRAME):
        prev, cur = a[(f - 1) * FRAME: f * FRAME], a[f * FRAME: (f + 1) * FRAME]
        runs, i = [], 0
        while i < FRAME:
            if prev[i] == cur[i]:
                i += 1
                continue
            j, gap = i + 1, 0
            while j < FRAME and gap <= 2:  # bridge gaps of up to 2 same pixels: cheaper than a new run
                gap = gap + 1 if prev[j] == cur[j] else 0
                j += 1
            runs.append((i, j - gap))
            i = j
        out += struct.pack("<H", len(runs))
        for start, end in runs:
            out += struct.pack("<HH", start, end - start) + cur[start:end].tobytes()
    return bytes(out)


def undelta(data):
    """Inverse of delta(), for the self-check."""
    frame = array.array("H", data[: FRAME * 2])
    frames, pos = [frame.tobytes()], FRAME * 2
    while pos < len(data):
        (n,) = struct.unpack_from("<H", data, pos)
        pos += 2
        for _ in range(n):
            start, length = struct.unpack_from("<HH", data, pos)
            pos += 4
            frame[start: start + length] = array.array("H", data[pos: pos + length * 2])
            pos += length * 2
        frames.append(frame.tobytes())
    return b"".join(frames)


def normalize(pcm):
    a = array.array("h", pcm[: len(pcm) // 2 * 2])
    peak = max((abs(x) for x in a), default=0)
    if 0 < peak < 29000:
        g = 29000 / peak
        a = array.array("h", (max(-32768, min(32767, int(x * g))) for x in a))
    return a.tobytes(), peak


def transcribe(pcm):
    if len(pcm) < RATE * 2 * 0.4:  # under 0.4 s: a slip of the button
        return ""
    pcm, peak = normalize(pcm)
    if peak < 300:  # silence
        return ""
    with tempfile.NamedTemporaryFile(suffix=".wav") as f:
        with wave.open(f.name, "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(RATE)
            w.writeframes(pcm)
        out = subprocess.run(
            [WHISPER, "-m", MODEL, "-l", "pt", "-nt", "-np",
             "--prompt", WHISPER_PROMPT, "-f", f.name],
            capture_output=True, text=True, timeout=120,
        ).stdout
    text = " ".join(out.split())
    return "" if any(h in text.lower() for h in HALLUCINATIONS) else text


def tts(text):
    with tempfile.TemporaryDirectory() as d:
        aiff = os.path.join(d, "a.aiff")
        subprocess.run(["say", "-v", VOICE, "-o", aiff, text], check=True, timeout=120)
        return subprocess.run(
            ["ffmpeg", "-loglevel", "error", "-i", aiff, "-f", "s16le", "-ar", str(RATE), "-ac", "1", "pipe:1"],
            capture_output=True, check=True, timeout=120,
        ).stdout


class Handler(BaseHTTPRequestHandler):
    server_version = "OpenBotCardputer/1"

    def log_message(self, fmt, *args):
        sys.stderr.write("%s %s\n" % (self.address_string(), fmt % args))

    def reply(self, code, body, ctype="text/plain; charset=utf-8"):
        if isinstance(body, str):
            body = body.encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def body(self):
        if self.headers.get("Transfer-Encoding", "").lower() == "chunked":
            out = bytearray()
            while True:
                size = int(self.rfile.readline().split(b";")[0].strip() or b"0", 16)
                if size == 0:
                    self.rfile.readline()
                    return bytes(out)
                if len(out) + size > MAX_AUDIO:
                    raise ValueError("audio longo demais")
                out += self.rfile.read(size)
                self.rfile.readline()
        n = int(self.headers.get("Content-Length") or 0)
        if n > MAX_AUDIO:
            raise ValueError("corpo grande demais")
        return self.rfile.read(n)

    def route(self, method):
        url = urlparse(self.path)
        if method == "POST" and url.path == "/pair":
            tok = redeem_pair_code(parse_qs(url.query).get("code", [""])[0])
            return self.reply(200, tok) if tok else self.reply(403, "codigo invalido ou vencido (rode ./setup.sh pair)")
        auth = self.headers.get("Authorization", "")
        if not hmac.compare_digest(auth.encode(), f"Bearer {TOKEN}".encode()):
            return self.reply(401, "token invalido")
        q = {k: v[0] for k, v in parse_qs(url.query).items()}
        agent, delivery = q.get("agent", ""), q.get("delivery", "")
        try:
            if method == "GET" and url.path == "/agents":
                agents = openbot("GET", "/v1/agents")
                return self.reply(200, "".join(f"{a['id']}\t{a['name']}\n" for a in agents))
            if not agent:
                return self.reply(400, "falta agent")
            if method == "POST" and url.path == "/ask":
                text = self.body().decode("utf-8", "replace").strip()
                return self.reply(200, ask(agent, text)) if text else self.reply(400, "texto vazio")
            if method == "POST" and url.path == "/voice":
                text = transcribe(self.body())
                return self.reply(200, f"{ask(agent, text) if text else ''}\t{text}")
            if method == "GET" and url.path == "/job":
                status, answer = job(agent, delivery)
                return self.reply(200, f"{status}\n{answer}")
            if method == "GET" and url.path == "/speak":
                status, answer = job(agent, delivery)
                return self.reply(200, tts(speakable(answer)) if answer else b"", "application/octet-stream")
            if method == "GET" and url.path == "/history":
                return self.reply(200, history(agent))
            if method == "GET" and url.path == "/avatar":
                key, folder = avatar_dir(agent)
                mood = q.get("mood", "key")
                if mood == "key":  # changes when the avatar (or the file format, "-d1") changes
                    return self.reply(200, key + "-d1")
                if mood not in MOODS:
                    return self.reply(400, "mood desconhecido")
                packed = folder / f"{mood}.dlt"
                if not packed.exists():
                    packed.write_bytes(delta((folder / f"{mood}.bin").read_bytes()))
                return self.reply(200, packed.read_bytes(), "application/octet-stream")
            if method == "POST" and url.path == "/new":
                openbot("POST", agent_path(agent) + "/context/clear")
                return self.reply(200, "ok")
            return self.reply(404, "rota desconhecida")
        except OpenBotError as e:
            return self.reply(502, str(e))
        except Exception as e:  # keep the device informed instead of hanging
            self.log_message("erro: %r", e)
            return self.reply(500, f"erro no bridge: {e}")

    def do_GET(self):
        self.route("GET")

    def do_POST(self):
        self.route("POST")


TOKEN = ""


def main():
    if sys.argv[1:] == ["pair"]:
        bridge_token()
        print(new_pair_code())
        return
    global TOKEN
    TOKEN = bridge_token()
    # Bonjour ad so the Cardputer finds the Mac without a fixed IP.
    mdns = subprocess.Popen(["dns-sd", "-R", "OpenBot Cardputer", "_openbotcp._tcp", "local", str(PORT)],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    srv = ThreadingHTTPServer(("0.0.0.0", PORT), Handler)
    print(f"bridge on :{PORT}, token in {CONF / 'token'}", flush=True)
    try:
        srv.serve_forever()
    finally:
        mdns.terminate()


if __name__ == "__main__":
    main()
