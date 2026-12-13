# Changelog

All notable changes to this project are documented here. Versions follow [Semantic Versioning](https://semver.org/).

## [0.1.0] - 2026-12-12

First release.

- Chat with your OpenBot agents from the Cardputer: type and press Enter, or hold **G0** and talk.
- Spoken answers through the Cardputer's speaker (macOS `say`), speech to text with whisper.cpp, all local.
- Each agent's own OpenBot avatar on screen, animated by mood: idle, listening, thinking, waiting for an approval, talking, error.
- **Tab** switches agents instantly and brings that agent's chat history; scroll with fn + ; . , /.
- Pairing: `./setup.sh pair` prints a one-time code that the Cardputer trades for the bridge's token, so released firmware carries no secret.
- The bridge finds itself on the LAN through Bonjour; Wi-Fi is chosen and typed on the device, or sent over USB serial.
- Rejoins Wi-Fi by itself when the router leaves it associated but unreachable.

[0.1.0]: https://github.com/hudsonbrendon/openbot-cardputer/releases/tag/v0.1.0
