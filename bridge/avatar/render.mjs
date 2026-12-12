// Renders an OpenBot agent's animated avatar into raw RGB565 frames for the Cardputer.
// usage: node render.mjs <build dir> <agent json> <out dir>
// The build dir holds index.html, avatar.js (entry.js bundled) and assets/ (see setup.sh).
// Writes <out>/<mood>.bin: 64x64 frames, RGB565 little-endian, 10 per second.
import { spawn, execFileSync } from "node:child_process";
import { createServer } from "node:http";
import { mkdtempSync, mkdirSync, readFileSync, writeFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, extname } from "node:path";

const [build, agentJson, out] = process.argv.slice(2);
const agent = JSON.parse(agentJson);
const CHROME = process.env.CHROME ?? "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome";
const SIZE = 64, RENDER = 192, FPS = 10;
// The plush fills about 60% of its box; this crop keeps it and the "thinking" dots above it.
const CLIP = { x: 18, y: 4, width: 156, height: 156, scale: 1 };
// The moods OpenBot shows (PLUSH_MOODS / ACTIVITY_MOODS in the app), and how long each loop is.
const MOODS = {
  idle: [{ state: "idle", expression: null }, 40],
  listen: [{ state: "wide", expression: null }, 20],
  think: [{ state: "thinking", expression: "attentif" }, 30],
  wait: [{ state: "notify", expression: "curieux" }, 30],
  talk: [{ state: "idle", expression: "heureux" }, 30],
  fail: [{ state: "failed", expression: null }, 20],
};

const types = { ".html": "text/html", ".js": "text/javascript", ".webp": "image/webp" };
const server = createServer((req, res) => {
  try {
    const path = join(build, decodeURIComponent(new URL(req.url, "http://x").pathname));
    const body = readFileSync(path);
    res.writeHead(200, { "content-type": types[extname(path)] ?? "application/octet-stream" });
    res.end(body);
  } catch { res.writeHead(404).end(); }
});
await new Promise((r) => server.listen(0, "127.0.0.1", r));
const pagePort = server.address().port;

const profileDir = mkdtempSync(join(tmpdir(), "cardputer-avatar-"));
const chrome = spawn(CHROME, ["--headless=new", "--remote-debugging-port=0", `--user-data-dir=${profileDir}`,
  "--no-first-run", "--hide-scrollbars", "about:blank"], { stdio: ["ignore", "ignore", "pipe"] });
const wsUrl = await new Promise((resolve, reject) => {
  let err = "";
  chrome.stderr.on("data", (d) => { err += d; const m = /ws:\/\/[^\s]+/.exec(err); if (m) resolve(m[0]); });
  setTimeout(() => reject(new Error("Chrome did not start")), 20000);
});

const browser = new WebSocket(wsUrl);
await new Promise((r) => browser.addEventListener("open", r));
let nextId = 0;
const pending = new Map();
browser.addEventListener("message", (e) => {
  const msg = JSON.parse(e.data);
  if (msg.id && pending.has(msg.id)) { pending.get(msg.id)(msg); pending.delete(msg.id); }
});
const cdp = (method, params = {}, sessionId) => new Promise((resolve, reject) => {
  const id = ++nextId;
  pending.set(id, (m) => (m.error ? reject(new Error(m.error.message)) : resolve(m.result)));
  browser.send(JSON.stringify({ id, method, params, sessionId }));
});

try {
  const { targetId } = await cdp("Target.createTarget", { url: "about:blank" });
  const { sessionId } = await cdp("Target.attachToTarget", { targetId, flatten: true });
  const page = (m, p) => cdp(m, p, sessionId);
  await page("Emulation.setDeviceMetricsOverride", { width: RENDER, height: RENDER, deviceScaleFactor: 1, mobile: false });
  await page("Page.enable");
  await page("Page.navigate", { url: `http://127.0.0.1:${pagePort}/index.html` });
  for (let i = 0; i < 100; i++) {
    const r = await page("Runtime.evaluate", { expression: "typeof window.show", returnByValue: true });
    if (r.result.value === "function") break;
    await new Promise((r) => setTimeout(r, 100));
  }
  mkdirSync(out, { recursive: true });
  for (const [name, [mood, frames]] of Object.entries(MOODS)) {
    const r = await page("Runtime.evaluate", {
      expression: `JSON.stringify(window.show(${JSON.stringify(agent)}, ${JSON.stringify(mood)}, ${RENDER}))`, returnByValue: true,
    });
    if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description ?? "show() failed");
    await new Promise((r) => setTimeout(r, 1200)); // images load, state transition settles
    const dir = mkdtempSync(join(tmpdir(), `frames-${name}-`));
    const t0 = Date.now();
    for (let f = 0; f < frames; f++) {
      const wait = t0 + (f * 1000) / FPS - Date.now();
      if (wait > 0) await new Promise((r) => setTimeout(r, wait));
      const shot = await page("Page.captureScreenshot", { format: "png", clip: CLIP });
      writeFileSync(join(dir, `${String(f).padStart(4, "0")}.png`), Buffer.from(shot.data, "base64"));
    }
    execFileSync("ffmpeg", ["-loglevel", "error", "-y", "-framerate", String(FPS), "-i", join(dir, "%04d.png"),
      "-vf", `scale=${SIZE}:${SIZE}:flags=lanczos`, "-f", "rawvideo", "-pix_fmt", "rgb565le", join(out, `${name}.bin`)]);
    if (process.env.KEEP_PNG) execFileSync("cp", ["-R", dir, join(out, `${name}-png`)]);
    rmSync(dir, { recursive: true, force: true });
    if (name === "idle") writeFileSync(join(out, "profile.json"), r.result.value);
  }
} finally {
  browser.close();
  chrome.kill();
  server.close();
  // Chrome may still be writing its profile while it exits: retry, and never fail a finished render over a temp folder
  try { rmSync(profileDir, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 }); } catch {}
}

process.exit(0); // keep-alive sockets would hold the server open
