# mod-twow-proximity-voice

Standalone real-time encrypted proximity voice chat module for **Turtle WoW 1.18.1 (build 7272)** on the vMaNGOS (`Ildourol/core`) stack, with the matching **TwowVoice** Lua 5.0 client addon and vendored `TwowVoice` protocol headers included.

Optionally pairs with [`mod-twow-voice-integration`](https://github.com/Ildourol/mod-twow-voice-integration) and `mod-twow-azeroth-voices` for voiced TortoiseBots/NPCs (TTS) and push-to-talk STT.

## Features
- **Embedded or standalone encrypted relay** — carries real-time 48 kHz Opus voice over UDP (`9442`) with short-lived TCP ticket exchange (`9444`).
- **Live distance & stereo panning** — updates distance attenuation and left/right bearing as players move and turn.
- **Privacy-first defaults** — opt-in proximity voice (`.voice optin on|off`), per-account mutes, bans, and zero raw audio logging.
- **Speaking indicators (`V1|TALKER`)** — emits lightweight one-time per-route identity metadata so the addon lights up `PlayerFrame`, `TargetFrame`, `PartyMemberFrame1..4`, and optional nameplate icons (`ProximityVoice.SpeakingIndicatorsEnabled = 1`).
- **Self-contained headers** — vendors `include/TwowVoice/` for standalone installs; automatically prefers `../shared/include` in multi-module builds (override with `-DTWOW_VOICE_SHARED_INC_DIR=<path>`).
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
docs/                  Operator and agent installation guides
include/TwowVoice/     Vendored shared TwowVoice headers (fallback when ../shared/include is absent)
scripts/               Post-install verification scripts
data/sql/characters/   Canonical forward init SQL migration (auto-discovered when Database.AutoUpdate.Enabled = 1; manual apply also supported)
sql/manual_rollback/   Manual rollback script (.sql.manual; never auto-executed; keep outside data/sql/)
src/                   Module C++ sources
mod-twow-proximity-voice.cmake
```

## Quick Server Setup
Full walkthroughs live in [docs/INSTALL.md](docs/INSTALL.md) (human operators) and [docs/AGENT_INSTALL.md](docs/AGENT_INSTALL.md) (AI agents).

1. Place this directory under `core/modules/mod-twow-proximity-voice`.
2. Apply `data/sql/characters/001_twow_voice_init.sql` to your `characters` database — when `Database.AutoUpdate.Enabled = 1`, `core` auto-discovers `data/sql/characters/*.sql` and records it in `module_migrations`; otherwise apply it manually after backing up `characters`. **Do not** copy `sql/manual_rollback/001_twow_voice_rollback.sql.manual` into `data/sql/` or rename it to `.sql` (rollback stays strictly manual under `sql/manual_rollback/`).
3. Copy `conf/mod-twow-proximity-voice.conf.dist` to your server module config path:
   - **Windows:** `<server_root>/modules/mod-twow-proximity-voice.conf`
   - **Linux:** `<prefix>/etc/modules/mod-twow-proximity-voice.conf`
   Review `TicketBindHost`, `RelayMediaHost`, and `TicketBindAllowRemote` for LAN/public servers.
4. Configure CMake with `-DMODULES=static` (or `-DMODULE_MOD_TWOW_PROXIMITY_VOICE=static`) because `core` defaults `MODULES` to `disabled`, then build `mangosd`.
5. Run the verification script:
   - **Windows:** [scripts/install-verify.ps1](scripts/install-verify.ps1)
   - **Linux:** [scripts/install-verify.sh](scripts/install-verify.sh)

## Client Setup (V2.0 / AddOn 0.2.0)
1. Download the latest client package (`TwowVoice-Client-V2.0.zip` or `V1.0`) from the [`mod-twow-proximity-voice` releases](https://github.com/Ildourol/mod-twow-proximity-voice/releases).
2. Copy `twow-voice-bridge.dll` into your WoW 1.18.1 root folder and add `twow-voice-bridge.dll` to `dlls.txt`.
3. Copy `Interface/AddOns/TwowVoice` into your WoW `Interface/AddOns/` folder.

**New in AddOn `0.2.0`:** stacked multi-speaker subtitles (up to 4 simultaneous speakers, default ON, `/twv multisubtitles on|off|toggle`), normal-looking local `/say` & `/party` speech echo, live NPC speaker name resolution + duplicate suppression, built-in English Piper voice cycle list, WoW 1.12 `stickyType` auto-follow `/party` fix, and instant `VOICE_MODE` / `Hide bot chat` server sync.

*(Optional)* For bot/NPC **Piper/VITS** TTS & Whisper STT server workers, use the **`V2.0` release** on [`Ildourol/twow-voice-workers`](https://github.com/Ildourol/twow-voice-workers/releases/tag/V2.0) (Linux ARM64, Linux x64, Windows x64) and follow `mod-twow-voice-integration/docs/EXTERNAL_VITS_VOICES.md` (`V1.0` is kept only as a legacy PocketTTS fallback).

## Key Configuration
| Key | Default | Description |
|---|---|---|
| `ProximityVoice.Enabled` | `1` | Master switch for proximity voice |
| `ProximityVoice.EmbeddedRelay` | `1` | Run embedded UDP relay inside `mangosd` |
| `ProximityVoice.EmbeddedMediaBindPort` | `9442` | UDP media relay port |
| `ProximityVoice.TicketBindPort` | `9444` | TCP ticket claim exchange port (`0` disables) |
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
- Standalone by default; optionally pairs with [`mod-twow-voice-integration`](https://github.com/Ildourol/mod-twow-voice-integration) and `mod-twow-azeroth-voices` for voiced TortoiseBots/NPCs and STT.

## License
- This module is licensed under the **GNU General Public License v2 or later (`GPL-2.0-or-later`)**, matching `Ildourol/core`. See [LICENSE](LICENSE) for the full text.
- The bundled `addon/TwowVoice` Lua 5.0 client addon is distributed under the **Unlicense** (as listed in `server/THIRD_PARTY_NOTICES.txt` section 4.1).
