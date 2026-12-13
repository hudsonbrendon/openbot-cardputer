// OpenBot client for the M5Stack Cardputer.
// Talks to bridge/bridge.py on the Mac (found by Bonjour), which relays to OpenBot.
//
// Keys:  type + Enter = send      Tab = next agent        G0 (hold) = talk
//        fn+; / fn+. = scroll      fn+, / fn+/ = page      fn+` = stop/cancel
// Commands: /new  /wifi  /host IP[:port]  /vol 0-255  /falar (always speak answers)
#include <M5Cardputer.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <vector>
#if __has_include("secrets.h")
#include "secrets.h"  // optional: a token built in (otherwise the device pairs with the bridge)
#endif
#ifndef BRIDGE_TOKEN
#define BRIDGE_TOKEN ""
#endif

#define FW_VERSION "0.1.0"
String token;  // the bridge's token: from pairing (NVS), else BRIDGE_TOKEN

static const uint32_t RATE = 16000;
static const int W = 240, H = 135, LINE_H = 13, INPUT_Y = H - LINE_H - 1;
static const int PANEL = 72, CHAT_X = PANEL + 4, CHAT_W = W - CHAT_X - 9;  // agent panel on the left, chat on the right
static const int ROWS = (INPUT_Y - 4) / LINE_H;
static const int AV = 64;  // avatar frames: AV x AV RGB565, 10 per second (bridge/avatar/render.mjs)
static const uint16_t C_BG = 0x0841, C_BAR = 0x5B3D, C_ME = 0x9F3F, C_BOT = TFT_WHITE, C_SYS = 0xBDF7, C_ERR = 0xFA8A;

M5Canvas cv(&M5Cardputer.Display);
Preferences prefs;

struct Agent { String id, name; };
std::vector<Agent> agents;
int agentIdx = 0;

struct Row { String text; uint16_t color; };
std::vector<Row> rows;  // wrapped chat lines
int scrollBack = 0;     // rows hidden below the view

String input, host, status = "";
uint16_t port = 8787;
uint8_t volume = 180;
bool alwaysSpeak = false;

// what the agent's face shows; same moods as OpenBot's avatar
enum Mood { M_IDLE, M_LISTEN, M_THINK, M_WAIT, M_TALK, M_FAIL };
const char* MOODS[] = {"idle", "listen", "think", "wait", "talk", "fail"};
bool recording = false, speaking = false, fsOk = false;
uint32_t moodUntil = 0;  // a short M_FAIL or M_TALK after an answer
Mood moodAfter = M_IDLE;

// in-flight question
String pendingDelivery, pendingAgent;
bool pendingSpoken = false;
uint32_t pendingSince = 0, lastPoll = 0, lastInput = 0;

void command(const String& line);

// ---------- drawing ----------

// UTF-8 aware word wrap into rows
void addText(const String& text, uint16_t color) {
  Serial.println(text);  // mirror of the chat for debugging over USB
  cv.setFont(&fonts::efontJA_12);
  for (String para : [&] {
         std::vector<String> v; int s = 0;
         for (int i = 0; i <= (int)text.length(); i++)
           if (i == (int)text.length() || text[i] == '\n') { v.push_back(text.substring(s, i)); s = i + 1; }
         return v;
       }()) {
    String line;
    int i = 0;
    while (i < (int)para.length()) {
      int j = para.indexOf(' ', i);
      if (j < 0) j = para.length();
      String word = para.substring(i, j);
      String cand = line.length() ? line + " " + word : word;
      if (cv.textWidth(cand) <= CHAT_W) { line = cand; }
      else {
        if (line.length()) rows.push_back({line, color});
        line = "";
        // break long words between UTF-8 characters
        while (cv.textWidth(word) > CHAT_W) {
          int k = word.length();
          while (k > 1 && cv.textWidth(word.substring(0, k)) > CHAT_W) { do k--; while (k > 1 && (word[k] & 0xC0) == 0x80); }
          rows.push_back({word.substring(0, k), color});
          word = word.substring(k);
        }
        line = word;
      }
      i = j + 1;
    }
    rows.push_back({line, color});
  }
  while (rows.size() > 400) rows.erase(rows.begin());
  scrollBack = 0;
}

Mood currentMood() {
  if (recording) return M_LISTEN;
  if (speaking) return M_TALK;
  if (pendingDelivery.length()) return status.startsWith("aprovar") ? M_WAIT : M_THINK;
  if (millis() < moodUntil) return moodAfter;
  return M_IDLE;
}

String avDir(int i) { return "/av/" + agents[i].id.substring(agents[i].id.length() - 8); }
String avDir() { return agents.empty() ? String("") : avDir(agentIdx); }

String avOpen;  // face file being shown; cleared after a download so it is opened again

// Draws the agent's face, stepping at 10 fps. File (bridge delta()): first frame whole,
// then per frame: u16 run count, and per run u16 start pixel, u16 length, the pixels.
void drawAvatar(int x, int y) {
  static uint16_t frame[AV * AV];
  static File f;
  static bool ok = false;
  static uint32_t next = 0;
  String path = avDir() + "/" + MOODS[currentMood()] + ".dlt";
  if (path != avOpen) {
    if (f) f.close();
    f = fsOk && avDir().length() && LittleFS.exists(path) ? LittleFS.open(path, "r") : File();
    ok = f && f.read((uint8_t*)frame, sizeof(frame)) == sizeof(frame);
    avOpen = path;
    next = millis() + 100;
  }
  if (!ok) {  // no face yet: plain rounded square
    cv.fillRoundRect(x + 8, y + 8, AV - 16, AV - 16, 12, C_BAR);
    return;
  }
  if (millis() >= next) {
    next = millis() + 100;
    uint16_t runs;
    if (f.read((uint8_t*)&runs, 2) != 2) {  // end of the loop: back to the first frame
      f.seek(0);
      f.read((uint8_t*)frame, sizeof(frame));
    } else {
      for (int r = 0; r < runs; r++) {
        uint16_t at[2];
        f.read((uint8_t*)at, 4);
        if (at[0] + at[1] <= AV * AV) f.read((uint8_t*)(frame + at[0]), at[1] * 2);
      }
    }
  }
  cv.pushImage(x, y, AV, AV, (const lgfx::rgb565_t*)frame);
}

// Deletes the files in dir (all, or those ending in suffix), and dir itself when emptied.
void removeFiles(const String& dir, const char* suffix = "") {
  File d = LittleFS.open(dir);
  if (!d) return;
  std::vector<String> files;
  for (File f = d.openNextFile(); f; f = d.openNextFile()) {
    String p = dir + "/" + f.name();
    bool sub = f.isDirectory();
    f.close();
    if (sub) removeFiles(p, suffix);
    else if (p.endsWith(suffix)) files.push_back(p);
  }
  d.close();
  for (auto& f : files) LittleFS.remove(f);
  if (!*suffix) LittleFS.rmdir(dir);
}

// Wraps text into at most maxLines lines of width w, from (x, y).
void drawWrapped(const String& text, int x, int y, int w, int maxLines) {
  String line;
  int n = 0, i = 0;
  while (i <= (int)text.length() && n < maxLines) {
    int j = text.indexOf(' ', i);
    if (j < 0) j = text.length();
    String word = text.substring(i, j);
    String cand = line.length() ? line + " " + word : word;
    if (cv.textWidth(cand) > w && line.length()) { cv.drawString(line, x, y + n++ * LINE_H); line = word; }
    else line = cand;
    i = j + 1;
  }
  if (n < maxLines && line.length()) cv.drawString(line, x, y + n * LINE_H);
}

void draw() {
  cv.fillSprite(C_BG);
  cv.setFont(&fonts::efontJA_12);
  // agent panel: face, name, state
  drawAvatar((PANEL - AV) / 2, 2);
  cv.setTextDatum(top_center);
  cv.setTextColor(TFT_WHITE, C_BG);
  String name = agents.empty() ? String("OpenBot") : agents[agentIdx].name;
  int nameLines = cv.textWidth(name) > PANEL - 2 ? 2 : 1;
  drawWrapped(name, PANEL / 2, 68, PANEL - 2, nameLines);  // "Guardião da / Casa"
  cv.setTextColor(C_SYS, C_BG);
  String state = WiFi.status() != WL_CONNECTED ? String("sem Wi-Fi") : status;
  cv.setTextDatum(top_left);
  if (state.length()) drawWrapped(state, 2, 69 + nameLines * LINE_H, PANEL - 4, 4 - nameLines);
  cv.setTextDatum(top_center);
  cv.drawString(String(M5.Power.getBatteryLevel()) + "%", PANEL / 2, H - LINE_H);
  cv.drawFastVLine(PANEL, 0, H, C_BAR);
  // chat
  cv.setTextDatum(top_left);
  int last = (int)rows.size() - scrollBack;
  int first = max(0, last - ROWS);
  for (int r = first, y = 2; r < last; r++, y += LINE_H) {
    cv.setTextColor(rows[r].color, C_BG);
    cv.drawString(rows[r].text, CHAT_X, y);
  }
  cv.setTextColor(C_SYS, C_BG);
  cv.setTextDatum(top_right);
  if (first > 0) cv.drawString("^", W - 2, 2);
  if (scrollBack) cv.drawString("v", W - 2, INPUT_Y - LINE_H);
  // input
  cv.drawFastHLine(PANEL, INPUT_Y - 2, W - PANEL, C_BAR);
  cv.setTextDatum(top_left);
  cv.setTextColor(C_ME, C_BG);
  String shown = "> " + input + ((millis() / 500) % 2 ? "_" : " ");
  while (cv.textWidth(shown) > CHAT_W) shown = "<" + shown.substring(2);
  cv.drawString(shown, CHAT_X, INPUT_Y);
  cv.pushSprite(0, 0);
}

void say(const String& t, uint16_t c = C_SYS) { addText(t, c); draw(); }

// ---------- network ----------

String baseUrl() { return "http://" + host + ":" + String(port); }

int bridgeOnce(const char* method, const String& path, const String& body, String& out, uint32_t timeout = 30000) {
  HTTPClient http;
  http.setConnectTimeout(1500);  // LAN: an answer takes milliseconds
  http.setTimeout(timeout);
  http.begin(baseUrl() + path);
  http.addHeader("Authorization", "Bearer " + token);
  int code = strcmp(method, "POST") == 0 ? http.POST(body) : http.GET();
  out = code > 0 ? http.getString() : http.errorToString(code);
  http.end();
  return code;
}

// Sometimes the router accepts the Cardputer after a reset but forwards nothing to or from it
// for minutes (no ARP either way; the Mac cannot even ping it). Joining again fixes that.
void rejoinWifi() {
  Serial.println("bridge mudo: entrando no Wi-Fi de novo");
  status = "religando Wi-Fi";
  draw();
  WiFi.disconnect();
  delay(300);
  WiFi.reconnect();
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);
  status = "";
}

// Retries connection errors only (never resend after a timeout: no duplicate messages).
int bridge(const char* method, const String& path, const String& body, String& out) {
  int code = -1;
  for (int i = 0; i < 4 && code == HTTPC_ERROR_CONNECTION_REFUSED; i++) {  // a rejoin is sometimes stuck too
    if (i) rejoinWifi();
    code = bridgeOnce(method, path, body, out);
  }
  return code;
}

bool findBridge() {
  prefs.begin("cp", true);
  String saved = prefs.getString("host", "");
  prefs.end();
  if (saved.length()) {
    int c = saved.indexOf(':');
    host = c > 0 ? saved.substring(0, c) : saved;
    port = c > 0 ? saved.substring(c + 1).toInt() : 8787;
    return true;
  }
  status = "procurando Mac";
  draw();
  for (int tries = 0; tries < 5; tries++) {
    int n = MDNS.queryService("openbotcp", "tcp");
    for (int i = 0; i < n; i++)
      if (MDNS.IP(i) != IPAddress(0, 0, 0, 0)) {  // the answer sometimes comes without its address
        host = MDNS.IP(i).toString(); port = MDNS.port(i); status = "";
        prefs.begin("cp", false); prefs.putString("last", host + ":" + String(port)); prefs.end();
        return true;
      }
    delay(500);
  }
  status = "";
  prefs.begin("cp", true);
  String last = prefs.getString("last", "");
  prefs.end();
  if (!last.length()) return false;
  int c = last.indexOf(':');  // Bonjour silent: last address that worked
  host = last.substring(0, c);
  port = last.substring(c + 1).toInt();
  return true;
}

void ensureAvatar(int i);
void pair();
void nextAgent();
void loadHistory();

void loadAgents() {
  String out;
  int code = bridge("GET", "/agents", "", out);
  if (code == 401) { pair(); code = bridge("GET", "/agents", "", out); }
  if (code != 200) { say("Bridge: " + out, C_ERR); return; }
  agents.clear();
  int s = 0;
  while (s < (int)out.length()) {
    int e = out.indexOf('\n', s);
    if (e < 0) e = out.length();
    int t = out.indexOf('\t', s);
    if (t > s && t < e) agents.push_back({out.substring(s, t), out.substring(t + 1, e)});
    s = e + 1;
  }
  prefs.begin("cp", true);
  String last = prefs.getString("agent", "");
  prefs.end();
  agentIdx = 0;
  for (int i = 0; i < (int)agents.size(); i++) if (agents[i].id == last) agentIdx = i;
  if (agents.empty()) { say("Nenhum agente com 'Scripts locais' ligado no OpenBot.", C_ERR); return; }
  // every agent's face now (~150 KB each), so Tab never waits for a download
  for (int i = 0; i < (int)agents.size(); i++) {
    status = "rostos " + String(i + 1) + "/" + String(agents.size());
    draw();
    ensureAvatar(i);
  }
  status = "";
  loadHistory();
}

// Downloads agent i's face (6 moods) when missing or changed; the bridge renders it with
// OpenBot's own avatar library, so it is the same face as in the app.
void ensureAvatar(int i) {
  if (!fsOk) return;
  String id = agents[i].id, dir = avDir(i), key;
  int code = bridgeOnce("GET", "/avatar?agent=" + id, "", key, 240000);  // a new face takes ~40 s to render on the Mac
  if (code != 200) { Serial.printf("avatar: %d %s\n", code, key.c_str()); return; }
  key.trim();
  File k = LittleFS.open(dir + "/key", "r");
  bool same = k && k.readString() == key;
  if (k) k.close();
  for (int m = 0; same && m < 6; m++) same = LittleFS.exists(dir + "/" + MOODS[m] + ".dlt");
  if (same) return;
  removeFiles(dir);
  LittleFS.mkdir("/av");
  LittleFS.mkdir(dir);
  static uint8_t buf[4096];
  for (int m = 0; m < 6; m++) {
    HTTPClient http;
    http.setTimeout(30000);
    http.begin(baseUrl() + "/avatar?agent=" + id + "&mood=" + MOODS[m]);
    http.addHeader("Authorization", "Bearer " + token);
    bool ok = http.GET() == 200;
    int left = ok ? http.getSize() : 0;
    String path = dir + "/" + MOODS[m] + ".dlt";
    File f = LittleFS.open(path, "w");
    WiFiClient* st = http.getStreamPtr();
    while (ok && f && left > 0) {
      int n = st->readBytes(buf, min(left, (int)sizeof(buf)));
      ok = n > 0 && f.write(buf, n) == (size_t)n;
      left -= n;
    }
    if (f) f.close();
    http.end();
    if (!ok || left) { LittleFS.remove(path); say("Falha baixando o rosto de " + agents[i].name, C_ERR); return; }
  }
  k = LittleFS.open(dir + "/key", "w");
  k.print(key);
  k.close();
  avOpen = "";
  Serial.printf("avatar ok, livre %u KB\n", (LittleFS.totalBytes() - LittleFS.usedBytes()) / 1024);
}

// The agent's chat as in the OpenBot window, so switching agents brings its conversation along.
void loadHistory() {
  String out;
  rows.clear();
  scrollBack = 0;
  draw();  // face and name change at once; the chat follows
  if (bridge("GET", "/history?agent=" + agents[agentIdx].id, "", out) != 200) { say("Historico: " + out, C_ERR); return; }
  int s = 0;
  while (s < (int)out.length()) {
    int e = out.indexOf('\x1e', s);
    if (e < 0) e = out.length();
    if (e > s + 1) addText(out.substring(s + 1, e), out[s] == 'u' ? C_ME : C_BOT);
    s = e + 1;
  }
  say("-- " + agents[agentIdx].name + " --");
}

void startWaiting(const String& delivery, bool spoken) {
  pendingDelivery = delivery;
  pendingAgent = agents[agentIdx].id;
  pendingSpoken = spoken;
  pendingSince = millis();
  lastPoll = 0;
}

void send(const String& text) {
  if (agents.empty()) { loadAgents(); if (agents.empty()) return; }
  addText(text, C_ME);
  String out;
  int code = bridge("POST", "/ask?agent=" + agents[agentIdx].id, text, out);
  if (code == 200) startWaiting(out, alwaysSpeak);
  else say("Erro: " + out, C_ERR);
}

// ---------- audio ----------

bool sendChunk(WiFiClient& c, const int16_t* d, size_t samples) {
  size_t n = samples * 2;
  c.printf("%x\r\n", n);
  return c.write((const uint8_t*)d, n) == n && c.print("\r\n") == 2;
}

// Hold G0 to talk: audio streams to the bridge while it is recorded.
void talk() {
  if (agents.empty()) { loadAgents(); if (agents.empty()) return; }
  WiFiClient c;
  if (!c.connect(host.c_str(), port, 3000)) { say("Bridge fora do ar", C_ERR); return; }
  c.print("POST /voice?agent=" + agents[agentIdx].id + " HTTP/1.1\r\nHost: " + host +
          "\r\nAuthorization: Bearer " + token + "\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n");
  M5.Speaker.end();
  M5.Mic.begin();
  recording = true;
  static int16_t buf[3][1024];  // ring of 3: when record(i) returns, buffer i-2 is full
  uint32_t t0 = millis();
  size_t i = 0;
  bool ok = true;
  while (ok && M5Cardputer.BtnA.isPressed() && millis() - t0 < 30000) {
    M5.Mic.record(buf[i % 3], 1024, RATE);
    if (i >= 2) ok = sendChunk(c, buf[(i - 2) % 3], 1024);
    if (i % 2 == 0) {
      int32_t peak = 0;
      for (int k = 0; k < 1024; k += 8) peak = max(peak, (int32_t)abs(buf[(i + 1) % 3][k]));
      status = "REC " + String((millis() - t0) / 1000) + "s " + String("||||||||").substring(0, min(8, (int)(peak / 1500)));
      draw();
    }
    i++;
    M5Cardputer.update();
  }
  while (M5.Mic.isRecording()) delay(1);
  recording = false;
  for (size_t k = (i >= 2 ? i - 2 : 0); ok && k < i; k++) ok = sendChunk(c, buf[k % 3], 1024);
  M5.Mic.end();
  M5.Speaker.begin();
  M5.Speaker.setVolume(volume);
  c.print("0\r\n\r\n");
  status = "transcrevendo";
  draw();
  // response: skip headers, body is "delivery\ttranscript"
  String resp;
  uint32_t t1 = millis();
  while ((c.connected() || c.available()) && millis() - t1 < 60000) {
    while (c.available()) resp += (char)c.read();
    delay(5);
  }
  c.stop();
  status = "";
  int b = resp.indexOf("\r\n\r\n");
  String body = b >= 0 ? resp.substring(b + 4) : "";
  if (!resp.startsWith("HTTP/1.0 200") && !resp.startsWith("HTTP/1.1 200")) { say("Erro: " + (body.length() ? body : String("sem resposta")), C_ERR); return; }
  int t = body.indexOf('\t');
  String delivery = body.substring(0, t), text = body.substring(t + 1);
  if (!delivery.length()) { moodAfter = M_FAIL; moodUntil = millis() + 3000; say("Nao entendi, tenta de novo.", C_ERR); return; }
  addText(text, C_ME);
  startWaiting(delivery, true);
}

// Streams the spoken answer; ` (fn) or G0 stops it.
void speak(const String& agent, const String& delivery) {
  HTTPClient http;
  http.setTimeout(60000);
  http.begin(baseUrl() + "/speak?agent=" + agent + "&delivery=" + delivery);
  http.addHeader("Authorization", "Bearer " + token);
  status = "falando";
  speaking = true;
  draw();
  if (http.GET() == 200) {
    WiFiClient* s = http.getStreamPtr();
    int left = http.getSize();
    static int16_t buf[3][2048];
    size_t i = 0;
    M5.Speaker.setVolume(volume);
    while (left > 0) {
      int n = s->readBytes((uint8_t*)buf[i % 3], min(left, (int)sizeof(buf[0])));
      if (n <= 0) break;
      left -= n;
      M5.Speaker.playRaw(buf[i % 3], n / 2, RATE, false, 1, 0);
      i++;
      M5Cardputer.update();
      draw();
      if (M5Cardputer.BtnA.isPressed() || (M5Cardputer.Keyboard.isKeyPressed('`') && M5Cardputer.Keyboard.keysState().fn)) { M5.Speaker.stop(0); break; }
    }
    while (M5.Speaker.isPlaying(0)) { M5Cardputer.update(); if (M5Cardputer.BtnA.isPressed()) M5.Speaker.stop(0); draw(); delay(20); }
  }
  http.end();
  speaking = false;
  status = "";
}

void poll() {
  if (!pendingDelivery.length() || millis() - lastPoll < 1500) return;
  lastPoll = millis();
  String out;
  int code = bridge("GET", "/job?agent=" + pendingAgent + "&delivery=" + pendingDelivery, "", out);
  int nl = out.indexOf('\n');
  String st = nl >= 0 ? out.substring(0, nl) : out, answer = nl >= 0 ? out.substring(nl + 1) : "";
  if (code != 200) { status = "bridge?"; return; }
  if (st == "needs-person") { status = "aprovar no OpenBot"; return; }
  if (st != "completed" && st != "failed" && st != "interrupted" && st != "cancelled") {  // queued, starting, running...
    status = "pensando " + String((millis() - pendingSince) / 1000) + "s";
    return;
  }
  status = "";
  String d = pendingDelivery, a = pendingAgent;
  pendingDelivery = "";
  moodAfter = st == "completed" ? M_TALK : M_FAIL;
  moodUntil = millis() + 3000;
  if (st == "completed") {
    addText(answer.length() ? answer : String("(sem resposta)"), C_BOT);
    lastInput = millis();
    M5Cardputer.Display.setBrightness(120);
    draw();
    if (pendingSpoken && answer.length()) speak(a, d);
  } else {
    say(st + (answer.length() ? ": " + answer : String("")), C_ERR);
  }
}

// ---------- keyboard ----------

// Keys pressed since the last call. The library's isChange()/word repeat held keys
// whenever any other key is released (Shift+A, release Shift first -> "Aa").
struct Press { String chars; bool del = false, enter = false, tab = false, fn = false; };
Press newPresses() {
  static std::vector<Point2D_t> prev;
  Press p;
  auto& kb = M5Cardputer.Keyboard;
  const auto& now = kb.keyList();
  auto& st = kb.keysState();
  p.fn = st.fn;
  bool upper = st.shift || st.ctrl || kb.capslocked();
  for (const auto& k : now) {
    bool held = false;
    for (const auto& q : prev) if (q == k) held = true;
    if (held) continue;
    KeyValue_t v = kb.getKeyValue(k);
    switch ((uint8_t)v.value_first) {
      case KEY_BACKSPACE: p.del = true; break;
      case KEY_ENTER: p.enter = true; break;
      case KEY_TAB: p.tab = true; break;
      case KEY_FN: case KEY_LEFT_SHIFT: case KEY_LEFT_CTRL: case KEY_OPT: case KEY_LEFT_ALT: break;
      default: p.chars += upper ? v.value_second : v.value_first;
    }
  }
  prev = now;
  return p;
}
bool any(const Press& p) { return p.chars.length() || p.del || p.enter || p.tab; }

// "WIFI <ssid>\t<password>" on the USB serial saves the network and restarts,
// for passwords that are hard to type on the little keyboard.
void serialProvision() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\n') { if (c != '\r' && line.length() < 200) line += c; continue; }
    if (line.startsWith("WIFI ") && line.indexOf('\t') > 5) {
      int t = line.indexOf('\t');
      prefs.begin("cp", false);
      prefs.putString("ssid", line.substring(5, t));
      prefs.putString("pass", line.substring(t + 1));
      prefs.end();
      Serial.println("wifi salvo, reiniciando");
      delay(200);
      ESP.restart();
    }
    if (line.startsWith("TOKEN ")) {  // the bridge's token, instead of pairing
      token = line.substring(6);
      prefs.begin("cp", false); prefs.putString("token", token); prefs.end();
      Serial.println("token salvo");
    }
    if (line == "STATUS") {
      Serial.printf("firmware %s\n", FW_VERSION);
      Serial.printf("wifi status %d ip %s gw %s rssi %d bridge %s:%u\n", WiFi.status(), WiFi.localIP().toString().c_str(),
                    WiFi.gatewayIP().toString().c_str(), WiFi.RSSI(), host.c_str(), port);
      Serial.printf("display %dx%d rotation %d board %d\n", M5.Display.width(), M5.Display.height(), M5.Display.getRotation(), (int)M5.getBoard());
      WiFiClient c;
      Serial.printf("tcp bridge: %d, tcp gateway:80: %d\n", c.connect(host.c_str(), port, 3000), (c.stop(), c.connect(WiFi.gatewayIP(), 80, 3000)));
      c.stop();
    }
    if (line.startsWith("TYPE ")) {  // as if typed + Enter (for testing over USB)
      String l = line.substring(5);
      if (l.startsWith("/")) command(l); else if (!pendingDelivery.length()) send(l);
    }
    if (line == "SHOT") {  // screen as hex RGB565 rows, to check the layout from the Mac
      Serial.printf("SHOT %d %d\n", W, H);
      for (int y = 0; y < H; y++) {
        String row;
        for (int x = 0; x < W; x++) { char h[5]; snprintf(h, 5, "%04x", cv.readPixel(x, y)); row += h; }
        Serial.println(row);
      }
      Serial.println("SHOT END");
    }
    if (line == "NEXT" && !agents.empty() && !pendingDelivery.length()) nextAgent();  // same as Tab
    if (line == "RETRY") { findBridge() ? loadAgents() : say("Sem bridge", C_ERR); }
    line = "";
  }
}

// ---------- Wi-Fi setup on the device ----------

String readLine(const String& title, bool secret) {
  String s;
  for (;;) {
    cv.fillSprite(C_BG);
    cv.setTextDatum(top_left);
    cv.setTextColor(C_SYS, C_BG);
    cv.drawString(title, 4, 10);
    cv.setTextColor(TFT_WHITE, C_BG);
    String shown = secret ? String("") : s;
    if (secret) for (size_t k = 0; k < s.length(); k++) shown += '*';
    cv.drawString(shown + "_", 4, 40);
    cv.setTextColor(C_SYS, C_BG);
    cv.drawString("Enter confirma", 4, 110);
    cv.pushSprite(0, 0);
    M5Cardputer.update();
    serialProvision();
    Press k = newPresses();
    s += k.chars;
    if (k.del && s.length()) s.remove(s.length() - 1);
    if (k.enter) return s;
    delay(10);
  }
}

void wifiSetup() {
  cv.fillSprite(C_BG);
  cv.setTextColor(C_SYS, C_BG);
  cv.drawString("Procurando redes Wi-Fi...", 4, 10);
  cv.pushSprite(0, 0);
  WiFi.disconnect();  // a scan fails (-2) while a connection attempt is running
  delay(200);
  int n = -1;
  for (int t = 0; t < 3 && n < 0; t++) n = WiFi.scanNetworks();
  Serial.printf("wifi setup: %d redes\n", n);
  int sel = 0;
  for (;;) {
    cv.fillSprite(C_BG);
    cv.setTextColor(C_SYS, C_BG);
    cv.drawString("Wi-Fi  (; . move, Enter)", 4, 1);
    int start = max(0, min(sel - 3, n - 8));
    for (int i = start; i < min(n, start + 8); i++) {
      cv.setTextColor(i == sel ? TFT_BLACK : TFT_WHITE, i == sel ? C_ME : C_BG);
      cv.drawString(WiFi.SSID(i) + "  " + String(WiFi.RSSI(i)), 4, 16 + (i - start) * LINE_H);
      if (i == sel) { static int logged = -1; if (logged != i) { logged = i; Serial.printf("rede %s rssi %d auth %d\n", WiFi.SSID(i).c_str(), WiFi.RSSI(i), WiFi.encryptionType(i)); } }
    }
    if (n <= 0) { cv.setTextColor(C_ERR, C_BG); cv.drawString("Nenhuma rede. Enter tenta de novo", 4, 30); }
    cv.pushSprite(0, 0);
    M5Cardputer.update();
    serialProvision();
    {
      Press k = newPresses();
      for (char ch : k.chars) { if (ch == ';' && sel > 0) sel--; if (ch == '.' && sel < n - 1) sel++; }
      if (k.enter) {
        if (n <= 0) { WiFi.disconnect(); delay(200); n = WiFi.scanNetworks(); continue; }
        String ssid = WiFi.SSID(sel);
        String pass = WiFi.encryptionType(sel) == WIFI_AUTH_OPEN ? String("") : readLine("Senha de " + ssid, true);
        prefs.begin("cp", false);
        prefs.putString("ssid", ssid);
        prefs.putString("pass", pass);
        prefs.end();
        return;
      }
    }
    delay(10);
  }
}

uint8_t lastDisconnect = 0;  // esp-idf wifi_err_reason_t, for the error message

bool connectWifi() {
  static bool hooked = false;
  if (!hooked) {
    hooked = true;
    WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) {
      if (info.wifi_sta_disconnected.reason == 8) return;  // ASSOC_LEAVE: our own disconnect()
      lastDisconnect = info.wifi_sta_disconnected.reason;
      Serial.printf("wifi desconectou, motivo %u\n", lastDisconnect);
    }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  }
  lastDisconnect = 0;
  prefs.begin("cp", true);
  String ssid = prefs.getString("ssid", ""), pass = prefs.getString("pass", "");
  prefs.end();
  if (!ssid.length()) return false;
  Serial.printf("wifi '%s': senha com %u caracteres\n", ssid.c_str(), pass.length());
  WiFi.begin(ssid.c_str(), pass.c_str());
  status = "conectando";
  uint8_t why = 0;
  for (int i = 0; i < 80 && WiFi.status() != WL_CONNECTED; i++) {
    draw(); serialProvision(); delay(250);
    if (lastDisconnect) {  // this router sometimes rejects the first handshake after a reset: try again
      why = lastDisconnect;
      lastDisconnect = 0;
      WiFi.disconnect();
      delay(300);
      WiFi.begin(ssid.c_str(), pass.c_str());
    }
  }
  if (why) lastDisconnect = why;  // the reason, for the message below
  status = "";
  wl_status_t st = WiFi.status();
  Serial.printf("wifi '%s': status %d\n", ssid.c_str(), st);
  if (st == WL_CONNECTED) return true;
  // 15/202/204: handshake failed = wrong password; 201: network not found
  bool badPass = st == WL_CONNECT_FAILED || lastDisconnect == 15 || lastDisconnect == 202 || lastDisconnect == 204;
  say(badPass ? "Senha errada para " + ssid + " (" + String(pass.length()) + " caracteres)."
      : st == WL_NO_SSID_AVAIL || lastDisconnect == 201 ? "Rede " + ssid + " nao encontrada (so 2,4 GHz)."
      : "Nao conectou em " + ssid + " (motivo " + String(lastDisconnect) + ").", C_ERR);
  delay(2500);
  return false;
}

// Gets the bridge's token with the one-time code that `./setup.sh pair` shows on the Mac.
void pair() {
  for (;;) {
    String code = readLine("Codigo de pareamento (no Mac: ./setup.sh pair)", false);
    code.trim();
    HTTPClient http;
    http.setConnectTimeout(1500);
    http.begin(baseUrl() + "/pair?code=" + code);
    int st = http.POST("");
    String out = st > 0 ? http.getString() : http.errorToString(st);
    http.end();
    if (st == 200 && out.length() >= 16) {
      token = out;
      prefs.begin("cp", false); prefs.putString("token", token); prefs.end();
      say("Pareado com o bridge.");
      return;
    }
    say("Pareamento: " + out, C_ERR);
    delay(1500);
  }
}

void connectAll() {
  WiFi.mode(WIFI_STA);
  while (!connectWifi()) { wifiSetup(); }
  MDNS.begin("cardputer-openbot");
  if (!findBridge()) { say("Nao achei o bridge no Mac. Rode o bridge ou use /host IP", C_ERR); return; }
  say("Bridge em " + host + ":" + String(port));
  if (!token.length()) pair();
  loadAgents();
}

// ---------- input ----------

void command(const String& line) {
  if (line == "/new") {
    String out;
    if (!agents.empty() && bridge("POST", "/new?agent=" + agents[agentIdx].id, "", out) == 200) { rows.clear(); say("Nova conversa."); }
    else say("Erro: " + out, C_ERR);
  } else if (line == "/wifi") {
    WiFi.disconnect(true);
    prefs.begin("cp", false); prefs.remove("ssid"); prefs.end();
    connectAll();
  } else if (line.startsWith("/host")) {
    String h = line.substring(5); h.trim();
    prefs.begin("cp", false); prefs.putString("host", h); prefs.end();  // empty = back to Bonjour
    findBridge() ? loadAgents() : say("Sem bridge", C_ERR);
  } else if (line.startsWith("/vol")) {
    volume = constrain(line.substring(4).toInt(), 0, 255);
    prefs.begin("cp", false); prefs.putUChar("vol", volume); prefs.end();
    M5.Speaker.setVolume(volume);
    M5.Speaker.tone(880, 120);
    say("Volume " + String(volume));
  } else if (line == "/falar") {
    alwaysSpeak = !alwaysSpeak;
    say(alwaysSpeak ? "Vou falar todas as respostas." : "Falo so quando voce perguntar por voz.");
  } else say("Comandos: /new /wifi /host IP /vol N /falar", C_SYS);
}

void nextAgent() {  // the face is already on the device (loadAgents): only the chat is fetched
  agentIdx = (agentIdx + 1) % agents.size();
  prefs.begin("cp", false); prefs.putString("agent", agents[agentIdx].id); prefs.end();
  loadHistory();
}

void handleKeys() {
  Press k = newPresses();
  if (!any(k)) return;
  lastInput = millis();
  M5Cardputer.Display.setBrightness(120);
  if (k.fn) {
    for (char ch : k.chars) {
      int top = max(0, (int)rows.size() - ROWS);
      if (ch == ';') scrollBack = min(scrollBack + 3, top);            // fn+up/down: 3 lines
      if (ch == '.') scrollBack = max(0, scrollBack - 3);
      if (ch == ',') scrollBack = min(scrollBack + ROWS - 1, top);     // fn+left/right: a page
      if (ch == '/') scrollBack = max(0, scrollBack - ROWS + 1);
      if (ch == '`' && pendingDelivery.length()) { pendingDelivery = ""; status = ""; say("Parei de esperar (o agente segue no OpenBot)."); }
    }
    return;
  }
  if (k.tab && pendingDelivery.length()) say("Aguarde a resposta antes de trocar (fn+` cancela).", C_SYS);
  else if (k.tab && agents.size() < 2) say("So este agente tem 'Scripts locais' ligado no OpenBot.", C_SYS);
  else if (k.tab) nextAgent();
  input += k.chars;
  if (k.del && input.length()) input.remove(input.length() - 1);
  if (k.enter && input.length()) {
    String line = input;
    input = "";
    line.trim();
    if (line.startsWith("/")) command(line);
    else if (pendingDelivery.length()) say("Aguarde a resposta (fn+` cancela).", C_SYS);
    else send(line);
  }
}

void setup() {
  Serial.begin(115200);
  while (!Serial && millis() < 3000) delay(10);  // give a USB host time to attach for the log
  auto cfg = M5.config();
  M5Cardputer.begin(cfg, true);
  // Landscape, keyboard below. The rotation number for that differs between M5GFX versions.
  if (M5Cardputer.Display.width() < M5Cardputer.Display.height()) M5Cardputer.Display.setRotation(M5Cardputer.Display.getRotation() ^ 1);
  Serial.printf("display %dx%d rotation %d\n", M5Cardputer.Display.width(), M5Cardputer.Display.height(), M5Cardputer.Display.getRotation());
  M5Cardputer.Display.setBrightness(120);
  cv.setColorDepth(16);  // the face needs real colors; 65 KB
  cv.createSprite(W, H);
  cv.setFont(&fonts::efontJA_12);
  prefs.begin("cp", true);
  volume = prefs.getUChar("vol", 180);
  prefs.end();
  M5.Speaker.setVolume(volume);
  fsOk = LittleFS.begin(true);
  if (fsOk) removeFiles("/av", ".bin");  // faces in the old uncompressed format (1.4 MB each)
  Serial.printf("fs %d, heap livre %u\n", fsOk, ESP.getFreeHeap());
  prefs.begin("cp", true);
  token = prefs.getString("token", BRIDGE_TOKEN);
  prefs.end();
  say("OpenBot Cardputer " FW_VERSION);
  connectAll();
}

void loop() {
  serialProvision();
  M5Cardputer.update();
  handleKeys();
  if (M5Cardputer.BtnA.isPressed() && WiFi.status() == WL_CONNECTED && !pendingDelivery.length()) talk();
  poll();
  static uint32_t lastTry = millis();  // the bridge can refuse the first connections after boot
  if (agents.empty() && WiFi.status() == WL_CONNECTED && millis() - lastTry > 5000) { lastTry = millis(); if (findBridge()) loadAgents(); }
  if (WiFi.status() != WL_CONNECTED) { static uint32_t t; if (millis() - t > 10000) { t = millis(); WiFi.reconnect(); } }
  if (millis() - lastInput > 60000 && !pendingDelivery.length()) M5Cardputer.Display.setBrightness(15);
  static uint32_t lastDraw;
  if (millis() - lastDraw > 100) { lastDraw = millis(); draw(); }
  delay(5);
}
