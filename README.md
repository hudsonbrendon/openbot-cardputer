# OpenBot Cardputer

Turns an M5Stack Cardputer into a pocket client for OpenBot: type or talk to an agent and read or hear the answer.

```
Cardputer (Wi-Fi) ──HTTP+token──▶ bridge/bridge.py (Mac, :8787, Bonjour) ──▶ OpenBot automation API (localhost)
                                   ├─ whisper.cpp (speech to text)
                                   └─ say + ffmpeg (text to speech)
```

OpenBot's automation API only listens on localhost and only lists agents that have
**Permissions → Local scripts** switched on. The bridge relays it to the LAN and does the voice work locally (no paid API).

## Setup

1. In OpenBot, switch on **Local scripts** for every agent you want on the Cardputer (a general assistant agent that can hand work to the others works well).
2. `./setup.sh`: creates the token, writes `firmware/src/secrets.h`, and installs the bridge as a LaunchAgent (`com.openbot.cardputer-bridge`, log in `~/.config/openbot-cardputer/bridge.log`).
3. `cd firmware && pio run -t upload`. Coming from UiFlow2, hold **G0** while plugging in the USB cable (download mode).
4. On the Cardputer, pick your Wi-Fi network and type its password. The device then finds the Mac through Bonjour.

## Using it

| Key | Action |
| --- | --- |
| type + Enter | send to the agent |
| hold **G0** | talk (release to send); the answer is also spoken |
| Tab | next agent, with its chat history (the last 30 messages of its main chat in OpenBot) |
| fn + ; / fn + . | scroll up / down 3 lines |
| fn + , / fn + / | scroll up / down a page |
| fn + ` | stop speaking or stop waiting |
| `/new` | new chat with the agent |
| `/falar` | speak every answer, not just answers to voice questions |
| `/vol 0-255` | speaker volume |
| `/wifi` | choose another network |
| `/host 192.168.x.y[:port]` | fixed bridge address (`/host` alone goes back to Bonjour) |

The screen shows the agent's face on the left: the same avatar as in OpenBot (same shape and color), animated with its moods: idle (looks around and blinks), listening while you hold G0, thinking, waiting for an approval ("aprovar no OpenBot"), talking, and an error face. The bridge renders the face from OpenBot's own avatar library (headless Chrome, `bridge/avatar/render.mjs`) and the Cardputer keeps it in flash (LittleFS), downloading it once per agent and again when you change the avatar in OpenBot. The first render of an agent takes about 40 s.

## Bridge settings (environment)

`PORT` (8787), `WHISPER_MODEL` (ggml-large-v3-turbo), `VOICE` (Luciana), `SPEAK_MAX` (600 characters read aloud), `HINT` (the note sent with each message asking for short, plain answers), `WHISPER_PROMPT` (names the transcription should spell right; `setup.sh` takes it from the environment).

Test: `python3 bridge/test_bridge.py` (fake OpenBot, real whisper and say).

If the Cardputer stays on a black screen after flashing (ROM log says `boot:0x23 DOWNLOAD`), reset it once with
`esptool --chip esp32s3 --before no-reset --after watchdog-reset chip-id` or switch it off and on.

The serial port (115200) mirrors the chat, for debugging, and takes these lines:

| Line | Does |
| --- | --- |
| `WIFI <ssid><TAB><password>` | saves the network and restarts (for passwords hard to type) |
| `STATUS` | Wi-Fi state, IP, signal, and a test connection to the bridge |
| `RETRY` | looks for the bridge again and reloads the agents |
| `NEXT` | same as Tab |
| `SHOT` | dumps the screen as hex RGB565 rows |
| `TYPE <text>` | as if typed and sent with Enter |

Opening the serial port restarts the Cardputer.

Before the first flash, back up the original firmware: `esptool --chip esp32s3 read-flash 0 0x800000 cardputer-original.bin`
(restore: `esptool --chip esp32s3 write-flash 0 cardputer-original.bin`).
