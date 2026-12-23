# mod-twow-proximity-voice

Real-time encrypted proximity voice chat module for **Turtle WoW 1.18.1 (build 7272)** on the vMaNGOS (`Ildourol/core`) stack, with the matching **TwowVoice** Lua 5.0 client addon included.

## Features
- **Embedded or standalone encrypted relay** — carries real-time 48 kHz Opus voice over UDP (`9442`) with short-lived TCP ticket exchange (`9444`).
- **Live distance & stereo panning** — updates distance attenuation and left/right bearing as players move and turn.
- **Privacy-first defaults** — opt-in proximity voice (`.voice optin on|off`), per-account mutes, bans, and zero raw audio logging.
- **Speaking indicators (`V1|TALKER`)** — emits lightweight one-time per-route identity metadata so the addon lights up `PlayerFrame`, `TargetFrame`, `PartyMemberFrame1..4`, and optional nameplate icons (`ProximityVoice.SpeakingIndicatorsEnabled = 1`).
- **Included Lua 5.0 addon (`addon/TwowVoice/`)** — tabbed UI (`/twv`), non-blocking Push-to-Talk, live proximity sliders, speaking indicators, minimize-mute, and headset full-duplex toggle.

## Ports & Network
| Port | Proto | Purpose |
|---|---|---|
| `9442` | UDP | Encrypted Opus media relay |
| `9444` | TCP | Local ticket claim exchange (`V1|TCAP`) |

## Layout
```text
addon/TwowVoice/       Lua 5.0 WoW addon (copy to Interface/AddOns/TwowVoice)
conf/                  mod-twow-proximity-voice.conf.dist
sql/characters/        Init & rollback SQL migrations
src/                   Module C++ sources
mod-twow-proximity-voice.cmake
```

## Server Setup
1. Place this directory under `core/modules/mod-twow-proximity-voice` alongside `modules/shared/include/TwowVoice/` (required headers: `VoiceProtocol.hpp`, `RelayControlProtocol.hpp`, `ServerAudioBus.hpp`, etc.).
2. Apply `sql/characters/001_twow_voice_init.sql` to your `characters` database.
3. Copy `conf/mod-twow-proximity-voice.conf.dist` to your server `etc/modules/mod-twow-proximity-voice.conf` and adjust ports/host settings.
4. Rebuild `mangosd` statically via your core CMake build.

## Client Setup (V1.0 Release)
1. Download `TwowVoice-Client-V1.0.zip` from the **Releases** page.
2. Copy `twow-voice-bridge.dll` into your WoW 1.18.1 root folder and add `twow-voice-bridge.dll` to `dlls.txt`.
3. Copy `Interface/AddOns/TwowVoice` into your WoW `Interface/AddOns/` folder.

## Key Configuration
| Key | Default | Description |
|---|---|---|
| `ProximityVoice.Enabled` | `1` | Master switch for proximity voice |
| `ProximityVoice.EmbeddedRelay` | `1` | Run embedded UDP relay inside `mangosd` |
| `ProximityVoice.EmbeddedMediaBindPort` | `9442` | UDP media relay port |
| `ProximityVoice.TicketBindPort` | `9444` | TCP ticket claim exchange port |
| `ProximityVoice.SpeakingIndicatorsEnabled` | `1` | Emit one-time `V1|TALKER` metadata for speaking icons |

## In-Game Addon Commands
- `/twv` — toggle voice panel (or use the minimap button)
- `/twv ptt [on|off|toggle]` — Push-to-Talk control
- `/twv voice [players|both|bots]` — switch voice mode
- `/twv prox [on|off]` — opt in/out of player proximity voice
- `/twv range <max> [min]` — adjust live proximity distance
- `/twv indicators [on|off|self|overhead]` — toggle speaking icons
- `/twv duplex [on|off]` — keep voices playing during PTT (headset mode)
- `/twv bgmute [on|off]` — mute voice when WoW is minimized
- `/twv lang [primary|pair|auto]` — switch STT language mode
- `/twv help` — full command list

## Compatibility Notes
- Targets **Turtle WoW 1.18.1 (build 7272)** and `Ildourol/core`.
- Pairs seamlessly with [`mod-twow-voice-integration`](https://github.com/Ildourol/mod-twow-voice-integration) and `mod-twow-azeroth-voices` for voiced TortoiseBots/NPCs and STT.
