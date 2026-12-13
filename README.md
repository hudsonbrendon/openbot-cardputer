<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/brand/logo-dark.svg">
    <img src="docs/brand/logo-light.svg" alt="OpenBot Cardputer" width="520">
  </picture>
</p>

<p align="center">
  <a href="https://github.com/hudsonbrendon/openbot-cardputer/actions/workflows/ci.yml"><img src="https://github.com/hudsonbrendon/openbot-cardputer/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="https://github.com/hudsonbrendon/openbot-cardputer/releases/latest"><img src="https://img.shields.io/github/v/release/hudsonbrendon/openbot-cardputer" alt="Release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/hudsonbrendon/openbot-cardputer" alt="License: MIT"></a>
  <img src="https://img.shields.io/badge/hardware-M5Stack%20Cardputer-ff9420" alt="M5Stack Cardputer">
</p>

Turn an [M5Stack Cardputer](https://docs.m5stack.com/en/core/Cardputer) into a pocket client for
[OpenBot](https://openbot.run): type or talk to your agents, read their answers on the screen and hear them
on the speaker, with each agent's own animated face.

<p align="center">
  <img src="docs/img/thinking.png" width="360" alt="The agent thinking about a question">
  <img src="docs/img/answer.png" width="360" alt="The agent's answer">
</p>

## Features

- **Chat with any OpenBot agent.** Type and press Enter; the answer shows up as soon as the agent finishes.
- **Voice in and out.** Hold **G0**, speak, release. The Mac transcribes with [whisper.cpp](https://github.com/ggml-org/whisper.cpp) and the answer is read back with macOS `say`. Everything runs locally: no paid API.
- **The agent's own face.** The same avatar as in OpenBot (shape and color), animated by mood: idle (looks around and blinks), listening, thinking, waiting for your approval, talking, error.
- **Instant agent switching.** **Tab** moves to the next agent and brings its chat history, which you can scroll.
- **Pairing, no secrets in the firmware.** The Cardputer trades a one-time code for the bridge's token and keeps it in flash.
- **Finds the Mac by itself** through Bonjour, and rejoins Wi-Fi on its own when the router stops passing its traffic.

<p align="center"><img src="docs/img/faces.png" width="640" alt="Seven agent faces rendered for the Cardputer"></p>

## How it works

```
Cardputer ──Wi-Fi, HTTP + token──▶ bridge/bridge.py (Mac, :8787, Bonjour) ──▶ OpenBot automation API (localhost)
                                    ├─ whisper.cpp       speech to text
                                    ├─ say + ffmpeg      text to speech
                                    ├─ OpenBot database  chat history (read only)
                                    └─ headless Chrome   agent faces, rendered with OpenBot's avatar library
```

OpenBot's automation API only listens on localhost, so a small bridge on the Mac relays it to your network. The
bridge also does what the ESP32-S3 can't: speech recognition, speech synthesis and rendering the faces. Replies are
plain text so the firmware needs no JSON parser; the full API is at the top of [`bridge/bridge.py`](bridge/bridge.py).

Faces are rendered once per agent (about 40 s), as 64×64 frames at 10 fps for each of the six moods, and sent to the
Cardputer as a keyframe plus the pixels that change in each frame (about 150 KB per agent). The Cardputer keeps them in
flash (LittleFS) and downloads them again only when you change the avatar in OpenBot.

## What you need

| | |
| --- | --- |
| Device | M5Stack Cardputer (ESP32-S3, 8 MB flash) |
| Computer | A Mac running [OpenBot](https://openbot.run) 0.82 or newer, on the same network as the Cardputer |
| Mac tools | `brew install whisper-cpp ffmpeg node`, Google Chrome, Python 3 (comes with macOS) |
| To flash | [esptool](https://github.com/espressif/esptool) (`brew install esptool`), or [PlatformIO](https://platformio.org) to build from source |

## Install

### 1. OpenBot

For every agent you want on the Cardputer, open **Permissions** and switch on **Local scripts**. OpenBot only
shows those agents to the automation API. A general assistant agent that hands work to the others works well as the
first one.

### 2. The bridge (on the Mac)

```sh
git clone https://github.com/hudsonbrendon/openbot-cardputer.git
cd openbot-cardputer
./setup.sh
```

`setup.sh` downloads the whisper model the first time (1.6 GB), builds the face renderer from your installed OpenBot
app, installs the bridge as a LaunchAgent (`com.openbot.cardputer-bridge`, starts at login) and prints a
**pairing code**. Its log is `~/.config/openbot-cardputer/bridge.log`.

### 3. The firmware (on the Cardputer)

Download `openbot-cardputer-X.Y.Z-full.bin` from the [latest release](https://github.com/hudsonbrendon/openbot-cardputer/releases/latest)
and write it at address 0:

```sh
esptool --chip esp32s3 write-flash 0x0 openbot-cardputer-0.1.0-full.bin
```

If the Cardputer runs another firmware (UiFlow2, M5Launcher…) and doesn't show up as a serial port, hold **G0** while
plugging in the USB cable to enter download mode. To keep a copy of what is on it now, first run
`esptool --chip esp32s3 read-flash 0 0x800000 cardputer-backup.bin`.

To update later, write only the app (keeps Wi-Fi and pairing):

```sh
esptool --chip esp32s3 write-flash 0x10000 openbot-cardputer-0.1.0-app.bin
```

Or build and flash from source: `cd firmware && pio run -t upload`.

### 4. First start

1. Pick your Wi-Fi network and type its password. (Hard to type? Send it over USB, see [Serial commands](#serial-commands).)
2. The Cardputer finds the bridge and asks for the pairing code: type the one `setup.sh` printed. A new one any time: `./setup.sh pair` (valid for 10 minutes, one use, five tries).
3. It downloads the agents' faces once and you're in.

## Using it

| Key | Action |
| --- | --- |
| type + **Enter** | send to the agent |
| hold **G0** | talk; release to send. The answer is spoken too |
| **Tab** | next agent, with its chat history (the last 30 messages of its main chat) |
| **fn** + **;** / **fn** + **.** | scroll up / down 3 lines |
| **fn** + **,** / **fn** + **/** | scroll up / down a page |
| **fn** + **`** | stop speaking or stop waiting |
| `/new` | new chat with the agent |
| `/falar` | speak every answer, not only answers to voice questions |
| `/vol 0-255` | speaker volume |
| `/wifi` | choose another network |
| `/host 192.168.x.y[:port]` | fixed bridge address (`/host` alone goes back to Bonjour) |

When an agent asks for an approval, the face waits and the status reads "aprovar no OpenBot": approve it in OpenBot on
the Mac and the answer arrives on the Cardputer.

Every message sent from the Cardputer carries a short note asking the agent for brief, plain-text answers that fit
the 240×135 screen. Change it with `HINT` (below).

## Bridge settings

Set these in the LaunchAgent's environment (`setup.sh` writes `WHISPER_PROMPT` and `WHISPER_MODEL` from yours) or
when running `python3 bridge/bridge.py` by hand.

| Variable | Default | |
| --- | --- | --- |
| `PORT` | `8787` | HTTP port |
| `WHISPER_MODEL` | `~/.local/share/whisper/ggml-large-v3-turbo.bin` | whisper.cpp model |
| `WHISPER_PROMPT` | `OpenBot, Cardputer, Home Assistant.` | names the transcription should spell right (yours, your agents') |
| `VOICE` | `Luciana` | macOS voice for answers (`say -v '?'` lists them) |
| `SPEAK_MAX` | `600` | characters read aloud; the rest stays on screen |
| `HINT` | short plain-text note | appended to every message |
| `CHROME`, `NODE` | Homebrew / Applications paths | used to render the faces |

## Serial commands

The USB serial port (115200 baud) mirrors the chat and takes these lines. Opening it restarts the Cardputer.

| Line | Does |
| --- | --- |
| `WIFI <ssid><TAB><password>` | saves the network and restarts |
| `TOKEN <token>` | stores the bridge's token (`~/.config/openbot-cardputer/token`) instead of pairing |
| `STATUS` | firmware version, Wi-Fi state, IP, signal, and a test connection to the bridge |
| `RETRY` | looks for the bridge again and reloads the agents |
| `NEXT` | same as Tab |
| `TYPE <text>` | as if typed and sent with Enter |
| `SHOT` | dumps the screen as hex RGB565 rows |

## Troubleshooting

- **"religando Wi-Fi" on boot.** Some routers leave the ESP32 associated but unreachable after a restart. The
  Cardputer notices (connection refused) and rejoins by itself, up to three times; it usually takes a few seconds.
- **No agents.** Check **Local scripts** is on for at least one agent, and that OpenBot is open.
- **Asks for the pairing code again.** The bridge's token changed (for example a new `~/.config/openbot-cardputer`).
  Run `./setup.sh pair` and type the new code.
- **Black screen after flashing** (the serial log says `boot:0x23 DOWNLOAD`): reset it once with
  `esptool --chip esp32s3 --before no-reset --after watchdog-reset chip-id`, or switch it off and on.
- **Bridge not found.** Bonjour may be blocked on your network: set the Mac's address with `/host 192.168.x.y`.

## Development

```
firmware/           PlatformIO project (Arduino, M5Cardputer); everything is in src/main.cpp
  partitions.csv    3 MB app + 4.9 MB LittleFS for the faces
bridge/bridge.py    the bridge (Python standard library only)
bridge/avatar/      face renderer: OpenBot's avatar library in headless Chrome
setup.sh            installs the bridge, prints pairing codes
```

- Tests: `python3 bridge/test_bridge.py` runs the bridge against a fake OpenBot (pairing, ask, history, the face
  format); on a Mac with `say` and `whisper-cli` it also checks voice end to end.
- To bake a token into a development build, create `firmware/src/secrets.h` (git-ignored) with
  `#define BRIDGE_TOKEN "..."`.
- CI builds the firmware and runs the bridge checks on every push. A `vX.Y.Z` tag that matches `FW_VERSION` in
  `main.cpp` and has an entry in [CHANGELOG.md](CHANGELOG.md) publishes a release with the binaries.

## License

[MIT](LICENSE). OpenBot and M5Stack are trademarks of their owners; this project is not affiliated with either.
