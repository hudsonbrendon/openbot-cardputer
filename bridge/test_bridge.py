"""Run: python3 bridge/test_bridge.py  (no OpenBot needed; the voice part runs only where say + whisper-cli exist)."""
import http.client
import json
import os
import shutil
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

tmp = tempfile.mkdtemp()
os.environ["OPENBOT_AUTOMATION_DIR"] = tmp
os.environ["CARDPUTER_CONF"] = tmp
sys.path.insert(0, os.path.dirname(__file__))
import bridge  # noqa: E402

# face frames: delta() must give back the exact frames (still face, moving eyes, full change)
import array  # noqa: E402
import random  # noqa: E402

still = array.array("H", [0x0841] * bridge.FRAME)
moved = array.array("H", still)
moved[100:140] = array.array("H", [0xFFFF] * 40)
moved[4095] = 1
noise = array.array("H", (random.randrange(65536) for _ in range(bridge.FRAME)))
raw = (still + moved + still + noise + still).tobytes()
assert bridge.undelta(bridge.delta(raw)) == raw

assert bridge.plain("## Oi\n**negrito** e `code` [link](http://x) 🚀") == "Oi\nnegrito e code link"
long = "Frase um. " * 100
s = bridge.speakable(long)
assert len(s) < 700 and s.endswith("o resto está na tela."), s
assert bridge.speakable("veja https://a.b/c agora") == "veja link agora"

sent = []


class FakeOpenBot(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def send(self, obj):
        b = json.dumps(obj).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        assert self.headers["authorization"] == "Bearer obtok"
        if self.path == "/v1/agents":
            return self.send([{"id": "a1", "name": "Personal"}])
        if self.path.endswith("/pending"):
            return self.send({"prompts": [], "approvals": [], "browserTakeovers": []})
        return self.send({"status": "completed", "answer": "**Feito.** Luz da sala ligada."})

    def do_POST(self):
        sent.append(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
        self.send({"messageId": "m", "deliveries": [{"id": "d1", "recipientAgentId": "a1", "status": "queued"}]})


ob = ThreadingHTTPServer(("127.0.0.1", 0), FakeOpenBot)
threading.Thread(target=ob.serve_forever, daemon=True).start()
open(os.path.join(tmp, "url"), "w").write(f"http://127.0.0.1:{ob.server_port}")
open(os.path.join(tmp, "token"), "w").write("obtok")

bridge.TOKEN = bridge.bridge_token()
br = ThreadingHTTPServer(("127.0.0.1", 0), bridge.Handler)
threading.Thread(target=br.serve_forever, daemon=True).start()
H = {"Authorization": f"Bearer {bridge.TOKEN}"}


def call(method, path, body=None, headers=None):
    c = http.client.HTTPConnection("127.0.0.1", br.server_port, timeout=120)
    c.request(method, path, body=body, headers={**H, **(headers or {})})
    r = c.getresponse()
    return r.status, r.read()


assert call("GET", "/agents", headers={"Authorization": "Bearer nope"})[0] == 401
assert call("GET", "/agents") == (200, b"a1\tPersonal\n")

# pairing: a wrong code is refused, the right one gives the token once
code = bridge.new_pair_code()
assert call("POST", "/pair?code=000000" if code != "000000" else "/pair?code=111111", headers={"Authorization": ""})[0] == 403
assert call("POST", f"/pair?code={code}", headers={"Authorization": ""}) == (200, bridge.TOKEN.encode())
assert call("POST", f"/pair?code={code}", headers={"Authorization": ""})[0] == 403
code = bridge.new_pair_code()
for _ in range(5):
    call("POST", "/pair?code=x", headers={"Authorization": ""})
assert call("POST", f"/pair?code={code}", headers={"Authorization": ""})[0] == 403  # locked after 5 misses
assert call("POST", "/ask?agent=a1", "acende a luz".encode()) == (200, b"d1")
assert sent[-1]["text"].startswith("acende a luz")
assert call("GET", "/job?agent=a1&delivery=d1") == (200, "completed\nFeito. Luz da sala ligada.".encode())

if not (shutil.which("say") and shutil.which("whisper-cli")):
    sys.exit(print("ok (voice skipped: no say/whisper-cli)"))

# voice: spoken phrase -> chunked PCM, like the firmware sends it
pcm = bridge.tts("Acende a luz do escritório.")
chunks = b"".join(b"%x\r\n%s\r\n" % (len(pcm[i:i + 4096]), pcm[i:i + 4096]) for i in range(0, len(pcm), 4096))
st, body = call("POST", "/voice?agent=a1", chunks + b"0\r\n\r\n", {"Transfer-Encoding": "chunked"})
delivery, text = body.decode().split("\t")
assert st == 200 and delivery == "d1" and "luz" in text.lower(), body
st, audio = call("GET", "/speak?agent=a1&delivery=d1")
assert st == 200 and len(audio) > 16000, len(audio)  # > 0.5 s of speech
print("ok:", text)
