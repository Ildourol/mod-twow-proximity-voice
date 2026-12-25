<#
.SYNOPSIS
    Safe, dry-run-default verification and setup helper for mod-twow-proximity-voice.

.DESCRIPTION
    Checks module layout, required TwowVoice shared headers, configuration file
    status, TicketBindPort setting, and prints exact safe CMake and SQL commands.

    Dry-run by default:
      - NEVER overwrites an existing mod-twow-proximity-voice.conf
      - NEVER executes SQL against any database
      - NEVER runs CMake configure/build/compile
      - NEVER downloads any file

.PARAMETER CoreRoot
    Path to the Ildourol/core repository root containing modules/mod-twow-proximity-voice.

.PARAMETER ServerDir
    Path to the server runtime directory (expects <ServerDir>/modules/mod-twow-proximity-voice.conf).

.PARAMETER CopyConf
    If specified and the destination .conf does NOT exist, copies conf/mod-twow-proximity-voice.conf.dist
    to <ServerDir>/modules/mod-twow-proximity-voice.conf. Never overwrites an existing file.

.PARAMETER PrintSqlCommand
    If specified, prints the recommended MariaDB backup and forward migration commands.

.EXAMPLE
    .\scripts\install-verify.ps1 -CoreRoot "C:\path\to\core" -ServerDir "C:\path\to\server" -PrintSqlCommand
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$CoreRoot,

    [Parameter(Mandatory = $false)]
    [string]$ServerDir = "",

    [switch]$CopyConf,

    [switch]$PrintSqlCommand
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$script:Errors = 0
$script:Warnings = 0

function Write-Pass {
    param([string]$Message)
    Write-Host "[PASS] $Message" -ForegroundColor Green
}

function Write-Warn {
    param([string]$Message)
    $script:Warnings++
    Write-Host "[WARN] $Message" -ForegroundColor Yellow
}

function Write-Fail {
    param([string]$Message)
    $script:Errors++
    Write-Host "[FAIL] $Message" -ForegroundColor Red
}

function Write-Info {
    param([string]$Message)
    Write-Host "[INFO] $Message"
}

if ([string]::IsNullOrWhiteSpace($CoreRoot)) {
    Write-Fail "CoreRoot must not be empty."
    exit 2
}

if (-not (Test-Path -LiteralPath $CoreRoot -PathType Container)) {
    Write-Fail "CoreRoot directory not found: $CoreRoot"
    exit 2
}

$CoreRootResolved = (Resolve-Path -LiteralPath $CoreRoot).Path
$ModuleDir = Join-Path $CoreRootResolved "modules\mod-twow-proximity-voice"

Write-Info "mod-twow-proximity-voice dry-run verifier (Windows PowerShell)"
Write-Info "CoreRoot:  $CoreRootResolved"
Write-Info "ModuleDir: $ModuleDir"
if ($CopyConf) {
    Write-Info "Mode:      non-destructive -CopyConf enabled (will NOT overwrite existing .conf)"
} else {
    Write-Info "Mode:      dry-run (no files modified)"
}
Write-Host ""

# 1. Module location check
if (Test-Path -LiteralPath $ModuleDir -PathType Container) {
    Write-Pass "Module directory exists: $ModuleDir"
} else {
    Write-Fail "Module directory missing: $ModuleDir"
    Write-Info "Clone into <CoreRoot>\modules\mod-twow-proximity-voice before continuing."
    exit 1
}

# 2. Required directories & files
$RequiredPaths = @(
    @{ Path = "src"; Type = "Container"; Label = "src/ directory" },
    @{ Path = "conf"; Type = "Container"; Label = "conf/ directory" },
    @{ Path = "conf\mod-twow-proximity-voice.conf.dist"; Type = "Leaf"; Label = "conf/mod-twow-proximity-voice.conf.dist" },
    @{ Path = "data\sql\characters\001_twow_voice_init.sql"; Type = "Leaf"; Label = "data/sql/characters/001_twow_voice_init.sql" },
    @{ Path = "mod-twow-proximity-voice.cmake"; Type = "Leaf"; Label = "mod-twow-proximity-voice.cmake" }
)

foreach ($item in $RequiredPaths) {
    $full = Join-Path $ModuleDir $item.Path
    if (Test-Path -LiteralPath $full -PathType $item.Type) {
        Write-Pass "Found $($item.Label)"
    } else {
        Write-Fail "Missing $($item.Label): $full"
    }
}

# 3. Safety check: ensure rollback SQL was NOT copied into core's data/sql/
$CoreDataSql = Join-Path $CoreRootResolved "data\sql"
if (Test-Path -LiteralPath $CoreDataSql -PathType Container) {
    $strayRollback = Get-ChildItem -LiteralPath $CoreDataSql -Recurse -Filter "*twow_voice_rollback*" -ErrorAction SilentlyContinue
    if ($strayRollback) {
        Write-Fail "CRITICAL: Found rollback SQL inside core data/sql/ auto-updater directory: $($strayRollback[0].FullName)"
    } else {
        Write-Pass "No twow_voice rollback SQL found inside core data/sql/"
    }
}

# 4. Shared TwowVoice headers (../shared/include takes precedence over vendored include/)
$RequiredHeaders = @(
    "VoiceProtocol.hpp",
    "RelayControlProtocol.hpp",
    "ServerAudioBus.hpp",
    "VoiceModePolicy.hpp"
)

$SharedIncCandidate = Join-Path $CoreRootResolved "modules\shared\include\TwowVoice"
$VendoredIncCandidate = Join-Path $ModuleDir "include\TwowVoice"

$HeaderDir = $null
if (Test-Path -LiteralPath $SharedIncCandidate -PathType Container) {
    $HeaderDir = $SharedIncCandidate
    Write-Pass "Using shared headers (takes precedence): $HeaderDir"
    if (Test-Path -LiteralPath $VendoredIncCandidate -PathType Container) {
        Write-Info "Vendored headers also exist at $VendoredIncCandidate (overridden by ../shared/include)."
    }
} elseif (Test-Path -LiteralPath $VendoredIncCandidate -PathType Container) {
    $HeaderDir = $VendoredIncCandidate
    Write-Pass "Using vendored standalone headers: $HeaderDir"
} else {
    Write-Fail "Neither $SharedIncCandidate nor $VendoredIncCandidate exists."
}

if ($HeaderDir) {
    foreach ($hdr in $RequiredHeaders) {
        $hdrPath = Join-Path $HeaderDir $hdr
        if (Test-Path -LiteralPath $hdrPath -PathType Leaf) {
            Write-Pass "Header present: TwowVoice/$hdr"
        } else {
            Write-Fail "Header missing: $hdrPath"
        }
    }
} else {
    foreach ($hdr in $RequiredHeaders) {
        Write-Fail "Header missing: TwowVoice/$hdr"
    }
}

# 5. Config file status (and optional non-destructive copy)
$ConfDist = Join-Path $ModuleDir "conf\mod-twow-proximity-voice.conf.dist"
$ConfTarget = $null
$ConfToInspect = $ConfDist

if ([string]::IsNullOrWhiteSpace($ServerDir)) {
    Write-Warn "ServerDir not supplied; skipping active .conf path check (pass -ServerDir <server_root>)."
} else {
    $ConfDir = Join-Path $ServerDir "modules"
    $ConfTarget = Join-Path $ConfDir "mod-twow-proximity-voice.conf"
    if (Test-Path -LiteralPath $ConfTarget -PathType Leaf) {
        Write-Pass "Active config exists: $ConfTarget"
        if ($CopyConf) {
            Write-Info "Refusing to overwrite existing config (non-destructive): $ConfTarget"
        }
        $ConfToInspect = $ConfTarget
    } else {
        if ($CopyConf) {
            if (-not (Test-Path -LiteralPath $ConfDist -PathType Leaf)) {
                Write-Fail "Cannot copy .conf because template is missing: $ConfDist"
            } else {
                try {
                    if (-not (Test-Path -LiteralPath $ConfDir -PathType Container)) {
                        New-Item -ItemType Directory -Path $ConfDir -Force | Out-Null
                    }
                    Copy-Item -LiteralPath $ConfDist -Destination $ConfTarget -ErrorAction Stop
                    Write-Pass "Copied .conf.dist -> $ConfTarget (review values before starting mangosd)."
                    $ConfToInspect = $ConfTarget
                } catch {
                    Write-Fail "Failed to copy .conf to $ConfTarget : $($_.Exception.Message)"
                    exit 2
                }
            }
        } else {
            Write-Warn "Active config missing: $ConfTarget (mangosd exits if missing; re-run with -CopyConf to create it)."
        }
    }
}

# 6. TicketBindPort check (on active .conf if present, otherwise on .conf.dist)
if (Test-Path -LiteralPath $ConfToInspect -PathType Leaf) {
    $lines = Get-Content -LiteralPath $ConfToInspect
    $ticketPortValue = $null
    $embeddedRelayValue = $null
    foreach ($line in $lines) {
        $trimmed = $line.Trim()
        if ($trimmed.StartsWith("#") -or $trimmed.Length -eq 0) {
            continue
        }
        if ($trimmed -match '^ProximityVoice\.TicketBindPort\s*=\s*(\d+)') {
            $ticketPortValue = [int]$Matches[1]
        } elseif ($trimmed -match '^ProximityVoice\.EmbeddedRelay\s*=\s*(\d+)') {
            $embeddedRelayValue = [int]$Matches[1]
        }
    }

    Write-Info "Inspecting config: $ConfToInspect"
    if ($null -eq $ticketPortValue) {
        Write-Info "ProximityVoice.TicketBindPort not found in $ConfToInspect (module defaults to 9444)."
    } elseif ($ticketPortValue -eq 0) {
        if ($ConfToInspect -eq $ConfDist) {
            Write-Warn "Template ProximityVoice.TicketBindPort = 0 (disabled). Set to 9444 in your active .conf to enable V1|TCAP ticket exchange."
        } else {
            Write-Warn "Active ProximityVoice.TicketBindPort = 0 (disabled). Set ProximityVoice.TicketBindPort = 9444 to enable V1|TCAP ticket exchange."
        }
    } else {
        Write-Pass "ProximityVoice.TicketBindPort = $ticketPortValue"
    }

    if ($null -ne $embeddedRelayValue) {
        if ($embeddedRelayValue -eq 1) {
            Write-Info "ProximityVoice.EmbeddedRelay = 1 (Option B: embedded UDP relay inside mangosd; default port 9442)."
        } else {
            Write-Info "ProximityVoice.EmbeddedRelay = $embeddedRelayValue (Option A: external twow-voice-relay; requires env:TWOW_VOICE_CONTROL_SECRET)."
        }
    }
}

# 7. Print exact safe CMake configure command (do NOT execute)
Write-Host ""
Write-Info "Suggested safe CMake configure command (NOT executed; static is mandatory on Windows):"
Write-Host "  cmake -S `"$CoreRootResolved`" -B `"<build_dir>`" -DMODULES=static"
Write-Host "  # Or enable only this module:"
Write-Host "  cmake -S `"$CoreRootResolved`" -B `"<build_dir>`" -DMODULE_MOD_TWOW_PROXIMITY_VOICE=static"

# 8. Optionally print backup + SQL commands (do NOT execute)
if ($PrintSqlCommand) {
    $InitSql = Join-Path $ModuleDir "data\sql\characters\001_twow_voice_init.sql"
    Write-Host ""
    Write-Info "Suggested backup + forward SQL migration commands (NOT executed):"
    Write-Host "  # 1. Back up the characters database first:"
    Write-Host "  mysqldump --single-transaction -h <db_host> -P <db_port> -u <db_user> -p <characters_db> > `"characters_backup_<timestamp>.sql`""
    Write-Host "  # 2. Apply additive forward migration ONLY (NEVER copy sql/manual_rollback/001_twow_voice_rollback.sql.manual into data/sql/):"
    Write-Host "  Get-Content -Raw `"$InitSql`" | mysql -h <db_host> -P <db_port> -u <db_user> -p <characters_db>"
}

Write-Host ""
Write-Info "Summary: errors=$($script:Errors), warnings=$($script:Warnings)"
if ($script:Errors -gt 0) {
    exit 1
}
exit 0
