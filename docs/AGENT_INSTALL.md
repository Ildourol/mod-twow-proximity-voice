# AGENT_INSTALL.md — Deterministic Install Runbook for `mod-twow-proximity-voice`

Concise runbook for AI coding agents installing or auditing `mod-twow-proximity-voice` inside `Ildourol/core` (Turtle WoW 1.18.1, build 7272). Follow every gate strictly. Do not guess paths, skip checks, or claim runtime verification without observed output.

---

## Hard Safety Gates (MUST STOP AND ASK USER FIRST)

Do **NOT** execute any action below without explicit user approval in the current session:

1. **Compiling / linking `mangosd` or modifying tracked `Ildourol/core` files** — present exact CMake configure/build commands, target, out-of-tree build directory, and risk summary first.
2. **Executing any SQL DDL/DML against a live MariaDB database** — always back up `characters` first; **NEVER** execute `sql/manual_rollback/001_twow_voice_rollback.sql.manual` or copy it into `data/sql/`.
3. **Overwriting an existing `mod-twow-proximity-voice.conf`** — only copy `.conf.dist` when the destination file does not exist.
4. **Setting `ProximityVoice.TicketBindAllowRemote = 1` or binding `TicketBindHost = 0.0.0.0` on TCP `9444`** — require explicit operator acknowledgment of network exposure (VPN/tunnel/firewall recommendation).
5. **Deleting or modifying client game files** (`WoW.exe`, MPQ archives, `WTF/`).

Also never store secrets in configs, logs, commands, or commits. Option B (`ProximityVoice.EmbeddedRelay = 1`) requires no secret. Option A requires `env:TWOW_VOICE_CONTROL_SECRET` only.

---

## Step 1 — Preflight Checks (Read-Only)

1. **Detect OS and locate roots:**
   - Identify OS (Windows PowerShell 5.1+ vs Linux Bash).
   - Confirm `<core>/modules/mod-twow-proximity-voice` exists.
   - Determine server config path:
     - Windows: `<server_root>/modules/mod-twow-proximity-voice.conf`
     - Linux: `<prefix>/etc/modules/mod-twow-proximity-voice.conf`
2. **Run the dry-run verification script (no side effects):**
   - Windows:
     ```powershell
     .\scripts\install-verify.ps1 -CoreRoot "<core>" -ServerDir "<server_root>" -PrintSqlCommand
     ```
   - Linux:
     ```bash
     ./scripts/install-verify.sh --core-root "<core>" --prefix "<prefix>" --print-sql
     ```
   - Expected exit code: **`0`** (warnings allowed for missing `.conf` or `TicketBindPort = 0`). Exit **`1`** indicates missing critical module files or missing `TwowVoice/*.hpp` headers (`VoiceProtocol.hpp`, `RelayControlProtocol.hpp`, `ServerAudioBus.hpp`, `VoiceModePolicy.hpp`).
3. **Verify header resolution precedence:**
   - Multi-module workspace: `<core>/modules/shared/include/TwowVoice/` takes precedence (checked before `include/` by `mod-twow-proximity-voice.cmake`).
   - Standalone clone: `<core>/modules/mod-twow-proximity-voice/include/TwowVoice/` (vendored in this repo).
   - Optional CMake override: `-DTWOW_VOICE_SHARED_INC_DIR=<path>`.
4. **Check existing SQL tables (read-only query, only if DB credentials are provided):**
   ```sql
   SELECT TABLE_NAME FROM information_schema.TABLES
   WHERE TABLE_SCHEMA = '<characters_db>'
     AND TABLE_NAME IN (
       'twow_voice_schema_migrations',
       'twow_voice_account_prefs',
       'twow_voice_mutes',
       'twow_voice_bans',
       'twow_voice_speaker_profiles'
     )
   ORDER BY TABLE_NAME;
   ```
   Expected after migration: all 5 rows returned.
5. **Check existing `.conf` (read-only):**
   - Verify whether destination `.conf` exists.
   - If present, inspect `ProximityVoice.Enabled`, `ProximityVoice.EmbeddedRelay`, `ProximityVoice.EmbeddedMediaBindPort`, `ProximityVoice.TicketBindHost`, `ProximityVoice.TicketBindPort`, and `ProximityVoice.TicketBindAllowRemote` without modifying or printing secrets.

---

## Step 2 — Gated Execution Steps

Perform each step only after confirming its precondition and passing the relevant Hard Safety Gate:

1. **Copy `.conf.dist` -> `.conf` (only if missing):**
   - Windows: `.\scripts\install-verify.ps1 -CoreRoot "<core>" -ServerDir "<server_root>" -CopyConf`
   - Linux: `./scripts/install-verify.sh --core-root "<core>" --prefix "<prefix>" --copy-conf`
   - Confirm `ProximityVoice.TicketBindPort = 9444` (default in `.conf.dist`) and keep `TicketBindHost = 127.0.0.1`, `TicketBindAllowRemote = 0` for localhost. Do **not** set `TicketBindAllowRemote = 1` or `0.0.0.0` without Gate 4 approval.
2. **CMake configure & build (Gate 1 approval required):**
   - Windows (static mandatory) / Linux (static recommended):
     ```bash
     cmake -S "<core>" -B "<build_dir>" -DMODULES=static
     ```
     (or `-DMODULE_MOD_TWOW_PROXIMITY_VOICE=static`).
   - Build target: `mangosd`. Never touch tracked `Ildourol/core` files unless separately approved.
3. **Database migration (Gate 2 approval required):**
   - Confirm backup exists (`mysqldump --single-transaction`).
   - Apply **only** `data/sql/characters/001_twow_voice_init.sql` to `<characters_db>` (when `Database.AutoUpdate.Enabled = 1`, `core` auto-discovers `modules/mod-twow-proximity-voice/data/sql/characters/*.sql` and records `('mod-twow-proximity-voice','001_twow_voice_init.sql')` in `module_migrations`; otherwise apply manually after backup). Rollback remains strictly manual under `sql/manual_rollback/`.
   - Expected ledger row:
     ```sql
     SELECT migration_id, checksum_sha256
     FROM twow_voice_schema_migrations
     WHERE migration_id = '001_twow_voice_init';
     ```
     Expected checksum: `f3a5f6088d1b1606e84743f5c1978eaf98b81fc031ac170e70bdc424d46d4060`.
   - Confirm `sql/manual_rollback/001_twow_voice_rollback.sql.manual` (or any renamed `.sql` copy) is **not** inside `<core>/data/sql/` or any auto-updater folder.

---

## Step 3 — Read-Only Post-Install Verification

Run against `Server.log` and the running `mangosd` console (after the operator starts the server):

| Check | Command / Inspection | Expected Output (exact prefixes) |
|---|---|---|
| DB load | Search `Server.log` for `[TwowVoice][DB]` | `[TwowVoice][DB] Loaded <N> account prefs, <M> mutes, <B> active bans.` |
| Embedded relay | Search `Server.log` for `[TwowVoice][EMBEDDED-RELAY]` | `[TwowVoice][EMBEDDED-RELAY] Embedded UDP relay started on <host>:<port> (Option B single-process Linux/Win11 mode; ...)` |
| Ticket exchange | Search `Server.log` for `[TwowVoice][TICKET]` | `[TwowVoice][TICKET] Exchange server started on <host>:<port> (claimTtl=<ms>ms, relay=<host>:<port>).` |
| Module ready | Search `Server.log` for `[TwowVoice] Started:` | `[TwowVoice] Started: mode=embedded(Option B: single-process Linux/Win11, no twow-voice-relay), ...` |
| Console status | Run `.voice status` | `TwowVoice: enabled`, `started=yes`, `relay=embedded(Option B)`, `ticketExchange=running`, `db=active` |
| UDP listener | Windows: `Get-NetUDPEndpoint -LocalPort 9442` / Linux: `ss -ulnp \| grep 9442` | Listening UDP socket on port `9442` |
| TCP listener | Windows: `Get-NetTCPConnection -LocalPort 9444 -State Listen` / Linux: `ss -tlnp \| grep 9444` | Listening TCP socket on port `9444` |

Report every check explicitly as **observed**, **missing**, or **not run** (with reason).

---

## Failure Modes Table

| Failure Mode | Evidence / Symptom | Root Cause | Safe Remediation |
|---|---|---|---|
| Missing `.conf` | `mangosd` exits during module config load | `.conf` not copied from `.conf.dist` to OS path | Run install-verify script with `-CopyConf` / `--copy-conf` (never overwrite existing). |
| Missing `twow_voice_*` tables | `[TwowVoice][DB] Schema preflight failed: missing twow_voice tables (...)` | `001_twow_voice_init.sql` not applied to `characters` DB | Ask Gate 2 approval, back up `characters`, apply `data/sql/characters/001_twow_voice_init.sql` (auto-applied when `Database.AutoUpdate.Enabled = 1`), restart `mangosd`. |
| `TicketBindPort = 0` | `[TwowVoice][TICKET] WARNING: ProximityVoice.EmbeddedRelay=1 with ProximityVoice.TicketBindPort=0` | Active `.conf` explicitly sets `TicketBindPort = 0` (C++ fallback default is `9444`) | Ask user before editing `.conf` to set `ProximityVoice.TicketBindPort = 9444` (keep loopback unless Gate 4 approved). |
| Linux missing OpenSSL dev | CMake error `Could NOT find OpenSSL` or missing `openssl/evp.h` | `libssl-dev` / `openssl-devel` not installed | Report missing package (`libssl-dev` on Debian/Ubuntu, `openssl-devel` on RHEL/Fedora); do not install system packages without approval. |
| `MODULES=disabled` | Module symbols/scripts absent; `.voice` unknown command | CMake configured with `-DMODULES=disabled` | Request Gate 1 approval to reconfigure with `-DMODULES=static` (or `-DMODULE_MOD_TWOW_PROXIMITY_VOICE=static`). |
| Missing `TwowVoice/*.hpp` | `install-verify` exits `1` or compile error on `TwowVoice/ServerAudioBus.hpp` | Neither `../shared/include/TwowVoice/` nor `include/TwowVoice/` contains all 4 headers | Stop and report exact missing headers; do not stub headers. |
| Rollback SQL auto-executed | Tables suddenly absent after `core` DB update | `sql/manual_rollback/001_twow_voice_rollback.sql.manual` copied/renamed into `data/sql/` | Remove rollback file from `data/sql/` immediately, alert user, restore from backup after approval. |
