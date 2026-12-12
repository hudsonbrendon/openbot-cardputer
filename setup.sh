#!/bin/sh
# Installs the bridge as a LaunchAgent and writes the firmware's token header.
# Flash afterwards with:  cd firmware && pio run -t upload
set -e
cd "$(dirname "$0")"
ROOT=$(pwd)
CONF="$HOME/.config/openbot-cardputer"
mkdir -p "$CONF"
[ -f "$CONF/token" ] || { openssl rand -hex 16 > "$CONF/token"; chmod 600 "$CONF/token"; }
printf '#pragma once\n#define BRIDGE_TOKEN "%s"\n' "$(cat "$CONF/token")" > firmware/src/secrets.h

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
    <key>WHISPER_PROMPT</key><string>${WHISPER_PROMPT:-OpenBot, Cardputer, Home Assistant.}</string></dict>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>StandardErrorPath</key><string>$CONF/bridge.log</string>
  <key>StandardOutPath</key><string>$CONF/bridge.log</string>
</dict></plist>
P
launchctl bootout "gui/$(id -u)/com.openbot.cardputer-bridge" 2>/dev/null || true
launchctl bootstrap "gui/$(id -u)" "$PLIST"
echo "bridge rodando (log: $CONF/bridge.log); token em firmware/src/secrets.h"
