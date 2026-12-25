# Installing `mod-twow-proximity-voice`

Step-by-step operator guide for installing and verifying `mod-twow-proximity-voice` on **`Ildourol/core` (vMaNGOS)** targeting **Turtle WoW 1.18.1 (build 7272)**.

> **Scope note:** Vanilla 1.12.1 (build 5875) is not claimed compatible without separate verification. Never substitute WotLK 12340 or CoA64 offsets, opcodes, Lua APIs, or DLL loaders.

---

## Architecture Overview

`mod-twow-proximity-voice` provides **standalone, server-authoritative human proximity voice chat** inside `mangosd`:

- **Option B — Embedded Relay (`ProximityVoice.EmbeddedRelay = 1`, default):** Runs `EmbeddedRelayServer` on a single dedicated worker thread inside `mangosd`, binding one UDP socket (`9442` by default) for encrypted 48 kHz Opus media (`36`-byte header + ciphertext + `32`-byte HMAC-SHA256 tag). Requires **no** extra relay binary, **no** control-plane TCP connection, and **no** `TWOW_VOICE_CONTROL_SECRET`.
- **Option A — External Relay (`ProximityVoice.EmbeddedRelay = 0`):** Delegates media relay to a standalone `twow-voice-relay` process over authenticated TCP (`RelayControlHost:RelayControlPort`, default `127.0.0.1:9443`) using `env:TWOW_VOICE_CONTROL_SECRET`. Use Option B unless you explicitly need a separate relay process.
- **Ticket Exchange Side-Channel (`V1|TCAP`):** WoW addon channels never carry `mediaKey` or `routingKey`. Instead, the server sends opaque `V1|TCAP` claim metadata, and the client bridge redeems the single-use 256-bit CSPRNG token (15 s TTL) over TCP (`ProximityVoice.TicketBindPort`, e.g., `9444`).
- **Privacy & Safety Defaults:** Opt-in proximity voice (`voice_enabled` defaults to `0`; players run `.voice optin on`), server-enforced 3D distance cap (`40.0` yd hard cap), `WorldChatAudio = 0`, per-account mutes and GM bans, and zero raw audio logging.
- **Optional Pairing:** Pairs with [`mod-twow-voice-integration`](https://github.com/Ildourol/mod-twow-voice-integration) and `mod-twow-azeroth-voices` for voiced TortoiseBots/NPCs and server-offloaded STT/TTS via the shared `ServerAudioBus`.

> **Note:** `ProximityVoice.TicketBindPort` defaults to **`9444`** in `conf/mod-twow-proximity-voice.conf.dist`, so `V1|TCAP` ticket exchange works out of the box on localhost with `EmbeddedRelay = 1`. If an older `.conf` has `TicketBindPort = 0`, `mangosd` logs a warning and `mod-twow-voice-integration` will not start standalone while proximity voice holds the `ServerAudioBus` TTS slot.

---

## Prerequisites

| Requirement | Windows | Linux |
|---|---|---|
| Core repository | `Ildourol/core` (Turtle WoW 1.18.1 b7272) | `Ildourol/core` (Turtle WoW 1.18.1 b7272) |
| Build system | CMake 3.x+ | CMake 3.x+ |
| Compiler & libs | MSVC (uses system `ws2_32` and `bcrypt`) | GCC or Clang + `libssl-dev` / OpenSSL dev (`OpenSSL::Crypto`, `openssl/evp.h`) + POSIX threads (`Threads::Threads`) |
| Database | MariaDB 10.x+ with existing `characters` database (InnoDB, `utf8mb4`) | MariaDB 10.x+ with existing `characters` database (InnoDB, `utf8mb4`) |
| Client package | `TwowVoice-Client-V1.0.zip` (Turtle WoW 1.18.1 client) | N/A (server runs headless; players use Windows client) |

---

## Step 1: Clone into `core/modules/`

Clone this repository directly into `<core>/modules/mod-twow-proximity-voice`:

```bash
git clone https://github.com/Ildourol/mod-twow-proximity-voice.git \
  "<core>/modules/mod-twow-proximity-voice"
```

### Shared Header Resolution (`TwowVoice/*.hpp`)

Four headers are required:

- `VoiceProtocol.hpp`
- `RelayControlProtocol.hpp`
- `ServerAudioBus.hpp`
- `VoiceModePolicy.hpp`

This repository includes a vendored `include/TwowVoice/` directory so a standalone clone is **self-contained**. In a multi-module workspace (for example when paired with `mod-twow-voice-integration`), `../shared/include/TwowVoice/` **takes precedence** and is checked before `include/` by `mod-twow-proximity-voice.cmake`. You can also override the header root explicitly with `-DTWOW_VOICE_SHARED_INC_DIR=<path>`.

---

## Step 2: Run the Dry-Run Verification Script

Both verification scripts are **dry-run by default**: they never overwrite an existing `.conf`, never execute SQL, never invoke a build/compile, and never download files.

### Windows (PowerShell 5.1+)

```powershell
.\scripts\install-verify.ps1 `
  -CoreRoot "<core>" `
  -ServerDir "<server_root>" `
  -PrintSqlCommand
```

### Linux (Bash)

```bash
chmod +x ./scripts/install-verify.sh
./scripts/install-verify.sh \
  --core-root "<core>" \
  --prefix "<prefix>" \
  --print-sql
```

Confirm exit code `0` and check any warnings reported for `.conf` or `ProximityVoice.TicketBindPort`.

---

## Step 3: Build `mangosd` with CMake

Configure and build out-of-tree from `<core>` using **static** module linkage:

### Why Static Linkage?
- **Windows (mandatory):** `Ildourol/core` requires static module linkage on Windows (`mod-twow-proximity-voice.cmake` targets the `modules` archive linked into `mangosd`).
- **Linux (recommended):** Keeps deployment single-process with no dynamic `.so` loader mismatch risk while automatically linking `Threads::Threads` and OpenSSL crypto (`OpenSSL::Crypto` or `${OPENSSL_LIBRARIES}` from `core`'s `FindOpenSSL.cmake`).

Enable all discovered modules statically:

```bash
cmake -S "<core>" -B "<build_dir>" -DMODULES=static
```

Or enable only this module statically:

```bash
cmake -S "<core>" -B "<build_dir>" -DMODULE_MOD_TWOW_PROXIMITY_VOICE=static
```

Then build the `mangosd` target using your normal `core` build command (e.g., `cmake --build "<build_dir>" --target mangosd --config Release`). On Linux, `mod-twow-proximity-voice.cmake` also installs `README.md`, `sql/`, and `docs/` under `<prefix>/modules/mod-twow-proximity-voice/`.

---

## Step 4: Copy Configuration File (`.conf.dist` -> `.conf`)

`mangosd` expects the active module configuration file at the OS-specific path below and **exits if it is missing** when the module configuration is loaded:

| OS | Destination Path |
|---|---|
| Windows | `<server_root>/modules/mod-twow-proximity-voice.conf` |
| Linux | `<prefix>/etc/modules/mod-twow-proximity-voice.conf` |

You can copy it safely (only if it does **not** already exist) using the helper script:

- **Windows:** `.\scripts\install-verify.ps1 -CoreRoot "<core>" -ServerDir "<server_root>" -CopyConf`
- **Linux:** `./scripts/install-verify.sh --core-root "<core>" --prefix "<prefix>" --copy-conf`

Or copy manually:

```powershell
# Windows (only if destination does not exist)
if (-not (Test-Path "<server_root>\modules\mod-twow-proximity-voice.conf")) {
  New-Item -ItemType Directory -Force -Path "<server_root>\modules" | Out-Null
  Copy-Item "<core>\modules\mod-twow-proximity-voice\conf\mod-twow-proximity-voice.conf.dist" `
            "<server_root>\modules\mod-twow-proximity-voice.conf"
}
```

```bash
# Linux (only if destination does not exist)
mkdir -p "<prefix>/etc/modules"
test -e "<prefix>/etc/modules/mod-twow-proximity-voice.conf" || \
  cp "<core>/modules/mod-twow-proximity-voice/conf/mod-twow-proximity-voice.conf.dist" \
     "<prefix>/etc/modules/mod-twow-proximity-voice.conf"
```

Review the new `.conf` before starting `mangosd`. Confirm `ProximityVoice.TicketBindPort = 9444` is set (default in `.conf.dist`) to enable the `V1|TCAP` ticket claim exchange, and keep `TicketBindHost = 127.0.0.1` / `TicketBindAllowRemote = 0` for localhost testing. Never place literal secrets in `.conf` — Option A requires `env:TWOW_VOICE_CONTROL_SECRET`, and Option B needs no secret at all.

---

## Step 5: Apply the SQL Migration (`characters` DB)

> **CRITICAL WARNING — DO NOT PLACE ROLLBACK SQL IN `data/sql/`**
> **NEVER** copy `sql/manual_rollback/001_twow_voice_rollback.sql.manual` (or rename it to `.sql`) into `core`'s `data/sql/` directory or any auto-updater folder. `Ildourol/core`'s SQL auto-updater executes every `.sql` file it finds there, which would **drop** all five `twow_voice_*` tables.

> **Auto-discovery (`data/sql/characters/`):** `Ildourol/core` automatically discovers and applies `.sql` files under `<modules>/<module>/data/sql/characters/` when `Database.AutoUpdate.Enabled = 1`, tracking each applied file in the `module_migrations` table (`module`, `filename`). The forward migration has been placed at `data/sql/characters/001_twow_voice_init.sql` for this standard layout; it remains safe to apply manually as shown below. The rollback file stays strictly manual under `sql/manual_rollback/` — never inside `data/sql/`.

The forward migration `data/sql/characters/001_twow_voice_init.sql` is **additive only** (`CREATE TABLE IF NOT EXISTS`) and creates five tables in the `characters` database:

- `twow_voice_schema_migrations` (records `migration_id = '001_twow_voice_init'` and SHA-256 `f3a5f6088d1b1606e84743f5c1978eaf98b81fc031ac170e70bdc424d46d4060`)
- `twow_voice_account_prefs` (`voice_enabled` defaults to `0`; `spatial_enabled` defaults to `1`; `cloud_audio_opt_in`/`cloud_llm_opt_in` default to `0`)
- `twow_voice_mutes`
- `twow_voice_bans`
- `twow_voice_speaker_profiles`

### 5a. Back up `characters` first

```bash
mysqldump --single-transaction -h <db_host> -P <db_port> -u <db_user> -p <characters_db> \
  > "characters_backup_$(date +%Y%m%d_%H%M%S).sql"
```

```powershell
# Windows PowerShell
$stamp = Get-Date -Format "yyyyMMdd_HHmmss"
mysqldump --single-transaction -h <db_host> -P <db_port> -u <db_user> -p <characters_db> `
  > "characters_backup_$stamp.sql"
```

### 5b. Apply `001_twow_voice_init.sql`

Test against a disposable copy of `characters` first if available, then apply to the target `characters` database:

```bash
mysql -h <db_host> -P <db_port> -u <db_user> -p <characters_db> \
  < "<core>/modules/mod-twow-proximity-voice/data/sql/characters/001_twow_voice_init.sql"
```

```powershell
# Windows PowerShell (use cmd.exe redirection or Get-Content pipe)
Get-Content -Raw "<core>\modules\mod-twow-proximity-voice\data\sql\characters\001_twow_voice_init.sql" | `
  mysql -h <db_host> -P <db_port> -u <db_user> -p <characters_db>
```

---

## Step 6: Networking & Ports

| Port | Protocol | Setting | Default (`.conf.dist`) | Purpose |
|---|---|---|---|---|
| `9442` | UDP | `ProximityVoice.EmbeddedMediaBindPort` | `9442` | Embedded encrypted Opus media relay (Option B) |
| `9444` | TCP | `ProximityVoice.TicketBindPort` | `9444` | Single-use `V1|TCAP` ticket claim exchange (`0` disables) |
| `9443` | TCP | `ProximityVoice.RelayControlPort` | `9443` | External relay control plane (Option A only) |
| `3725` | UDP | `ProximityVoice.RelayMediaPort` | `3725` | External relay media port advertised (Option A only) |

### Localhost (Single-Machine Testing)

```ini
ProximityVoice.Enabled = 1
ProximityVoice.EmbeddedRelay = 1
ProximityVoice.EmbeddedMediaBindHost = 127.0.0.1
ProximityVoice.EmbeddedMediaBindPort = 9442
ProximityVoice.RelayMediaHost = 127.0.0.1
ProximityVoice.TicketBindHost = 127.0.0.1
ProximityVoice.TicketBindPort = 9444
ProximityVoice.TicketBindAllowRemote = 0
```

### LAN / Public Server

Replace `<server_ip_or_lan_ip>` with the address reachable by your players:

```ini
ProximityVoice.Enabled = 1
ProximityVoice.EmbeddedRelay = 1
ProximityVoice.EmbeddedMediaBindHost = 0.0.0.0
ProximityVoice.EmbeddedMediaBindPort = 9442
ProximityVoice.RelayMediaHost = <server_ip_or_lan_ip>
ProximityVoice.TicketBindHost = 0.0.0.0
ProximityVoice.TicketBindPort = 9444
ProximityVoice.TicketBindAllowRemote = 1
```

> **Security note:** Leave `ProximityVoice.TicketBindAllowRemote = 0` unless remote players must reach TCP `9444` directly. Whenever `TicketBindAllowRemote = 1`, protect TCP `9444` with a VPN, private network, or TLS tunnel whenever possible.

### Firewall Rules

Allow inbound **UDP `9442`** and (only if remote clients connect directly) **TCP `9444`**:

```bash
# Linux (ufw example)
sudo ufw allow 9442/udp comment "TwowVoice UDP relay"
sudo ufw allow 9444/tcp comment "TwowVoice TCP ticket exchange (if remote)"
```

```powershell
# Windows Firewall (elevated PowerShell)
New-NetFirewallRule -DisplayName "TwowVoice UDP Relay 9442" -Direction Inbound -Protocol UDP -LocalPort 9442 -Action Allow
New-NetFirewallRule -DisplayName "TwowVoice TCP Ticket 9444" -Direction Inbound -Protocol TCP -LocalPort 9444 -Action Allow
```

---

## Step 7: Client Setup

1. Download **`TwowVoice-Client-V1.0.zip`** from the V1.0 release page:
   `https://github.com/Ildourol/mod-twow-proximity-voice/releases/tag/V1.0`
2. Extract and copy **`twow-voice-bridge.dll`** into your Turtle WoW 1.18.1 root directory (next to `WoW.exe`).
3. Add `twow-voice-bridge.dll` on its own line in **`dlls.txt`** in the WoW root directory (create `dlls.txt` if needed, or append without removing existing entries).
4. Copy **`Interface/AddOns/TwowVoice/`** from the zip (or from `addon/TwowVoice/` in this repository) into your WoW `Interface/AddOns/TwowVoice/` folder.
5. Launch WoW 1.18.1, log in, and opt in to player proximity voice:
   - In-game server command: **`.voice optin on`** (required because `voice_enabled` defaults to `0`).
   - Addon UI toggle: **`/twv`** (or click the minimap button).
   - Useful addon commands: `/twv ptt [on|off|toggle]`, `/twv prox [on|off]`, `/twv voice [players|both|bots]`, `/twv range <max> [min]`, `/twv indicators [on|off|self|overhead]`, `/twv duplex [on|off]`, `/twv bgmute [on|off]`, `/twv help`.

---

## Step 8: Post-Start Verification

### Expected `Server.log` Lines

After starting `mangosd`, verify lines matching these exact prefixes in `Server.log`:

```text
[TwowVoice][DB] Loaded <N> account prefs, <M> mutes, <B> active bans.
[TwowVoice][EMBEDDED-RELAY] Embedded UDP relay started on <bindHost>:9442 (Option B single-process Linux/Win11 mode; realmId=1, worldserverId=1, maxFanout=64, allowCrossInstance=off; RelayControlClient disabled).
[TwowVoice][TICKET] Exchange server started on <ticketHost>:9444 (claimTtl=15000ms, relay=<relayMediaHost>:9442).
[TwowVoice] Started: mode=embedded(Option B: single-process Linux/Win11, no twow-voice-relay), range=40.0 yd, worldChatAudio=off, defaultAudience=everyone.
```

*(Note: `claimTtl` prints the configured `kTicketClaimDefaultTtlMs` value, shown as `15000ms` by default; `realmId`, `worldserverId`, `maxFanout`, `range`, and hosts reflect your `.conf`.)*

### In-Game / Console Command Check

Run `.voice status` in-game or from the `mangosd` console:

- Expect `TwowVoice: enabled`, `mode=embedded(Option B: single-process Linux/Win11; no twow-voice-relay)`, `started=yes`, `relay=embedded(Option B)`, `ticketExchange=running`, and `db=active`.
- On a player character after `.voice optin on`, expect `You: voice=on, microphone=on, spatial=on, audience=everyone, ...` and a non-`none` `route=0x...` once tracked.

Other server commands:
- `.voice help` — list all subcommands
- `.voice optin on|off` — enable/disable listening and microphone
- `.voice audience <everyone|faction|party|raid|guild|friends|off>` — filter eligible players
- `.voice mute <player>` / `.voice unmute <player>` / `.voice mutelist`
- `.voice ignore <player>` / `.voice unignore <player>`
- `.voice ban <player> <minutes|perm> [reason]` / `.voice unban <player>` (GM / console only)

---

## Troubleshooting

| Symptom | Likely Cause | Fix |
|---|---|---|
| `mangosd` exits looking for module config | Missing `.conf` at OS path | Copy `.conf.dist` to `<server_root>/modules/mod-twow-proximity-voice.conf` (Windows) or `<prefix>/etc/modules/mod-twow-proximity-voice.conf` (Linux). |
| `[TwowVoice][DB] Schema preflight failed: missing twow_voice tables (...)` | `001_twow_voice_init.sql` not applied to `characters` DB | Back up `characters`, apply `data/sql/characters/001_twow_voice_init.sql` (auto-applied on startup when `Database.AutoUpdate.Enabled = 1`, or manually otherwise), restart `mangosd`. Module falls back to in-memory fail-closed defaults until then. |
| `[TwowVoice][TICKET] WARNING: ProximityVoice.EmbeddedRelay=1 with ProximityVoice.TicketBindPort=0` | `TicketBindPort` set to `0` in `.conf` (or missing key; C++ default is `0`) | Set `ProximityVoice.TicketBindPort = 9444` in `.conf` and restart or reload config. |
| `[TwowVoice][TICKET] Exchange configuration rejected` | Non-loopback/non-private `TicketBindHost` with `TicketBindAllowRemote = 0` | Use `127.0.0.1`/private LAN IP, or explicitly set `TicketBindAllowRemote = 1` with firewall/tunnel protection. |
| `[TwowVoice][EMBEDDED-RELAY] Failed to start UDP media listener` | UDP port `9442` already in use or invalid bind address | Check listening UDP sockets (`netstat -anu` / `Get-NetUDPEndpoint`), stop duplicate processes, or change `EmbeddedMediaBindPort`. |
| `[TwowVoice] Module disabled by configuration` | `ProximityVoice.Enabled = 0` | Set `ProximityVoice.Enabled = 1` in `.conf`. |
| CMake fails on Linux with `Could NOT find OpenSSL` | Missing OpenSSL development headers | Install `libssl-dev` (Debian/Ubuntu) or `openssl-devel` (Fedora/RHEL) and re-run CMake configure. |
| Players hear nothing after connecting | Not opted in (`.voice optin on`) or UDP `9442` blocked | Run `.voice optin on`, check `.voice status`, verify `RelayMediaHost` is client-reachable, and allow inbound UDP `9442`. |
| `mod-twow-voice-integration` refuses to start standalone | `EmbeddedRelay = 1` with `TicketBindPort = 0` | Set `ProximityVoice.TicketBindPort = 9444` so proximity voice provides the ticket exchange alongside its `ServerAudioBus` TTS slot. |

---

## Safe Rollback

Prefer disabling the module **without** dropping database tables first:

1. Set `ProximityVoice.Enabled = 0` in `mod-twow-proximity-voice.conf` (and disable `mod-twow-voice-integration` if installed).
2. Restart `mangosd` (or reload config). Confirm `Server.log` shows:
   `[TwowVoice] Module disabled by configuration (ProximityVoice.Enabled=0: off; no sockets or voice threads started).`
   The five `twow_voice_*` tables are harmless while unused.
3. On clients, remove `twow-voice-bridge.dll` from `dlls.txt` and optionally remove `Interface/AddOns/TwowVoice/`.
4. **Optional full schema removal (destructive — operator approval required):**
   - Back up the `characters` database with `mysqldump --single-transaction`.
   - Test on a disposable database instance first.
   - Manually apply `sql/manual_rollback/001_twow_voice_rollback.sql.manual` (drops only the five `twow_voice_*` tables: `twow_voice_speaker_profiles`, `twow_voice_bans`, `twow_voice_mutes`, `twow_voice_account_prefs`, `twow_voice_schema_migrations`).
   - **Never** place `sql/manual_rollback/001_twow_voice_rollback.sql.manual` (or any renamed `.sql` copy) inside `core`'s `data/sql/` auto-updater directory.
