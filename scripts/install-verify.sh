#!/usr/bin/env bash
# Safe, dry-run-default verification and setup helper for mod-twow-proximity-voice.
#
# Never overwrites an existing mod-twow-proximity-voice.conf, never executes SQL,
# never invokes CMake configure/build/compile, and never downloads any files.

set -euo pipefail

CORE_ROOT=""
PREFIX=""
COPY_CONF=0
PRINT_SQL=0
ERRORS=0
WARNINGS=0

pass() { printf '[PASS] %s\n' "$1"; }
warn() { WARNINGS=$((WARNINGS + 1)); printf '[WARN] %s\n' "$1"; }
fail() { ERRORS=$((ERRORS + 1)); printf '[FAIL] %s\n' "$1"; }
info() { printf '[INFO] %s\n' "$1"; }

usage() {
  cat <<'EOF'
Usage: ./scripts/install-verify.sh --core-root <path> [options]

Options:
  --core-root <path>   Path to Ildourol/core root containing modules/mod-twow-proximity-voice (required)
  --prefix <path>      Server install prefix (expects <prefix>/etc/modules/mod-twow-proximity-voice.conf)
  --copy-conf          Copy .conf.dist -> .conf ONLY if target file does not exist
  --print-sql          Print safe MariaDB backup and forward migration commands (never executed)
  --help               Show this help message

Exit codes:
  0  All critical checks passed (warnings allowed)
  1  Critical module files, headers, or safety checks failed
  2  Invalid arguments, missing --core-root, or copy failure
EOF
}

while [ $# -gt 0 ]; do
  case "$1" in
    --core-root)
      if [ $# -lt 2 ]; then
        fail "Missing value for --core-root"
        exit 2
      fi
      CORE_ROOT="$2"
      shift 2
      ;;
    --core-root=*)
      CORE_ROOT="${1#*=}"
      shift
      ;;
    --prefix)
      if [ $# -lt 2 ]; then
        fail "Missing value for --prefix"
        exit 2
      fi
      PREFIX="$2"
      shift 2
      ;;
    --prefix=*)
      PREFIX="${1#*=}"
      shift
      ;;
    --copy-conf)
      COPY_CONF=1
      shift
      ;;
    --print-sql)
      PRINT_SQL=1
      shift
      ;;
    --help|-h)
      usage
      exit 0
      ;;
    *)
      fail "Unknown argument: $1"
      usage >&2
      exit 2
      ;;
  esac
done

if [ -z "$CORE_ROOT" ]; then
  fail "--core-root is required."
  usage >&2
  exit 2
fi

if [ ! -d "$CORE_ROOT" ]; then
  fail "CoreRoot directory not found: $CORE_ROOT"
  exit 2
fi

CORE_ROOT_RESOLVED="$(cd "$CORE_ROOT" && pwd)"
MODULE_DIR="$CORE_ROOT_RESOLVED/modules/mod-twow-proximity-voice"

info "mod-twow-proximity-voice dry-run verifier (POSIX/Linux)"
info "CoreRoot:  $CORE_ROOT_RESOLVED"
info "ModuleDir: $MODULE_DIR"
if [ "$COPY_CONF" -eq 1 ]; then
  info "Mode:      non-destructive --copy-conf enabled (will NOT overwrite existing .conf)"
else
  info "Mode:      dry-run (no files modified)"
fi
printf '\n'

# 1. Module location
if [ -d "$MODULE_DIR" ]; then
  pass "Module directory exists: $MODULE_DIR"
else
  fail "Module directory missing: $MODULE_DIR"
  info "Clone into <core>/modules/mod-twow-proximity-voice before continuing."
  exit 1
fi

# 2. Required directories & files
for d in "src" "conf"; do
  if [ -d "$MODULE_DIR/$d" ]; then
    pass "Found $d/ directory"
  else
    fail "Missing $d/ directory: $MODULE_DIR/$d"
  fi
done

for f in \
  "conf/mod-twow-proximity-voice.conf.dist" \
  "data/sql/characters/001_twow_voice_init.sql" \
  "mod-twow-proximity-voice.cmake"; do
  if [ -f "$MODULE_DIR/$f" ]; then
    pass "Found $f"
  else
    fail "Missing $f: $MODULE_DIR/$f"
  fi
done

# 3. Safety check: ensure rollback SQL was NOT copied into core's data/sql/
if [ -d "$CORE_ROOT_RESOLVED/data/sql" ]; then
  STRAY_ROLLBACK="$(find "$CORE_ROOT_RESOLVED/data/sql" -type f -name '*twow_voice_rollback*' 2>/dev/null | head -n 1 || true)"
  if [ -n "$STRAY_ROLLBACK" ]; then
    fail "CRITICAL: Found rollback SQL inside core data/sql/ auto-updater directory: $STRAY_ROLLBACK"
  else
    pass "No twow_voice rollback SQL found inside core data/sql/"
  fi
fi

# 4. Shared TwowVoice headers (../shared/include takes precedence over vendored include/)
SHARED_INC="$CORE_ROOT_RESOLVED/modules/shared/include/TwowVoice"
VENDORED_INC="$MODULE_DIR/include/TwowVoice"
HEADER_DIR=""

if [ -d "$SHARED_INC" ]; then
  HEADER_DIR="$SHARED_INC"
  pass "Using shared headers (takes precedence): $HEADER_DIR"
  if [ -d "$VENDORED_INC" ]; then
    info "Vendored headers also exist at $VENDORED_INC (overridden by ../shared/include)."
  fi
elif [ -d "$VENDORED_INC" ]; then
  HEADER_DIR="$VENDORED_INC"
  pass "Using vendored standalone headers: $HEADER_DIR"
else
  fail "Neither $SHARED_INC nor $VENDORED_INC exists."
fi

for hdr in \
  "VoiceProtocol.hpp" \
  "RelayControlProtocol.hpp" \
  "ServerAudioBus.hpp" \
  "VoiceModePolicy.hpp"; do
  if [ -n "$HEADER_DIR" ] && [ -f "$HEADER_DIR/$hdr" ]; then
    pass "Header present: TwowVoice/$hdr"
  else
    fail "Header missing: TwowVoice/$hdr"
  fi
done

# 5. Linux build toolchain prerequisite checks (advisory warnings only)
printf '\n'
info "Checking Linux build prerequisites (read-only):"

if command -v cmake >/dev/null 2>&1; then
  pass "cmake found: $(cmake --version 2>/dev/null | head -n 1)"
else
  warn "cmake not found on PATH"
fi

CXX_FOUND=""
for cxx in g++ clang++ c++; do
  if command -v "$cxx" >/dev/null 2>&1; then
    CXX_FOUND="$cxx"
    break
  fi
done
if [ -n "$CXX_FOUND" ]; then
  pass "C++ compiler found: $CXX_FOUND ($("$CXX_FOUND" --version 2>/dev/null | head -n 1))"
else
  warn "No C++ compiler (g++/clang++/c++) found on PATH"
fi

OPENSSL_HDR_FOUND=0
for inc in /usr/include /usr/local/include /opt/homebrew/include; do
  if [ -f "$inc/openssl/evp.h" ]; then
    pass "OpenSSL header found: $inc/openssl/evp.h"
    OPENSSL_HDR_FOUND=1
    break
  fi
done
if [ "$OPENSSL_HDR_FOUND" -eq 0 ] && command -v pkg-config >/dev/null 2>&1; then
  if pkg-config --exists openssl 2>/dev/null; then
    pass "OpenSSL dev package detected via pkg-config ($(pkg-config --modversion openssl 2>/dev/null || printf 'unknown'))"
    OPENSSL_HDR_FOUND=1
  fi
fi
if [ "$OPENSSL_HDR_FOUND" -eq 0 ]; then
  warn "OpenSSL dev header (openssl/evp.h) not found; install libssl-dev (Debian/Ubuntu) or openssl-devel (Fedora/RHEL)."
fi

PTHREAD_HDR_FOUND=0
for inc in /usr/include /usr/local/include; do
  if [ -f "$inc/pthread.h" ]; then
    pass "pthread header found: $inc/pthread.h"
    PTHREAD_HDR_FOUND=1
    break
  fi
done
if [ "$PTHREAD_HDR_FOUND" -eq 0 ]; then
  warn "pthread.h not found in /usr/include or /usr/local/include"
fi

# 6. Config file status (and optional non-destructive copy)
printf '\n'
CONF_DIST="$MODULE_DIR/conf/mod-twow-proximity-voice.conf.dist"
CONF_TARGET=""
CONF_TO_INSPECT="$CONF_DIST"

if [ -z "$PREFIX" ]; then
  warn "--prefix not supplied; skipping active .conf path check (pass --prefix <prefix>)."
else
  CONF_DIR="$PREFIX/etc/modules"
  CONF_TARGET="$CONF_DIR/mod-twow-proximity-voice.conf"
  if [ -f "$CONF_TARGET" ]; then
    pass "Active config exists: $CONF_TARGET"
    if [ "$COPY_CONF" -eq 1 ]; then
      info "Refusing to overwrite existing config (non-destructive): $CONF_TARGET"
    fi
    CONF_TO_INSPECT="$CONF_TARGET"
  elif [ "$COPY_CONF" -eq 1 ]; then
    if [ ! -f "$CONF_DIST" ]; then
      fail "Cannot copy .conf because template is missing: $CONF_DIST"
    else
      if mkdir -p "$CONF_DIR" && cp "$CONF_DIST" "$CONF_TARGET"; then
        pass "Copied .conf.dist -> $CONF_TARGET (review values before starting mangosd)."
        CONF_TO_INSPECT="$CONF_TARGET"
      else
        fail "Failed to copy .conf to $CONF_TARGET"
        exit 2
      fi
    fi
  else
    warn "Active config missing: $CONF_TARGET (mangosd exits if missing; re-run with --copy-conf to create it)."
  fi
fi

# 7. TicketBindPort and EmbeddedRelay check
if [ -f "$CONF_TO_INSPECT" ]; then
  info "Inspecting config: $CONF_TO_INSPECT"
  TICKET_PORT="$(awk '
    /^[[:space:]]*#/ { next }
    /^[[:space:]]*ProximityVoice\.TicketBindPort[[:space:]]*=/ {
      sub(/^[^=]*=[[:space:]]*/, ""); gsub(/[[:space:]\r]/, ""); val=$0
    }
    END { print val }
  ' "$CONF_TO_INSPECT")"
  EMBEDDED_RELAY="$(awk '
    /^[[:space:]]*#/ { next }
    /^[[:space:]]*ProximityVoice\.EmbeddedRelay[[:space:]]*=/ {
      sub(/^[^=]*=[[:space:]]*/, ""); gsub(/[[:space:]\r]/, ""); val=$0
    }
    END { print val }
  ' "$CONF_TO_INSPECT")"

  if [ -z "$TICKET_PORT" ]; then
    info "ProximityVoice.TicketBindPort not found in $CONF_TO_INSPECT (module defaults to 9444)."
  elif [ "$TICKET_PORT" = "0" ]; then
    if [ "$CONF_TO_INSPECT" = "$CONF_DIST" ]; then
      warn "Template ProximityVoice.TicketBindPort = 0 (disabled). Set to 9444 in your active .conf to enable V1|TCAP ticket exchange."
    else
      warn "Active ProximityVoice.TicketBindPort = 0 (disabled). Set ProximityVoice.TicketBindPort = 9444 to enable V1|TCAP ticket exchange."
    fi
  else
    pass "ProximityVoice.TicketBindPort = $TICKET_PORT"
  fi

  if [ "$EMBEDDED_RELAY" = "1" ]; then
    info "ProximityVoice.EmbeddedRelay = 1 (Option B: embedded UDP relay inside mangosd; default port 9442)."
  elif [ -n "$EMBEDDED_RELAY" ]; then
    info "ProximityVoice.EmbeddedRelay = $EMBEDDED_RELAY (Option A: external twow-voice-relay; requires env:TWOW_VOICE_CONTROL_SECRET)."
  fi
fi

# 8. Print exact safe CMake configure command (do NOT execute)
printf '\n'
info "Suggested safe CMake configure command (NOT executed; static recommended on Linux):"
printf '  cmake -S "%s" -B "<build_dir>" -DMODULES=static\n' "$CORE_ROOT_RESOLVED"
printf '  # Or enable only this module:\n'
printf '  cmake -S "%s" -B "<build_dir>" -DMODULE_MOD_TWOW_PROXIMITY_VOICE=static\n' "$CORE_ROOT_RESOLVED"

# 9. Optionally print backup + SQL commands (do NOT execute)
if [ "$PRINT_SQL" -eq 1 ]; then
  INIT_SQL="$MODULE_DIR/data/sql/characters/001_twow_voice_init.sql"
  printf '\n'
  info "Suggested backup + forward SQL migration commands (NOT executed):"
  printf '  # 1. Back up the characters database first:\n'
  printf '  mysqldump --single-transaction -h <db_host> -P <db_port> -u <db_user> -p <characters_db> > "characters_backup_$(date +%%Y%%m%%d_%%H%%M%%S).sql"\n'
  printf '  # 2. Apply additive forward migration ONLY (NEVER copy sql/manual_rollback/001_twow_voice_rollback.sql.manual into data/sql/):\n'
  printf '  mysql -h <db_host> -P <db_port> -u <db_user> -p <characters_db> < "%s"\n' "$INIT_SQL"
fi

printf '\n'
info "Summary: errors=$ERRORS, warnings=$WARNINGS"
if [ "$ERRORS" -gt 0 ]; then
  exit 1
fi
exit 0
