#!/bin/sh
# Installs the bridge as a LaunchAgent and prints a pairing code for the Cardputer.
#   ./setup.sh        install (or update) and start the bridge
#   ./setup.sh pair   only print a new pairing code (valid 10 minutes, one use)
set -e
cd "$(dirname "$0")"
ROOT=$(pwd)
CONF="$HOME/.config/openbot-cardputer"
if [ "$1" = pair ]; then
  echo "codigo de pareamento: $(/usr/bin/python3 bridge/bridge.py pair)"
  exit
fi
mkdir -p "$CONF/avatar-build"
for t in whisper-cli ffmpeg node; do
  command -v $t >/dev/null || { echo "falta $t: brew install whisper-cpp ffmpeg node"; exit 1; }
done
MODEL="${WHISPER_MODEL:-$HOME/.local/share/whisper/ggml-large-v3-turbo.bin}"
if [ ! -f "$MODEL" ]; then
  echo "baixando o modelo do whisper (1,6 GB) para $MODEL"
  mkdir -p "$(dirname "$MODEL")"
  curl -L --fail -o "$MODEL.part" https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-large-v3-turbo.bin
  mv "$MODEL.part" "$MODEL"
fi

# Avatar renderer: OpenBot's own avatar library (bloub + solid), taken from the installed app.
APP=/Applications/OpenBot.app/Contents/Resources/app.asar
TMP=$(mktemp -d)
npx -y @electron/asar extract "$APP" "$TMP/app" >/dev/null
NODE_PATH="$TMP/app/node_modules" npx -y esbuild@0.24.0 bridge/avatar/entry.js --bundle --format=esm \
  --conditions=browser --platform=browser --log-level=warning --outfile="$CONF/avatar-build/avatar.js"
cp bridge/avatar/index.html "$CONF/avatar-build/"
rm -rf "$CONF/avatar-build/assets" "$CONF/avatars"
cp -R "$TMP/app/node_modules/@norbert_bodziony/bloub/dist/package/assets" "$CONF/avatar-build/"
rm -rf "$TMP"

PLIST="$HOME/Library/LaunchAgents/com.openbot.cardputer-bridge.plist"
cat > "$PLIST" <<P
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>Label</key><string>com.openbot.cardputer-bridge</string>
  <key>ProgramArguments</key><array><string>/usr/bin/python3</string><string>$ROOT/bridge/bridge.py</string></array>
  <key>EnvironmentVariables</key><dict><key>PATH</key><string>/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin</string>
    <key>WHISPER_MODEL</key><string>$MODEL</string>
    <key>WHISPER_PROMPT</key><string>${WHISPER_PROMPT:-OpenBot, Cardputer, Home Assistant.}</string></dict>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>StandardErrorPath</key><string>$CONF/bridge.log</string>
  <key>StandardOutPath</key><string>$CONF/bridge.log</string>
</dict></plist>
P
launchctl bootout "gui/$(id -u)/com.openbot.cardputer-bridge" 2>/dev/null || true
launchctl bootstrap "gui/$(id -u)" "$PLIST"
sleep 1
echo "bridge rodando (log: $CONF/bridge.log)"
echo "codigo de pareamento: $(/usr/bin/python3 bridge/bridge.py pair)"
